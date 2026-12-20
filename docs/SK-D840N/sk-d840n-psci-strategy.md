# SK-D840N / ZX279133 PSCI 策略

**状态：已定案并上板实测（run 4，2026-12-04：`started at EL1` + `PSCI v1.0 above us`，
双核可用）。** 关联
[ROADMAP](../ROADMAP.sk-d840n.md) 的 P0-C / P3，以及
[适配说明](../README.sk-d840n.md) 的「执行级别」。

## 结论

1. 本树默认不自带 PSCI：`# CONFIG_ARMV8_PSCI is not set`、
   `# CONFIG_SYSRESET_PSCI is not set`，复位走 `SYSRESET_ZX279133`（WDT0 超时）。
2. **Linux 的设备树不是本树的 DTS**：`zxboot` 走 `bootm <fit>#conf@133`，DT 来自
   内核槽 FIT 内的 `fdt@133`。所以策略只能“在交给 Linux 之前修 DT”，改
   `arch/arm/dts/zx279133-skyworth-sk-d840n.dts` 对 Linux 没有作用。
3. 板级在每次启动时自证：`board/zte/sk-d840n/sk-d840n.c` 的 `board_late_init()` 读
   `current_el()` 打印 `ZX279133: started at EL<n>`；EL3 说明下面没有 monitor，
   EL<3 则用 `PSCI_VERSION`（`0x84000000`，实现在 `board/zte/sk-d840n/smc.S`，
   避开了 PIE 下的固定寄存器内联汇编）再打印一行结论。
4. 无可用 monitor 时（EL3 且未开 `ARMV8_PSCI`，或 monitor 返回 `NOT_SUPPORTED`），
   `ft_board_setup()` 在 bootm 阶段把 Linux DT 降级为单核：删 `/psci`、删
   `/cpus/idle-states`、清每核 `cpu-idle-states` / `enable-method`、`cpu@1` 置
   `status = "disabled"`。
5. ~~双核（SMP）是里程碑，不是前置条件~~ **已实测可用**：run 4 上板打印
   `ZX279133: started at EL1` → `probing PSCI_VERSION via SMC` →
   `ZX279133: PSCI v1.0 above us`，即原厂 EL3 monitor 仍在我们下面服务，
   `zx_psci_unusable` 保持 false，`ft_board_setup()` 不动 Linux DT，双核照旧。
6. 本阶段我们跑在 **EL1**：原厂 `bootm` 把我们当 Linux kernel 直接跳进
   `0x86000000` 的 ARM64 image header，中间不做任何 EL 切换。所以
   `CONFIG_ARMV8_PSCI`（只能在 EL3 当提供者）在本阶段**既不可用也不需要**；
   等到 P2/P3 由 preloader 直接跳我们（那时是 EL3）才轮到自带 PSCI。

## 证据

| 观察 | 值 | 出处 |
| --- | --- | --- |
| 原厂 U-Boot 执行级别 | `el=3`，日志无任何 BL31/ATF 输出 | [P0-A 取证](sk-d840n-p0a-capture.md) 第一轮 |
| 原厂 Linux PSCI 客户端 | `PSCIv1.0 detected in firmware`、`Using standard PSCI v0.2 function IDs`、`SMC Calling Convention v1.0`、`Trusted OS migration not required` | 原厂 telnet `dmesg`（同上） |
| 双核确实由 PSCI 拉起 | `CPU1: Booted secondary processor 0x0000000001 [0x410fd034]`；引导日志里是 `SLAVECPU: Cpu = 00000001 online successfully in psci!` | `docs/HANDOFF-p0c.md` |
| Linux DT 的 `/psci` | `compatible = "arm,psci-0.2", "arm,psci"`、`method = "smc"`、`cpu_suspend = <0xc4000001>`、`cpu_off = <0x84000002>`、`cpu_on = <0xc4000003>`、`sys_poweroff = <0x84000008>`、`sys_reset = <0x84000009>` | 原厂 `kernel1` 槽 FIT 的 `fdt@133` |
| Linux DT 的 CPU 节点 | `cpu@0`/`cpu@1`：`compatible = "arm,cortex-a53", "arm,armv8"`、`enable-method = "psci"`、`clock-frequency = <0x3b9aca00>`；`/cpus/idle-states`：`entry-method = "arm,psci"`，`cpu-sleep-0` = `<0x10000>`、`cluster-sleep-0` = `<0x1010000>` | 同上 |
| 内核槽 FIT 组合 | `/configurations/conf@133 { kernel = …(gzip, load 0x80080000); fdt = "fdt@133" }`，`/images/fdt@133 { type = "flat_dt"; load = <0x0 0x82000000> }` | 原厂 `mtd6-kernel1.bin` 的 FIT |
| 厂商 PSCI 实现位置 | **就是 boot 分区里的原厂 U-Boot 本体**。`mtd1-boot.bin` 布局：`0x0–0xa000` 一级 preloader（包头 `00 02 00 14`，`0x10` 处 `"133s"`，`0x14` 处镜像长度 `0xa000`，尾部字符串 `secure uboot` @`0x9a56`）；`0xa000–0x20000` 全零填充；`0x20000` 起二级镜像 = 原厂 U-Boot（包头 `0a 00 00 14`，`0x8` 处加载地址 `0x88000000`，`0x10` 处 `0xa52a8` 为 `u-boot.bin` 长度，`0x20` 处 `0xb3d78` 为总长，`0xc52a8` 处是 gzip 成员、原名 `u-boot.dtb`）。字符串：`U-Boot 20…` @`0x92918`、`cmd/version` 文案 @`0x93eb7`、`psci-sysreset`/`arm,psci` @`0x999a35`、自定义 `init psci ok!!` @`0x9331b`、`SLAVECPU…` @`0x8c67c` | `stock-backup/mtd1-boot.bin` 头部与字符串偏移 |
| 厂商 PSCI 在真机上确实执行 | 原厂 U-Boot 在 `Starting kernel ...` 之后、跳进本工程镜像之前打印 `CPU0: Set slave cpu addr = 0x00211A8C` / `SLAVECPU: Cpu = 00000001 online successfully in psci!` / `init psci ok!!`，即 CPU1 被释放到 SRAM `0x00211A8C` 上运行 PSCI 固件。把上一行从「二进制里能找到这些字符串」升级为「实测这些分支被执行」 | `docs/logs/TTL_ psci-strategy_2.txt`（2026-12-04，run 3） |
| **本树实测自己的 EL 与 PSCI 版本** | 控制台原样三行：`ZX279133: started at EL1` / `ZX279133: probing PSCI_VERSION via SMC` / `ZX279133: PSCI v1.0 above us`。即我们被原厂当 kernel 跳到 EL1，且 `PSCI_VERSION`（`0x84000000`）经 SMC 返回 `0x00010000` = PSCI v1.0 | run 4（2026-12-04，commit `78d54858`，`.itb` 449,624 B / CRC32 `0x9bf5ff9c`） |
| 没有独立安全固件 | 全盘 256 MiB 搜不到 `NOTICE:  BL31` / `BL31: v` | `stock-backup/mtd0-whole.bin` |
| 本树的 EL 交接 | arm64 分支恒走 `armv8_switch_to_el2()`（`CONFIG_ARMV8_SWITCH_TO_EL1` 未启用）；`CONFIG_ARMV8_PSCI` 关闭时既不调 `armv8_setup_psci()` 也不调 `psci_update_dt()`，FIT 的 `/psci` 原样交给 Linux | `arch/arm/lib/bootm.c` |
| 本树能力边界 | EL3 的 SMC 处理器 `psci.o` 只在 `CONFIG_ARMV8_PSCI` 下编译；`psci_cpu_on`/`psci_cpu_on_64`/`psci_system_reset` 全是 weak 默认，返回 `ARM_PSCI_RET_NI`，必须由平台实现 | `arch/arm/cpu/armv8/Makefile`、`arch/arm/cpu/armv8/psci.S` |

## 为什么不能“复用厂商固件”

PSCI 提供者就是原厂 U-Boot 自己（它在 EL3）。preloader 交棒时 EL3 是空的，
所以“厂商固件提供 PSCI”只在一个场景成立：**P0-C 的 RAM 链式加载**——原厂
U-Boot 在 EL3 用 `bootm` 跳到我们。**实测落地在 EL1，不是先前推演的 EL2**：
原厂把我们当 Linux kernel 直接跳进 `0x86000000` 的 ARM64 image header，跳转前
不做任何 EL 切换，所以我们就在原厂 kernel 的入口级别（EL1）起来。
`arch/arm/lib/bootm.c` 里的 `armv8_switch_to_el2()` 只在我们**自己** bootm 别人时
才走，而且 `arch/arm/cpu/armv8/transition.S` 的 `switch_el` 在 EL1 直接 `br x4`，
不会去写 EL2 寄存器（从 EL1 写会 UNDEF）。
`VBAR_EL3` 仍指向原厂代码（其重定位副本在 `0x9ff3c000` 以上，我们限制在
`<0x88000000`，不冲突），SMC 因此仍会落到原厂处理器。这条路径可以用来验证驱动和
设备树可以复用厂商 PSCI，但一旦把 boot 分区里的原厂 U-Boot 换掉（P2/P3 的目标），
提供者随即消失——而那时我们由 preloader 直接跳，级别会是 EL3。

## 分路径矩阵

`board_late_init()` 的首行永远是 `ZX279133: started at EL<n>`，其后一行才是判据：

| 首行之后的输出 | 含义 | 行为 |
| --- | --- | --- |
| `ZX279133: no EL3 monitor below, Linux gets one CPU` | 我们就是最高 EL（EL3），原厂 U-Boot 不在内存 | DT 自动降级单核；SMP 需 `CONFIG_ARMV8_PSCI` + 平台 `psci_cpu_on_64()` |
| `ZX279133: probing PSCI_VERSION via SMC` 然后 `ZX279133: PSCI v1.0 above us` | 内存里还有原厂 EL3 处理器。**run 4 实测命中，首行是 `started at EL1`** | 不动 DT，Linux 双核可用 |
| `ZX279133: probing PSCI_VERSION via SMC` 然后 `ZX279133: no PSCI above us, Linux gets one CPU` | 有 EL3 固件但没实现 PSCI | DT 自动降级单核 |
| 只到 `ZX279133: probing PSCI_VERSION via SMC` 就没了 | 我们在 EL1/EL2 但 EL3 没装向量（SMC 变成未定义指令） | 说明这里不能发 SMC，需并回单核路径 |

## 上板判据（run 4 已执行，2026-12-04）

1. ~~控制台记录 `ZX279133: started at EL…` 及其后一行。~~ **已完成**：
   `started at EL1` → `probing PSCI_VERSION via SMC` → `PSCI v1.0 above us`。
2. 若 EL3：`zxboot` → `bootm` 应打印
   `PSCI: stripped /psci from the Linux DT, leaving cpu@0`；Linux 起来后
   `grep -c processor /proc/cpuinfo` = 1，且 `dmesg` 里没有 PSCI 相关报错或挂死。
3. 若 EL<3 且版本可用（**run 4 命中的分支**）：`zx_psci_unusable` 为 false，
   `ft_board_setup()` 立即返回、DT 不动；P0-D 跑 `zxboot` 后 Linux 的
   `dmesg | grep -i psci` 应仍出现 `PSCIv1.0 detected in firmware` 与
   `CPU1: Booted secondary processor`，`grep -c processor /proc/cpuinfo` = 2。
   **这一条尚未验证**，它是 P0-D 的第一个观察点。
4. 想手工复核，可在调试配置里用 `smc 0x84000000` 直接看返回值（`0x00010000` =
   PSCI v1.0、`0xffffffff` = 未实现），`smc 0x84000009` 还能直接试
   SYSTEM_RESET。这两个命令只在
   `configs/zx279133_sk-d840n_debug_defconfig` 里开（`CONFIG_CMD_SMC` +
   `CONFIG_ARM_SMCCC`），正式配置不开，避免多一个会 probe `/psci` 的客户端驱动。

## SMP 里程碑的前置取证（RAM 链式路径下已不需要）

run 4 实测 `PSCI v1.0 above us`，**双核在 RAM 链式路径下直接可用**：本树不需要实现
任何 `psci_cpu_on_64()`，只要不把 `/psci` 剥掉（`zx_psci_unusable` 为 false 时
`ft_board_setup()` 就是立即返回）。

下面这段只在 **P2/P3（由 preloader 直接跳我们，那时是 EL3）** 才重新变成前置：
原厂拉起 CPU1 走的是自己的 `SLAVECPU` 分支（字符串
`SLAVECPU: Cpu = %08x online successfully in psci!` 位于 `mtd1-boot.bin` 的
`0x8c67c`）。要那时自带 PSCI，需要从该 blob 反汇编出 `psci_cpu_on` → `SLAVECPU` 之间
的写操作（TOPCRM 侧的上电/释放寄存器），然后在本树实现：

- `psci_cpu_on_64()`：写释放寄存器 + `sev`
- `psci_system_reset()`：复用 WDT0 超时路径（与 `SYSRESET_ZX279133` 同一常量）

本机没有 aarch64 反汇编器，可在 CI 里加一步
`aarch64-linux-gnu-objdump -D -b binary -m aarch64`，输入取 `mtd1-boot.bin` 的
`0x20000–0xc52a8`（原厂 `u-boot.bin` 本体，加载地址 `0x88000000`），按 `0x8c67c`
的字面量地址反查 xref，产物不入库、只出报告。

## 未决与风险

- ~~**我们自己的 EL 还没测过**~~ **已测：run 4 = `EL1` + `PSCI v1.0 above us`**。
  run 1 日志里的 `el=3` 是原厂 U-Boot 启动横幅自报的（出现在它自己的
  `Disable watchdog.` 之后），不是我们的。EL1 意味着我们既不能、也不需要当 PSCI
  提供者；`P0-D` 要验证的是 Linux 侧双核是否照旧（见上板判据第 3 条）。
- 探测在 EL<3 时会真的执行一次 SMC，进入原厂 EL3 处理器。只调用无副作用的
  `PSCI_VERSION`；若某批次固件返回 `NOT_SUPPORTED`，只是打印降级，不会挂死。
- `reset` 的 WDT0 路径仍未实测（P0-C 遗留），与 PSCI `SYSTEM_RESET` 无关。
- P2 写 NAND 之后若仍由原厂 U-Boot 加载，则双核/单核结论随路径而变，需要在
  P2 记录里写明当时走的是哪条路径。
