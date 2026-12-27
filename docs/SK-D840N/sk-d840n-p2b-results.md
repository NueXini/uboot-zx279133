# P2-B 单台实测结果：持久安装 ZWRT 正式系统

状态：**单台实测通过**（测试机 SPI-NAND 型号 `ef-aa-22`，Winbond 256 MiB，块 128 KiB、页 2048、OOB 128）。
交接与完整证据见 GitHub issue [NueXini/uboot-zx279133#5](https://github.com/NueXini/uboot-zx279133/issues/5)（已关闭）。

本次在 RAM initramfs 中执行 `sysupgrade -n` 写入 `kernel1` + 共享 UBI；重启后原厂 U-Boot 自动从 `kernel1` 启动 ZWRT 正式系统（squashfs + UBIFS overlay）；原厂 `=>` 与二级 U-Boot 恢复入口仍可进入。全程未手工 `saveenv`、未手工 `nand erase`、未写六个只读分区（`boot` 的 env 扇区由原厂 U-Boot 自身 saveenv 重写，见下文）。

## 本轮使用镜像

| 用途 | 文件 | 字节数 | CRC32 | SHA256 |
| --- | --- | --- | --- | --- |
| debug RAM FIT | `.tmp/art-05c2cd6b/zx279133-sk-d840n-debug/u-boot-sk-d840n-ram.itb` | 595200 (`0x91500`) | `c4ad29f3` | `b6de1eab3598a2de55c8a71a87232af095ed963d43684495fd3f08978ccf117d` |
| RAM initramfs FIT | `firmware/immortalwrt-zte-zx279133-skyworth_sk-d840n-initramfs.itb` | 15,552,288 (`0xed4f20`) | `dbf81de9` | `4a768f54cb5f1424b79456e36c7cde67165e569d9539573def4e2ee1ebc2c581` |
| ZWRT sysupgrade 包 | `firmware/immortalwrt-zte-zx279133-skyworth_sk-d840n-squashfs-sysupgrade.bin` | 16,158,994 (`0xf69112`) | `2d61fef3` | `f91d5daf3d4823898ee560b4651a3bdabff4b4e9e7225fdf5afdd9f271b3cffc` |

FIT 配置名：`conf@133`。

## 原厂环境变量扇区与写前备份

- 原厂 `boot` 分区（2 MiB）内，环境变量位于 **`0x180000–0x1e0000`**（3 个 128 KiB 擦除块），环境大小 790/131068 字节；引导本体在 `0x0–0x180000`，尾部 `0x1e0000–0x200000` 未被环境占用。
- 写前完整备份（RAM Linux 中 `dd` 导出并取回 PC，共 15 个文件 / 421 MiB）：`.tmp/p2b/live-bak/`，附 `SHA256SUMS`。

```text
boot.bin        (mtd0, 2MiB)     8c8b2b642070b066f7af1ac078e7af4fcc2d7f6411589c26ebda31f0bb72f34a
others.bin      (mtd3, 6MiB)     2337e6f68c7f88627fb118d83d6db1e0242df7766ea298b5c5da9a69d1597977
param_tags.bin  (mtd4, 4MiB)     d104dc94b871eb860cf78ef4319098f011df46f935e3056a1facd12a410407db
usercfg.bin     (mtd5, 8MiB)     40921728e8462af74f3e37fc8e13faa37861f9c1955e10ceec49f95e4a09fdf1
middleware.bin  (mtd6, 4MiB)     38a02aa63dcbc505ec1150775d826b9852d2eca66fa66d34909f4318f15c5c20
wlan.bin        (mtd7, 4MiB)     4df3709ad5fba0d1103426b10caa13bb11cba4f4ae7c64630c37e00a48b2d701
mtd1-ubiconcat0.bin (32MiB)      5638edfede0a790a630c32a67987ad3415975b57dbc846afd0192a80dbb0337f
mtd2-kernel1.bin    (32MiB)      5638edfede0a790a630c32a67987ad3415975b57dbc846afd0192a80dbb0337f
mtd8-ubiconcat1.bin (164MiB)     437fe9bf53d36d564d3b23cf5cfd5add79737a7f815a71102f2a6e5f78e1a924
phoneapp0/1.bin (各2MiB)         d83c53cb811607ac24c66668aeb803a791ef9baf4f5e43cc8d18665f91c007f3
osgi0/1.bin     (各30MiB)        39f47e40153a02ad5da2e35d39a904a6ae7cb4c24661752f155b7ded9ecf57bf
plugin_data.bin (96MiB)          a5eab24cdc79e4444ce108970fd9e4b3ad8c91fd3b5976e5595aad46f97f4b47
awifi.bin       (4MiB)           cd3517473707d59c3d915b52a3e16213cadce80d9ffb2b4371958fb7acb51a08
```

- 说明：实机原厂固件是 `U-Boot 2021.01-svn308776 (Dec 06 2024 - 14:34:44 +0800)` / 头内 `20241206143922`，与 `stock-backup/` 的 `20250417161359` 不同批次；**本次回退以 `.tmp/p2b/live-bak/` 为准**，`stock-backup/` 保持未动。

## 写前核对

- 原厂 `=>`：`np_init 1` → `np init ok`；TFTP 下发 595,200 字节 debug RAM FIT，`crc32 = c4ad29f3`；`bootm 0x84000000#conf@133` 进入二级 `SK-D840N>`；ping 验收 PASS（`host 192.168.88.100 is alive`、`RX ok` 行、PC ICMP + ARP 佐证）。
- `httpd` 上传 15,552,288 字节 initramfs 后进入 RAM Linux 7.3.8。
- RAM Linux `cat /proc/mtd` 共 10 项：`boot`、`ubiconcat0`、`kernel1`、`others`、`parameter tags`、`usercfg`、`middleware`、`wlan`、`ubiconcat1`，以及 196 MiB `ubi`（`mtd9: 0c400000 00020000 "ubi"`）。

## 写入过程

- 板端 `wget` 下载 `/tmp/fw.bin` 后核对 16,158,994 字节、SHA256 `f91d5daf…` 一致。
- `sysupgrade -n /tmp/fw.bin` 关键日志：

```text
verifying sysupgrade tar file integrity
Thu Jan  1 00:05:54 UTC 1970 upgrade: Erasing kernel1 (/dev/mtd2)...
Thu Jan  1 00:05:55 UTC 1970 upgrade: Writing pure-FIT image to kernel1 (/dev/mtd2)...
UBI device number 0, total 1568 LEBs (199098368 bytes, 189.8 MiB), available 1533 LEBs ...
Volume ID 0, size 68 LEBs (8634368 bytes, 8.2 MiB), name "rootfs"
Volume ID 1, size 1465 LEBs (186019840 bytes, 177.4 MiB), name "rootfs_data"
sysupgrade successful
reboot: Restarting system
```

- 无 `flash untouched`、无 `verification failed`。建 UBI 前 attach 报 `layout volume was not found` / error 22 是新建 UBI 的正常流程，随后 ubiformat 并建卷成功。

## 重启后启动链与系统验收

```text
U-Boot 2021.01-svn308776 (Dec 06 2024 - 14:34:44 +0800)
...
search kernel0 image failed
name is kernel1,offset is 0x2200000
read partition kernel1
...
[WARN] kernel0 is not valid, switch to kernel1
...
set bootargs,str is ... regioncode=0x133
Saving Environment to NAND... Erasing NAND...
...
config string: #conf@133
## Loading kernel from FIT Image at 88000000 ...
   Using 'conf@133' configuration
   Trying 'kernel-1' kernel subimage
     Description:  ARM64 OpenWrt Linux-7.3.8
     Load Address: 0x80200000
Starting kernel ...
[    0.000000] Linux version 7.3.8 ... #0 SMP PREEMPT Thu Dec 10 13:04:53 2026
[    2.295194] ubi0: attached mtd9 (name "ubi", size 196 MiB)
[    2.296357] block ubiblock0_0: created from ubi0:0(rootfs)
[    2.296368] ubiblock: device ubiblock0_0 (rootfs) set to be root filesystem
[    9.403318] UBIFS (ubi0:1): UBIFS: mounted UBI device 0, volume 1, name "rootfs_data"
```

- 重启后 `cat /proc/mtd` 仍为 10 项，`ubi` 196 MiB。
- 挂载：`/dev/root on /rom type squashfs (ro)`；`/dev/ubi0_1 on /overlay type ubifs (rw)`；`overlayfs:/overlay on / type overlay (rw)`；UBI 卷名为 `rootfs` / `rootfs_data`。
- 系统：`Linux 7.3.8 aarch64`，`/tmp/sysinfo/board_name = skyworth,sk-d840n`。

## 写后哈希对照与 env 说明

- 只读分区 `mtd3 / mtd4 / mtd5 / mtd6 / mtd7` 哈希与写前**完全一致**（见上表），未被写入。
- `kernel1`（`/dev/mtd2`）写后哈希：`5d3f469a33d7e5978663798324f5f306b661c13263de4adb720e31e642c92c11`；槽头 `99 99 99 99 44 44 44 44 55 55 55 55 aa aa aa aa` 正确，FIT 配置 `conf@133` 校验通过。
- 共享 UBI `mtd9`（196 MiB）= 原 `kernel0` 32 MiB + 原 `phoneapp0…awifi` 164 MiB，按 [刷写手册](sk-d840n-zwrt-flash.md) §3/§4，`sysupgrade` 覆盖原厂系统本体（原 `kernel0` 与 6 段应用区）；`boot / others / parameter tags / usercfg / middleware / wlan` 六个分区未写。
- 关于 `Saving Environment to NAND...`：这是**原厂 U-Boot 每次启动 zxboot 自身**对 env 区的重写（`0x180000–0x1e0000`），不是本轮操作；本轮未执行 `saveenv`，未改任何环境变量。因此：
  - `boot` 整体哈希 `8c8b2b64…` → `72a84d9bd0e92d1f8d6f0eb82ab8b63937a9c6235aa391056eaf5dd5f7c79192`，仅 env 扇区变化；
  - 0x0–0x180000 引导本体哈希 `68fe3852088b9f12f29034b8a2f07c05394b3e8ad25c9962b1863fe8ab9372f0` 与 0x1e0000–0x200000 尾部 `b5a41c3758763bbec72769fab4a2533bf2db0b6312d93d25a695f9e4b9e02260` 与写前完全一致；
  - 在 `=>` 下 `printenv` 确认：`bootcmd=zxboot`、`bootdelay=1`、`mtdparts` 15 项原样、`ipaddr=192.168.1.1`、`serverip=192.168.1.101`、Environment size 790/131068 均未变。
- 第二次重启后 `mtd0` 哈希稳定为 `72a84d9b…`，`mtd2` 为 `5d3f469a…`，只读分区不变。

## 恢复入口验证

- 从 ZWRT `reboot` 后成功打断原厂 autoboot 进入 `=>`，`printenv` 正常（见上）。
- TFTP 加载 debug RAM FIT：`Bytes transferred = 595200 (91500 hex)`；`crc32 0x84000000 0x91500 ==> c4ad29f3`；`bootm 0x84000000#conf@133` 进入二级 `SK-D840N>`。
- 二级 U-Boot 执行 `reset`，再次由 NAND 启动 ZWRT 成功（二次启动日志 `mtd0/mtd2` 哈希稳定）。
- 结论：原厂 `=>` 与二级 U-Boot（`httpd`/`zxrescue` 通道）恢复入口均可用，未写 NAND。

## 证据位置

- 写前备份：`.tmp/p2b/live-bak/`（含 `SHA256SUMS`，421 MiB）
- 串口/过程日志：
  - `tools/logs/round-20261226-220855.log`（上电 → stage1 TFTP → stage2 ping PASS）
  - `.tmp/p2b/sysupgrade.out`（sysupgrade 与首次重启全段）
  - `.tmp/p2b/recovery_reset_zwrt.log`（恢复验证重启到二次进系统全段）
  - `.tmp/p2b/recovery_stage2b.log`（TFTP + crc + bootm 进二级）
  - `.tmp/p2b/serial_session.log`（RAM Linux 核对/备份/写入全段）
- 交接评论：<https://github.com/NueXini/uboot-zx279133/issues/5#issuecomment-8095315660>

## 未做 / 后续

- 本轮未做任何 git commit/push。
- 未写 `boot` 引导本体、未换原厂 U-Boot；P3 完整首级替换仍待单独评估 DDR/EL3/安全启动/SLAVECPU。
- P0-C 十轮冷启动循环暂缓（`reset` WDT0 路径已在恢复验证中实测）；P1-A 注入测试后续已完成并接入 CI，见 [P1-A 测试记录](sk-d840n-p1a-tests.md)。
- ZWRT 实机业务功能（LAN/WAN/Wi-Fi/PON 等）另按系统验收推进。
