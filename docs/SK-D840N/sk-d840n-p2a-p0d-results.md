# P2-A / P0-D 单台实测结果（05c2cd6）

状态：单台实测通过（测试机 SPI-NAND 型号 `ef-aa-22`，Winbond 256 MiB，块 128 KiB、页 2048、OOB 128）。
本轮全程只读 NAND / RAM-only 启动，未写 flash、未 `saveenv`。

## 构建与修复

- 提交：`05c2cd6`（`fix(recovery): align FDT blobs before libfdt validation and boot`）
- CI：`Build ZX279133 U-Boot` run `51928160838` success
- debug RAM FIT：`595200` 字节（`0x91500`），crc32 `c4ad29f3`
- 相关前序修复：`ee050aa6`（`zxrescue` YMODEM 接收缓冲按 LMB 空闲区动态确定并按实际情况报告）

### FIT 内嵌 FDT 对齐问题

官方 15.5 MB initramfs FIT 的 FDT data property 偏移为 `0xecf48c`（对 8 取余为 4）。
libfdt 的 `fdt_ro_probe_()` 要求 FDT blob 地址 8 字节对齐，因此 `fdt_check_full()` 失败，
`httpd` / `zxrescue` 表现为 `FIT validation failed (-22)`。
探针实验（仅改变 kernel/FDT 长度与偏移）确认：
- FDT 偏移非 8 的倍数（`probe_tiny` / `probe_k7_5m` / `probe_k8m`）：`-22`
- FDT 偏移为 8 的倍数（`probe_k1m` / `probe_k4m` / `probe_k7m`）：校验通过

修复：`zx_rescue_check()` 在 FDT 地址未 8 字节对齐时，将其复制到 `malloc(size + 8)`
得到的对齐缓冲区，后续 libfdt 校验与 `booti` 均使用该副本；失败路径释放。

## P2-A：RAM-only 救援通道

### `httpd`

- 访问页面 / API 正常，上传官方 `immortalwrt-zte-zx279133-...-initramfs.itb`
  （15,552,288 B，crc32 `dbf81de9`）后任务成功，从 RAM 启动 Linux 7.3.8。
- `/proc/cpuinfo`：`processor : 0`、`processor : 1`（双核）。
- `dmesg`：`psci: PSCIv1.0 detected in firmware`、
  `smp: Brought up 1 node, 2 CPUs`、`SMP: Total of 2 processors activated`。
- 负向测试：空/超长请求返回 HTTP 400；`bad_trunc.itb` → `-8`；
  `wrong_config.itb` → `-22`；`bad_hash.itb` → `-74`；`wrong_board.itb` → `-22`。
  失败后均正常返回控制台，不写 flash。

### `zxrescue`（YMODEM）

- 非法样例 `not_fit.bin`（2,058 B）：
  `zxrescue: FIT format check failed ...` → `FIT validation failed (-8)` →
  `Serial recovery failed: -8; returning to the console`，返回二级提示符。
- 官方 `immortalwrt-zte-zx279133-skyworth-<板型>-initramfs.itb`
  （15,552,288 B，crc32 `dbf81de9`）经 YMODEM 传输完成：
  - `## Total Size = 0xed4f20 = 15552288 Bytes`
  - `Recovery FIT validated; starting Linux from RAM...`
  - `Linux version 7.3.8`，`psci: PSCIv1.0 detected in firmware`，
    `SMP: Total of 2 processors activated`
  - `Run /init as init process` → `init: Console is alive` → `init: - watchdog -`
- 原始串口日志：`.tmp/p2a/zxrescue_05c2.log`（工作区临时证据）。
- 说明：`zxrescue` 的 YMODEM 在 115200 下传输 15.5 MB 约需 26 分钟；串口桥
  `tools/serial_bridge.py` 旧读循环每次等待 0.2 s 才返回 ACK，已改为按 `in_waiting`
  立即读取，避免人为降速。

## P0-D：只读 `zxboot`

- `mtd list` 正常返回：`spi-nand0` 256 MiB，15 个分区：
  `boot`、`kernel0`、`kernel1`、`others`、`parameter tags`、`usercfg`、
  `middleware`、`wlan`、`phoneapp0/1`、`osgi0/1`、`plugin_data`、`awifi`；
  ECC strength 8 / step 512 / bitflip threshold 6。
- `zxboot` 从 `kernel1` 读取 ZTE 头 + 纯 FIT，并启动成功：
  - `## Loading kernel (any) from FIT Image at 840001e0 ...`
  - `kernel@133` 4.6 MiB、`initramfs@133` 13.8 MiB、`fdt@133` 48.2 KiB
    均 `Verifying Hash Integrity ... OK`
  - `Starting kernel ...` → `Linux version 4.19.136+`
  - `CPU1: Jump to linux kernel entry`、`psci: PSCIv1.0 detected in firmware`
- 本轮 `zxboot` 启动的是原厂 `kernel1` 中的原厂镜像，不是 ZWRT 正式系统；
  后者需要先做 P2-B 写入。

## 未做 / 后续

- 残留回归：GigaDevice `GD5F2GM7UExxG` 颗粒 READID + reset 冒烟按用户决定不做（不回归）。
- 十轮冷启动循环：暂缓，后续如需要另开 issue 跟踪。
- P1-A 注入测试：后续已完成并接入 CI，见 [P1-A 测试记录](sk-d840n-p1a-tests.md)。
- 下一阶段：P2-B（原厂 U-Boot + RAM initramfs 安装 ZWRT 正式系统到 `kernel1` + 共享 UBI）。
