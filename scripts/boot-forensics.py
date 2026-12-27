#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0+
"""Read-only offline forensics for the SK-D840N stock `boot` image.

Covers the P3 admission questions that need an AArch64 disassembler:

  1. `133s` / 0x2d4 head digest field: where it is read and compared
  2. PLL / CRPM / DDR3 init: which code touches the marker strings and
     which immediates (register offsets, parameters) sit next to it
  3. SLAVECPU -> PSCI CPU1 release (TOPCRM) sequence
  4. BTL# / XMODEM recovery branch trigger condition

The image is only read; the report and the full disassembly are written
to the paths given on the command line and must stay CI artifacts.

Two regions are disassembled:
  - SPL payload, file 0x800..0x9c6a, linked at 0 (address == file offset,
    because the first head word is `B +0x800` = 0x14000200);
  - second stage (stock U-Boot, EL3/PSCI provider), file 0x20000.., load
    address read from the header at 0x20008 (0x88000000 in this image).

Usage: scripts/boot-forensics.py [image] [report] [disasm]
"""

import hashlib
import re
import struct
import subprocess
import sys

SPL_START = 0x800
SPL_END = 0x9C6A

# Second stage (stock U-Boot, EL3/PSCI provider) header at 0x20000:
#   0x20008 load address, 0x20010 length. Defaults match the current image.
S2_HDR = 0x20000
S2_LOAD_DEFAULT = 0x88000000
S2_LEN_DEFAULT = 0xA52A8

# sha256 recorded in docs/SK-D840N/sk-d840n-p3-admission.md
SHA_EXPECTED = "f20d848dbaf9384c3a4b67765b6be5b3c04f70a0c279b2ce885faf4219f9f2cb"

MARKERS = [
    # head / BootROM rule candidates
    "133s",
    "0001ZXIC",
    "BOOTROM",
    "RSA2048",
    "non secure boot",
    # SPL bring-up: PLL / CRPM / DDR3
    "enter bootloader...",
    "pll init, cpu freq=%d MHz",
    "crpm init ok",
    "DDR3 %dbit %d Mbps",
    "DDR3 size 0x%x=%dMiB",
    "ddr init ok",
    # EL3 / PSCI / SMP
    "SLAVECPU",
    "init psci ok!!",
    # recovery branch
    "BTL# ",
    "Trigger debug mode !",
    "xmodem receive at 0x87fe0000",
    "Boot at 0x88000000",
    "REC: pls x-Modem send uboot.bin. Save addr:",
    # verification strings
    "verify OK!",
    "secure uboot",
    "HASH timeout",
    "RSA timeout",
    "AES timeout",
]

MAX_HITS_PER_MARKER = 4
CONTEXT_BEFORE = 8
CONTEXT_AFTER = 12


def die(msg):
    print("boot-forensics: %s" % msg, file=sys.stderr)
    sys.exit(1)


def hexdump(data, start, end):
    out = []
    for off in range(start, end, 16):
        chunk = data[off:off + 16]
        if not chunk:
            break
        hexpart = " ".join("%02x" % b for b in chunk)
        asc = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
        out.append("%08x  %-47s  |%s|" % (off, hexpart, asc))
    return out


def find_offsets(data, needle):
    needle_b = needle.encode()
    hits = []
    pos = data.find(needle_b)
    while pos != -1 and len(hits) < MAX_HITS_PER_MARKER:
        hits.append(pos)
        pos = data.find(needle_b, pos + 1)
    return hits


def parse_disasm(text):
    """Return (lines, addr_index) where addr_index maps address -> line idx."""
    lines = text.splitlines()
    addr_re = re.compile(r"^\s*([0-9a-f]+):\s")
    index = {}
    for i, line in enumerate(lines):
        m = addr_re.match(line)
        if m:
            index[int(m.group(1), 16)] = i
    return lines, index


def window(lines, idx, before=CONTEXT_BEFORE, after=CONTEXT_AFTER):
    lo = max(0, idx - before)
    hi = min(len(lines), idx + after + 1)
    return lines[lo:hi]


def adrp_targets(lines):
    """Yield (line_idx, page) for every adrp xN, page instruction."""
    # binutils prints the page as 0x... on newer versions, plain hex on older.
    adrp_re = re.compile(r"\badrp\s+x\d+,\s*(?:0x)?([0-9a-f]+)\b")
    for i, line in enumerate(lines):
        m = adrp_re.search(line)
        if m:
            yield i, int(m.group(1), 16)


ADD_RE = re.compile(
    r"\b(?:add|ldr)\s+x\d+,\s*x\d+,\s*#(?:0x)?([0-9a-f]+)\b")


def refs_to_offset(lines, adrp_list, off, width=0x200):
    """Find code that loads the address `off` via adrp+add/ldr.

    `adrp_list` is [(line_idx, page)] from adrp_targets(); returns the
    line indices of the adrp instructions.
    """
    page = off & ~0xFFF
    off_in = off & 0xFFF
    lo = off_in
    hi = off_in + width - 1
    hits = []
    for idx, target_page in adrp_list:
        if target_page != page:
            continue
        # Look ahead for the low-12-bit add/ldr within the next few insns.
        for j in range(idx + 1, min(idx + 8, len(lines))):
            m = ADD_RE.search(lines[j])
            if not m:
                continue
            val = int(m.group(1), 16)
            if lo <= val <= hi:
                hits.append(idx)
                break
    return hits


def refs_to_immediate(lines, value):
    """Find instructions that carry `value` as an immediate."""
    pat = re.compile(r"#(?:0x)?%x\b" % value)
    return [i for i, line in enumerate(lines) if pat.search(line)]


def main():
    img = sys.argv[1] if len(sys.argv) > 1 else \
        "docs/SK-D840N/stock-backup/mtd1-boot.bin"
    report_path = sys.argv[2] if len(sys.argv) > 2 else "forensics-report.txt"
    disasm_path = sys.argv[3] if len(sys.argv) > 3 else "mtd1-boot-disasm.txt"
    objdump = __import__("os").environ.get(
        "OBJDUMP", "aarch64-linux-gnu-objdump")

    try:
        with open(img, "rb") as f:
            data = f.read()
    except OSError as e:
        die("cannot read %s: %s" % (img, e))

    sha_actual = hashlib.sha256(data).hexdigest()
    if sha_actual != SHA_EXPECTED:
        die("sha256 mismatch for %s: %s != %s"
            % (img, sha_actual, SHA_EXPECTED))

    s2_load = struct.unpack_from("<I", data, S2_HDR + 0x08)[0]
    s2_len = struct.unpack_from("<I", data, S2_HDR + 0x10)[0]
    if not s2_load or not s2_len or S2_HDR + s2_len > len(data):
        s2_load, s2_len = S2_LOAD_DEFAULT, S2_LEN_DEFAULT

    addr_re = re.compile(r"^\s*[0-9a-f]+:\s")

    def disassemble(start, stop, adjust_vma):
        """Disassemble file offsets start..stop, shown at start+adjust_vma.

        --start-address/--stop-address select in VMA space, so the file
        offsets have to be shifted by adjust_vma as well.
        """
        cmd = [objdump, "-D", "-b", "binary", "-m", "aarch64",
               "--adjust-vma=0x%x" % adjust_vma,
               "--start-address=0x%x" % (adjust_vma + start),
               "--stop-address=0x%x" % (adjust_vma + stop), img]
        try:
            out = subprocess.run(cmd, check=True, capture_output=True,
                                 text=True).stdout
        except FileNotFoundError:
            die("missing %s (apt-get install binutils-aarch64-linux-gnu)"
                % objdump)
        except subprocess.CalledProcessError as e:
            die("objdump failed: %s" % e.stderr.strip())
        if not any(addr_re.match(line) for line in out.splitlines()):
            die("no instructions disassembled for 0x%x..0x%x"
                % (start, stop))
        return out

    disasm = (
        "# section: SPL payload, file 0x%x..0x%x, address == file offset\n"
        % (SPL_START, SPL_END)
        + disassemble(SPL_START, SPL_END, 0)
        + "\n# section: second stage (stock U-Boot), file 0x%x..0x%x, "
          "load address 0x%x\n"
        % (S2_HDR, S2_HDR + s2_len, s2_load)
        + disassemble(S2_HDR, S2_HDR + s2_len, s2_load - S2_HDR)
    )

    with open(disasm_path, "w") as f:
        f.write(disasm)

    lines, addr_index = parse_disasm(disasm)
    adrp_list = list(adrp_targets(lines))

    def addr_for(off):
        """Map a file offset to the address used by the matching section."""
        if SPL_START <= off < SPL_END:
            return "SPL", off
        if S2_HDR <= off < S2_HDR + s2_len:
            return "stage2", s2_load + (off - S2_HDR)
        return None, None
    out = []
    add = out.append

    add("# SK-D840N stock boot image forensics")
    add("")
    add("image: %s" % img)
    add("bytes: %d" % len(data))
    add("sha256: %s" % sha_actual)
    add("SPL payload: 0x%x..0x%x (%d bytes)"
        % (SPL_START, SPL_END, SPL_END - SPL_START))
    add("second stage: file 0x%x..0x%x (%d bytes), load address 0x%x"
        % (S2_HDR, S2_HDR + s2_len, s2_len, s2_load))
    add("parsed instructions: %d" % len(addr_index))
    add("full disassembly: %s (%d lines)" % (disasm_path, len(lines)))
    add("")

    add("## Head fields")
    add("")
    add("### 0x000..0x100")
    add("```")
    out.extend(hexdump(data, 0x0, 0x100))
    add("```")
    add("")
    add("### 0x2c0..0x320 (digest field at 0x2d4)")
    add("```")
    out.extend(hexdump(data, 0x2C0, 0x320))
    add("```")
    add("")

    add("## Digest field 0x2d4: readers/comparers")
    add("")
    imm_hits = refs_to_immediate(lines, 0x2D4)
    if imm_hits:
        for idx in imm_hits[:12]:
            add("```")
            out.extend(window(lines, idx))
            add("```")
            add("")
    else:
        add("no immediate #0x2d4 in SPL disassembly")
        add("")

    add("## Marker strings and their code references")
    add("")
    for marker in MARKERS:
        offsets = find_offsets(data, marker)
        add("### %r" % marker)
        if not offsets:
            add("not present in image")
            add("")
            continue
        for off in offsets:
            add("file offset 0x%x (page 0x%x, in-page 0x%x)"
                % (off, off & ~0xFFF, off & 0xFFF))
            section, addr = addr_for(off)
            if section is None:
                add("  outside SPL and second-stage payload")
                continue
            add("  %s address 0x%x" % (section, addr))
            hits = refs_to_offset(lines, adrp_list, addr)
            if not hits:
                add("  no adrp+add/ldr reference found in disassembly")
            for idx in hits[:4]:
                add("  ```")
                for line in window(lines, idx):
                    add("  " + line)
                add("  ```")
        add("")

    with open(report_path, "w") as f:
        f.write("\n".join(out) + "\n")

    print("boot-forensics: wrote %s (%d lines), disassembly %s (%d lines)"
          % (report_path, len(out), disasm_path, len(lines)))


if __name__ == "__main__":
    main()
