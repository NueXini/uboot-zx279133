# SK-D840N P0-A 原厂取证清单

**状态：第一轮已完成（2025，原始日志 `../docs/TTL_UBoot_Command.txt`）。**
结论已合并进 [README](../README.sk-d840n.md)；本文件保留方法、已确认结果和第二轮清单。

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

## 第二轮：仍然未知的四项

1. **槽头布局**（最关键）。在串口上：
   `mtd read kernel0 0x84000000 0 0x200` 然后 `md.b 0x84000000 0x30`，
   再用 `mtd read kernel1 ...` 取 `kernel1` 头。验证 `zxboot.c` 假设的
   `ZX_HEADER_SIZE=0x1e0`、magic `99999999 44444444 55555555 aaaaaaaa`、
   `fit_size` 在 `header+0x58`、`header+0x5c == 0x1e0`。**只读命令，不写 NAND。**
2. **是否使用 PSCI**。进入原厂 Linux 后取 `grep -c processor /proc/cpuinfo`
   与 `dmesg | grep -i psci`。若是 PSCI 客户端，本 U-Boot 必须启用
   `ARMV8_PSCI` 并实现 ZX279133 的 `psci_system_reset()`；若是单核启动且无
   PSCI，则 Linux 侧不需要它，但双核 SMP 将不可得。
3. **`[0x91000000,0x93000000)` 32 MiB 的用途**。线索：ZWRT 的 SE-DDR 固定区也在
   `0x91000000`。可尝试原厂 Linux 下 `cat /proc/iomem` 与 `dmesg | grep -i se`。
4. **复位/看门狗寄存器**。原厂 `reset` 可用，但它在我们这一层无法复用；
   找到 watchdog 或 reset 控制器寄存器后，才能实现 `sysreset` 驱动并把
   `reset` 命令还回来。线索：本树 ZWRT 的 `140-watchdog` 补丁。

## 附：原始方法（保留）

- 3.3 V USB-TTL 接原厂调试串口，115200 8N1，日志存文本文件。
- 冷启动 + 软重启各一份，区分冷热差异。
- 采集前记：批次/丝印、固件版本、NAND 型号（`cat /proc/mtd`、`dmesg | grep -i nand`）。
- 不要用「应该可以」；每项只允许 **已确认 / 推测 / 未知**。
- 不要把未脱敏的整机日志（MAC/SN/PON 凭据）提交进仓库。
