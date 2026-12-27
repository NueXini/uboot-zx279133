#!/usr/bin/env python3
"""Build and statically validate the P3 first-stage skeleton (p3spl).

Offline only: cross-compiles p3spl/start.S + p3spl/spl.c with
aarch64-linux-gnu-gcc, wraps the payload in the 0x800-byte stock header
layout (docs/SK-D840N/sk-d840n-p3-admission.md section 2.4),
fills 0x2d4 with SHA-256(payload) as little-endian u32 words (section 5.14)
and asserts the header/self-checks. Nothing is written to any board.
"""

import argparse
import hashlib
import os
import struct
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
STOCK = os.path.join(ROOT, "docs", "SK-D840N", "stock-backup", "mtd1-boot.bin")

HEADER_SIZE = 0x800
PAYLOAD_LEN = 0x9480
TOTAL_SIZE = HEADER_SIZE + PAYLOAD_LEN
PORT_LIMIT = 0xA000          # head[0x14] in the stock header
LOAD_ADDR = 0x200000
ENTRY_ADDR = 0x200800
STACK_TOP = 0x20F000


def bswap_words(digest: bytes) -> bytes:
    """Turn a SHA-256 digest into the stock on-disk form (LE u32 words)."""
    return b"".join(digest[i:i + 4][::-1] for i in range(0, len(digest), 4))


def sha256_payload(payload: bytes) -> bytes:
    return bswap_words(hashlib.sha256(payload).digest())


def make_header(payload: bytes) -> bytes:
    h = bytearray(HEADER_SIZE)
    h[0x00:0x04] = struct.pack("<I", 0x14000200)   # B +0x800
    h[0x10:0x14] = b"133s"
    h[0x14:0x18] = struct.pack("<I", PORT_LIMIT)
    h[0x80:0x88] = b"0001ZXIC"
    h[0x88:0x8A] = b".."
    h[0x90:0x97] = b"BOOTROM"
    h[0xA0:0xA7] = b"RSA2048"
    h[0xAC:0xB0] = struct.pack("<I", 4)
    h[0xB0:0xB8] = struct.pack("<Q", len(payload))
    h[0x2D4:0x2F4] = sha256_payload(payload)
    return bytes(h)


def run(cmd, **kw):
    print("+ " + " ".join(cmd), flush=True)
    r = subprocess.run(cmd, text=True, capture_output=True, **kw)
    if r.stdout:
        print(r.stdout, flush=True)
    if r.stderr:
        print(r.stderr, flush=True)
    if r.returncode != 0:
        raise subprocess.CalledProcessError(r.returncode, cmd,
                                            r.stdout, r.stderr)
    return r


def build(outdir: str) -> int:
    os.makedirs(outdir, exist_ok=True)
    cross = os.environ.get("CROSS_COMPILE", "aarch64-linux-gnu-")
    gcc = cross + "gcc"
    objcopy = cross + "objcopy"
    nm = cross + "nm"

    elf = os.path.join(outdir, "spl.elf")
    raw = os.path.join(outdir, "spl-payload.bin")

    run([gcc,
         "-ffreestanding", "-nostdlib", "-fno-builtin", "-fno-stack-protector",
         "-fno-pic", "-fno-pie", "-O2", "-Wall", "-Wextra",
         "-march=armv8-a", "-mcmodel=small",
         "-Wl,--build-id=none", "-Wl,-z,max-page-size=0x1000",
         "-T", os.path.join(HERE, "spl.lds"),
         "-o", elf,
         os.path.join(HERE, "start.S"),
         os.path.join(HERE, "spl.c")])

    run([objcopy, "-O", "binary", "-R", ".bss", "-R", ".comment",
         "-R", ".note.gnu.build-id", elf, raw])

    with open(raw, "rb") as f:
        payload = f.read()

    checks = []
    ok = True

    def check(name, cond, detail=""):
        nonlocal ok
        checks.append(("PASS" if cond else "FAIL", name, detail))
        if not cond:
            ok = False

    check("payload non-empty", len(payload) > 0, f"{len(payload)} bytes")
    check("payload fits 0x9480", len(payload) <= PAYLOAD_LEN,
          f"{len(payload)} <= {PAYLOAD_LEN}")

    payload = payload.ljust(PAYLOAD_LEN, b"\x00")
    header = make_header(payload)

    # Symbols: entry at 0x200800, image/stack inside SRAM below 0x210000.
    syms = {}
    for line in run([nm, "-n", elf]).stdout.splitlines():
        parts = line.split()
        if len(parts) == 3:
            syms[parts[2]] = int(parts[0], 16)
    _start = syms.get("_start", -1)
    _end = syms.get("__image_end", -1)
    _bss_end = syms.get("__bss_end", -1)
    check("_start == 0x200800", _start == ENTRY_ADDR, hex(_start))
    check("__image_end <= stack top",
          0 < _end <= STACK_TOP, hex(_end))
    check("__bss_end <= stack top", 0 < _bss_end <= STACK_TOP, hex(_bss_end))

    # First instruction must be a valid A64 instruction, not padding.
    first = struct.unpack("<I", payload[:4])[0]
    check("first word non-zero", first != 0, hex(first))

    # Digest self-check: header digest == bswap32(sha256(payload)).
    check("0x2d4 == bswap32(SHA-256(payload))",
          header[0x2D4:0x2F4] == sha256_payload(payload),
          header[0x2D4:0x2F4].hex())

    # Total size and port limit from the stock header.
    check("total size <= head[0x14] (0xa000)",
          len(header) + len(payload) <= PORT_LIMIT,
          f"{len(header) + len(payload)} <= {PORT_LIMIT}")

    # Header layout must match the stock header outside the digest field.
    if os.path.exists(STOCK):
        with open(STOCK, "rb") as f:
            stock = f.read()
        want = bytearray(stock[:HEADER_SIZE])
        diff = [i for i in range(HEADER_SIZE)
                if header[i] != want[i] and not (0x2D4 <= i < 0x2F4)]
        check("header == stock header outside 0x2d4..0x2f4", not diff,
              f"diff offsets: {diff[:8]}")
        stock_digest = sha256_payload(stock[0x800:0x800 + PAYLOAD_LEN])
        check("stock 0x2d4 rule reproduced",
              stock[0x2D4:0x2F4] == stock_digest,
              stock_digest.hex())
    else:
        checks.append(("WARN", "stock header not found", STOCK))

    image = header + payload
    bin_path = os.path.join(outdir, "p3spl.bin")
    with open(bin_path, "wb") as f:
        f.write(image)

    # Round-trip read of the written image.
    with open(bin_path, "rb") as f:
        written = f.read()
    check("written image self-consistent",
          len(written) == TOTAL_SIZE and
          written[0x2D4:0x2F4] == sha256_payload(written[0x800:]))

    report = []
    report.append("# p3spl build report")
    report.append("")
    report.append(f"payload bytes: {len(payload)} (padded to {PAYLOAD_LEN})")
    report.append(f"image bytes:   {len(image)} (header {HEADER_SIZE})")
    report.append(f"image sha256:  {hashlib.sha256(image).hexdigest()}")
    report.append(f"payload sha256 (stock form, 0x2d4): "
                  f"{header[0x2D4:0x2F4].hex()}")
    report.append(f"_start={hex(_start)} __image_end={hex(_end)} "
                  f"__bss_end={hex(_bss_end)} sp={hex(STACK_TOP)}")
    report.append("")
    report.append("## checks")
    for status, name, detail in checks:
        report.append(f"{status}: {name} {detail}".rstrip())
    report.append("")
    report.append("## note")
    report.append("OFFLINE SKELETON - not for flashing. BootROM extra header "
                  "validation rules remain unknown.")
    report_path = os.path.join(outdir, "report.txt")
    with open(report_path, "w", encoding="utf-8") as f:
        f.write("\n".join(report) + "\n")

    print("\n".join(report))
    return 0 if ok else 1


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(ROOT, "out", "p3spl"))
    args = ap.parse_args()
    return build(args.out)


if __name__ == "__main__":
    sys.exit(main())
