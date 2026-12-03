# SK-D840N P0-A 原厂取证清单

**状态：第一轮已完成（2025，原始日志 `../docs/TTL_UBoot_Command.txt`）。**
第二轮已执行第 1 项（原始日志 `../docs/TTL_UBoot_Command2.txt`），槽头布局已实测确认；
Linux 侧三项（PSCI、32 MiB 保留区用途、复位手段）仍未知。
结论已合并进 [README](../README.sk-d840n.md)；本文件保留方法、已确认结果和剩余清单。

## 第一轮已确认（不再是假设）

| 项 | 实测值 |
| --- | --- |
| U-Boot | `2021.01-svn308776 (Apr 17 2025)`，有命令提示符 |
| 执行级别 | `el=3`，无 BL31/ATF 输出 → U-Boot 自己就是 EL3 |
| CPU / DDR | A53 x2 @1000 MHz；DDR3 8bit 1600 Mbps，512 MiB @`0x80000000` |
| 重定位 | `relocaddr=0x9ff3c000`，`reloc off=0x17f3c000` |
| FDT / 栈 / TLB | `fdt_blob=0x9f6efd40`（`0xc0a0`），`sp start=0x9f6efd30`，TLB `0x9fff0000` |
| LMB reserved | `[0x91000000,0x93000000)` 32 MiB；`[0x9f6ee080,0x9fff0000)` |
| multi-dtb FIT | `0x82b00000` |
| NAND | `c8-92-c8` GigaDevice/ESMT，256 MiB，128 KiB 块，2048+64 |
| 环境 | 存于 NAND（131068 字节）；`bootcmd=zxboot`，`bootdelay=1` |
| 网络 | `ipaddr=192.168.1.1`，`serverip=192.168.1.101`，`ethaddr` 已设置 |
| 关键命令 | `bootm`/`loady`/`loadx`/`loadb`/`tftpboot`/`bootp`/`ping`/`memtester`/`nand`/`mtd`/`md`/`mw`；**无** `booti`/`go`/`mmc`/`usb`/`fatload` |

由此固定的两个设计点：`CONFIG_TEXT_BASE=0x86000000` 可用（在 `0x82b00000`
原厂 FIT 之上、`0x91000000` 保留区之下）；原厂无 BL31，因此本树去掉了
`CONFIG_SYSRESET_PSCI`，PSCI 提供者问题留到第二轮。

## 第二轮：第 1 项已完成

### 已确认：槽头布局（`kernel0` 与 `kernel1`）

在 `0x8f000000` 读缓冲区执行（不用 `0x84000000`，避开 `0x82b00000` 的 multi-dtb FIT）：

```
mtd read kernel0 0x8f000000 0 0x800 ; md.b 0x8f000000 0x120 ; crc32 0x8f000000 0x800
mtd read kernel1 0x8f000000 0 0x800 ; md.b 0x8f000000 0x120 ; crc32 0x8f000000 0x800
```

结果：**两个槽的第一个 2048 字节页逐字节相同**，`crc32` 均为 `a9c99f6c`，
说明头部声明的是同一份载荷，设备仍是原厂镜像。

| 校验点（`board/zte/sk-d840n/zxboot.c` 的假设） | 实测 | 结论 |
| --- | --- | --- |
| magic `0x00` | 16 字节 outer magic 与 `zx_magic[]` 一致 | 已确认 |
| `header+0x5c == 0x1e0` | `0x1e0` | 已确认 |
| `0x58` fit_size | `0x0129ee63` | 已确认 |
| `total == 0x1e0 + ALIGN(fit_size,16)`（`0x54`、`0x68`） | 均为 `0x0129f050` | 已确认 |
| `0x64` / `0x6c` 为 0（纯 FIT） | 均为 `0` | 已确认 |
| `0x110` 头 CRC32 | `0x852fe247` == `crc32(header+0x14,0xfc)` | 已确认 |
| `0x60` 载荷 CRC32 | `0x2fec7cea` | 待全槽读取验证 |
| `0x104` / `0x108` | `0x01000000` / `0` | 原厂字段，`mkfw` 留 0，含义未知 |

`0x70` 的 32 字节槽位表与 `ZWRT/.../mkfw/zte-onu-mkfw.py` 的 `SLOT_PART_BOUNDS`
逐字节一致。`fit_size` 对应 18.62 MiB，槽内余量 `0xd60fb0`。

顺带取得的其他证据：

- `mtd list` 的 14 个分区名称/边界与本树 DTS 完全一致；`whole` = `0x10000000`（256 MiB）。
- `nand info`：page 2048、OOB 64、erase 131072、`bbt options 0x30`。
- `mtd bad kernel1`：**空列表**，即该槽没有标记坏块 —— P0-D 的线性读取基准。
- `boot` 分区首 0x20 字节：`00 02 00 14`、然后 12 个零字节，0x10 处为 `"133s"`，
  0x14 处为 `00 a0 00 00`；格式未解析。

### 仍然未知的三项

1. **是否使用 PSCI**。进入原厂 Linux 后取 `grep -c processor /proc/cpuinfo`
   与 `dmesg | grep -i psci`。若是 PSCI 客户端，本 U-Boot 必须启用
   `ARMV8_PSCI` 并实现 ZX279133 的 `psci_system_reset()`；若是单核启动且无
   PSCI，则 Linux 侧不需要它，但双核 SMP 将不可得。
2. **`[0x91000000,0x93000000)` 32 MiB 的用途**。线索：ZWRT 的 SE-DDR 固定区也在
   `0x91000000`。可尝试原厂 Linux 下 `cat /proc/iomem` 与 `dmesg | grep -i se`。
3. **复位/看门狗寄存器**。原厂 `reset` 可用，但它在我们这一层无法复用；
   已知寄存器在 `ZWRT/target/linux/zte/patches-7.3/140-watchdog-zx279133.patch`
   （base `0x14f09000`，reset 路由 syscon `0x10e10208`），仍需用
   `dmesg | grep -i wdt` 确认原厂 Linux 是否已接管该控制器。

## 附：原始方法（保留）

- 3.3 V USB-TTL 接原厂调试串口，115200 8N1，日志存文本文件。
- 冷启动 + 软重启各一份，区分冷热差异。
- 采集前记：批次/丝印、固件版本、NAND 型号（`cat /proc/mtd`、`dmesg | grep -i nand`）。
- 不要用「应该可以」；每项只允许 **已确认 / 推测 / 未知**。
- 不要把未脱敏的整机日志（MAC/SN/PON 凭据）提交进仓库。
