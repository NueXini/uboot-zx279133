# SK-D840N P0-A 原厂取证清单

**状态：第一轮已完成（2025，原始日志 `../docs/TTL_UBoot_Command.txt`）。**
第二轮已完成：槽头布局（`../docs/TTL_UBoot_Command2.txt`）与 Linux 侧三项
（`../docs/Telnet_Info.txt`，原厂 telnet 会话）。结论已合并进
[README](../README.sk-d840n.md)；本文件保留方法、已确认结果和剩余清单。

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

### 已确认：Linux 侧三项（原厂 telnet，`../docs/Telnet_Info.txt`）

#### 1. 原厂 Linux 是 PSCI 客户端（双核靠 PSCI 起来）

```
grep -c processor /proc/cpuinfo          -> 2
dmesg | grep -i psci:
  psci: PSCIv1.0 detected in firmware.
  psci: Using standard PSCI v0.2 function IDs
  psci: Trusted OS migration not required
  psci: SMC Calling Convention v1.0
smp: Bringing up secondary CPUs ...
CPU1: Booted secondary processor 0x0000000001 [0x410fd034]
```

结论：**原厂 U-Boot 在 EL3 提供 PSCI，Linux 通过 SMC 把 CPU1 拉起来**（`0x410fd034`
= Cortex-A53 r0p4）。`Trusted OS migration not required` 与「没有 BL31」相互印证。

两轮之后又用原厂备份把这句结论定到了字节级（见下方「第三轮」）：提供者不是任何
独立安全固件，而是 boot 分区里那份 U-Boot 自身。因此“复用厂商 PSCI”只在原厂
U-Boot 仍在内存的 RAM 链式路径上成立。策略与分支见
[PSCI 策略](sk-d840n-psci-strategy.md)；`smp` 双核在硬件上确实可用，不是单核机器。

#### 2. `[0x91000000,0x92ffffff)` 32 MiB 在 Linux 侧同样保留

- `/proc/iomem`：`91000000-92ffffff : reserved`，**没有驱动名**，也不是任何
  `request_mem_region` 的拥有者。
- 同一份 `dmesg` 里另有一块 PON/IDM 统计区：`idm_ddr_phy_start 0x80b23000,
  idm_ddr_size 0xee5000`（15.6 MB）、`zx_resv_mem: ... size 0x3245000`（52.7 MB，
  含 `pon_rsvmem`），与 32 MiB 无关。
- `Memory: 405172K/524288K available (... 119116K reserved)`。

结论：用途仍未命名（推测是 SE-DDR/安全引擎固定区），但已确认 **原厂 U-Boot 与
原厂 Linux 都不使用它**。本树 DTS 的 `vendor-secure@91000000 { no-map }` 保持，
重定位/加载也不得进入该区间。

#### 3. 看门狗已被原厂 Linux 接管，计数时钟 2048 Hz

```
zx_wdt 14f09000.wdt: zxwdt[0]: heartbeat 8 sec, clock 2048
zx_wdt 14f0a000.wdt: zxwdt[1]: heartbeat 8 sec, clock 2048
zx_wdt 14f0b000.wdt: zxwdt[2]: heartbeat 8 sec, clock 2048
zx_wdt 14f0c000.wdt: zxwdt[3]: heartbeat 8 sec, clock 2048
(490):Starting Watchdog Timer...   wdt debug: nr_cpu_ids= 2
14f09000-14f09fff : wdt@14f09000
14f0a000-14f0afff : wdt@14f0a000
14f0b000-14f0bfff : wdt@14f0b000
14f0c000-14f0cfff : wdt@14f0c000
```

结论：厂商确实把 WDT 当复位手段（4 个实例都 start 了 8 s heartbeat），且**计数
时钟是 2048 Hz**（`32768 / 16`），不是 ZWRT 补丁里写的 `32768 / 32 = 1024`。
`drivers/sysreset/sysreset_ZX279133.c` 因此按 16 分频取 reload 值（1023→2047），
并把等待拉长到 5 s，以覆盖分频实际为 32 的保守情况。

### 顺带取得的硬件事实

| 项 | 实测 |
| --- | --- |
| 串口 | `serial@10d0d000`，`0x1000`，PL011 rev1，irq 16 |
| SFC / NAND | `zx-spifc 10d0f000.spifc: spifc rate is set to 125000000`（本树 DTS 限 50 MHz、单线） |
| 另一个 SPI | `zx_spi 14f06000.ssp`，`spi0.0` mode 0、8 bpw，请求 500 kHz，实际 `set rate to 961539` |
| GPIO | `gpio@10d10000/40/80/c0/100`，5 个 bank，每个 `0x40` |
| 外设复位 | `zx2967-reset 10e10060.toprst: cnt 32`、`10e10070.localrst: cnt 64`（**只复位外设，不是 SoC 复位**） |
| 中断控制器 | `GICv3: Distributor has no Range Selector support` |
| 温度/PVT | `pvt@10e70000`，`temp 0x166` |
| 分区 | `dynamic partitions parse`：`0x4c00000-0x5400000 : "usercfg"`（8 MiB） |
| 启动选择 | `[bspdriver] kernel offset: 0x200000, active partion: 0` |
| USB | 4 个 `usb3` 实例（SerialNumber 属设备标识，不记录） |
| PCIe | `15200000.pcie`、`15202000.pcie`（`link up val` 在 0/1 间抖动，本树未移植） |

### 已实现、待硬件验证

复位路径（P0-C 第 5 项）：寄存器已全部确定，无需再取证。WDT0 在 `0x14f09000`
（`CONFIG 0x04`、`LOAD 0x08`、`STATUS 0x10`、`FEED 0x18`、`LOCK 0x1c`，每次写入
都带 `0x12340000` key），时钟 gate 在 LSP1 时钟控制器 `0x14f00000 + 0x34` 的
bit 0/1，复位路由在 TOPCRM `0x10e10208` 的 bit 4（来源
`ZWRT/target/linux/zte/patches-7.3/140-watchdog-ZX279133.patch`）。
`drivers/sysreset/sysreset_ZX279133.c` 已据此实现，**还没在硬件上跑过**。

## 附：原始方法（保留）

- 3.3 V USB-TTL 接原厂调试串口，115200 8N1，日志存文本文件。
- 冷启动 + 软重启各一份，区分冷热差异。
- 采集前记：批次/丝印、固件版本、NAND 型号（`cat /proc/mtd`、`dmesg | grep -i nand`）。
- 不要用「应该可以」；每项只允许 **已确认 / 推测 / 未知**。
- 不要把未脱敏的整机日志（MAC/SN/PON 凭据）提交进仓库。

## 第三轮：PSCI 提供者的二进制归属（离线，用原厂备份）

目的：第二轮只看了 dmesg，无法回答「EL3 上的 PSCI 是独立固件还是原厂 U-Boot」。
用 `stock-backup/mtd0-whole.bin`（256 MiB）与 `mtd1-boot.bin`（2 MiB）静态取证。

| 观察 | 值 |
| --- | --- |
| `boot` 分区头部 | `0x0`：`00 02 00 14` + 12 个零；`0x10`：`"133s"`；`0x14`：`00 a0 00 00` → 一级镜像长度 `0xa000` |
| 一级 preloader | `0x0–0xa000`，尾部字符串 `secure uboot` @`0x9a56`；之后到 `0x20000` 全零填充 |
| 二级镜像（原厂 U-Boot） | `0x20000` 起：包头 `0a 00 00 14`、`0x8` 处加载地址 `0x88000000`、`0x10`/`0x18` 处 `0xa52a8`（`u-boot.bin` 长度）、`0x20` 处 `0xb3d78`（含 dtb 的总长）；`0xc52a8` 处是 gzip 成员，原名 `u-boot.dtb`；内容到 `0x18a000` 左右结束 |
| 原厂 U-Boot 字符串 | `U-Boot 20…` @`0x92918`（镜像内偏移 `0x72918`）、`print monitor, compiler and linker version`（`cmd/version.c` 文案）@`0x93eb7`、`psci-sysreset` @`0x999a35`、`arm,psci` @`0x999a43`、`System reset not supported on this platform` @`0x9999bb` |
| 厂商自定义 PSCI | `init psci ok!!` @`0x9331b`、`SLAVECPU: Cpu = %08x online successfully in psci!` @`0x8c67c`（这两条不在本树源码里，属厂商私有代码） |
| 独立安全固件 | 全盘搜 `NOTICE:  BL31`、`BL31: v`：**0 命中**（`arm-trusted-firmware` 只出现在 U-Boot 自己的 `boot/image.c` 字符串里） |

结论：**没有独立 EL3 固件，PSCI 由 boot 分区里的原厂 U-Boot 在 EL3 上实现**
（自带 `SLAVECPU` 的 CPU_ON 路径与 `sysreset_psci`）。这把第二轮的推断补成了
可复核的事实，也决定了本树的策略：`ARMV8_PSCI` 的 CPU1 释放寄存器要从这段
`SLAVECPU` 代码反推，而不是去别处找「厂商固件」。详见
[PSCI 策略](sk-d840n-psci-strategy.md)。
