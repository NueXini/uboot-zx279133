# Skyworth SK-D840N / ZTE ZX279133

本目录基于 [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x)，新增独立的
ZX279133 SoC 与 SK-D840N 板级目标。基础提交为 `339ff442`。

后续工作、依赖和验收标准见 [ROADMAP.sk-d840n.md](ROADMAP.sk-d840n.md)。

**当前交付是已在单台 SK-D840N 上实测通过的 RAM 第二阶段 U-Boot；原厂 U-Boot 未替换。完整首级替换（P3）已有离线自研骨架 `p3spl/`（CI 编译 + 静态校验通过，未上板/未刷写）。**
RAM 启动与恢复通道结果见
[`docs/SK-D840N/sk-d840n-p2a-p0d-results.md`](docs/SK-D840N/sk-d840n-p2a-p0d-results.md)，
持久安装 ZWRT 正式系统结果见
[`docs/SK-D840N/sk-d840n-p2b-results.md`](docs/SK-D840N/sk-d840n-p2b-results.md)。
构建产物的尺寸、段范围与镜像头核对结果见
[`docs/SK-D840N/sk-d840n-p0b-build.md`](docs/SK-D840N/sk-d840n-p0b-build.md)。
继续由原厂 bootloader 完成 DDR 训练、PLL/电源、串口 pinmux 和 EL3 初始化；
本阶段在原厂启动 Linux 的位置接管。已有 ZWRT DTS 和驱动不能确定首级启动头、
DDR 训练、安全启动及 boot 分区内部布局，因此输出文件不能直接替换 flash 中的
boot 分区。

原厂串口取证结论见 [`docs/SK-D840N/sk-d840n-p0a-capture.md`](docs/SK-D840N/sk-d840n-p0a-capture.md)，
原始日志为上级目录 `docs/TTL_UBoot_Command.txt`。下面标注「已确认」的行来自该日志，
未标注的仍是设计假设。

## 已接入的路径

- ARM64 Linux Image 头与 `conf@133` RAM FIT，便于通过厂商 Linux 启动接口实验。
- ZTE PL011 变体串口，32 位 MMIO，继承 115200 波特率，不改写原厂时钟/分频。
- 16 位 GPIO bank 驱动；reset 按钮和 power LED 节点。不配置 pinmux，也不自动点灯。
- 轮询 SPI-MEM 控制器、SFC 时钟 gate/divider、SPI-NAND/MTD，单线、最高 50 MHz。
  原厂 Linux 里同一控制器报 `zx-spifc 10d0f000.spifc: spifc rate is set to
  125000000`，说明硬件上限明显高于本树现值，放宽需先验证 FIFO 时序。
- SK-D840N 十四个厂商固定分区，均设为只读；环境变量仅在 RAM 中。
- `zxboot`：跳坏块读取 `kernel1`，使用 NAND core 的 on-die ECC，验证厂商头
  magic、头 CRC32、长度和 FIT CRC32，只接受载荷内嵌的 FIT，再调用
  `bootm ...#conf@133`。槽头/FIT 解析已拆到 `zxboot_parse.c`，
  13 个真实实现的沙箱注入用例由 CI 的 `sandbox P1-A tests` 执行，见
  [P1-A 测试记录](docs/SK-D840N/sk-d840n-p1a-tests.md)。
- 补齐 UNIM UM19A1HISW（`b0:24`）和 FMSH FM25S02A（`a1:e5`）识别及 ECC/OOB。
- 坏块标记读取错误不再被布尔化吞掉：SPI-NAND、NAND core、分区扫描和 `mtd`
  命令均区分读取失败与坏块结论，已由沙箱注入测试覆盖。
- 系统复位走 WDT0：`drivers/sysreset/sysreset_ZX279133.c` 打开 LSP1 的两个 WDT0
  时钟 gate 与 TOPCRM 里的复位路由，在 `reset` 时给 WDT0 装 1 s 超时并等待过期；
  平时不启计数器。寄存器与 key 前缀取自 ZWRT 的 140 watchdog 补丁；计数时钟按
  原厂 Linux 的 `zxwdt[0]: heartbeat 8 sec, clock 2048` 取 16 分频（若分频实为
  补丁里的 32，则实际超时约 2 s，仍在 5 s 等待窗口内）。
- 串口 `loadb` / `loady`、FIT/Linux 启动命令及 `bootmenu`。
- 继承 NPPT 的 LAN2/LAN3/LAN4 轮询以太网（SMAC1..3、硬件口 2..4、MDIO0 PHY
  0xb..0xd）。三个端口共享一套 IDM/DMA，DTS 暴露 `eth0`/`eth1`/`eth2`，
  可用 `ethact`/`ethprime` 选择，或由 `ethrotate` 轮询。

尚未接入 LAN1（2.5G）、TFTP、HTTP 恢复、PON、USB、持久环境或刷写/升级流程。
AN758x 的 Web 页面依赖其以太网驱动和板级升级逻辑，不能直接用于此 SoC。
网口 PHY 建链之外，还需要移植 NPPT/IDM/BMU、微码和收发队列。
（后续已接入 IDM、收发队列和 BMU/SE hash 初始化；时钟、PPU 路由和微码仍来自
原厂 `np_init`，见下文「RAM 与入口约定」。）

## 构建入口（使用已有环境）

本次开发按要求没有安装工具链、准备本地编译环境或执行编译。
以下命令供已有 AArch64 交叉编译环境使用；脚本不会下载或安装依赖。

```sh
CROSS_COMPILE=aarch64-linux-gnu- JOBS=4 bash build-zx279133.sh
# 可将输出目录作为第一个参数传入；默认 out/sk-d840n
```

等价板级配置为 `make O=out/sk-d840n zx279133_sk-d840n_defconfig`。
脚本构建后调用本树 `tools/mkimage`，生成：

| 文件 | 用途 |
| --- | --- |
| `out/sk-d840n/u-boot.bin` | 带 ARM64 Image 头和附加控制 DTB 的 RAM 第二阶段 |
| `out/sk-d840n/u-boot-sk-d840n-ram.itb` | Linux 类型、未压缩、含 SHA256 的 `conf@133` FIT |

RAM FIT 不带 ZTE flash 槽头，不是 ZWRT sysupgrade 包，也不生成原厂 boot 区刷写镜像。
`build-an758x.sh` 及 `tf-a/` 是 fork 保留的 AN758x 上游实现，此目标不调用它们。

## RAM 与入口约定

### 已从原厂 `bdinfo` / `printenv` 确认

| 区域 | 地址 / 范围 | 来源 |
| --- | --- | --- |
| 实际 DDR | `[0x80000000, 0xa0000000)`，512 MiB，DDR3 8 bit 1600 Mbps | 启动日志 + `bdinfo` DRAM bank |
| 原厂 U-Boot 重定位 / FDT / 栈 | `[0x9f6ee080, 0x9fff0000)` | `relocaddr=0x9ff3c000`、LMB `reserved.reg[1]` |
| 原厂 TLB | `0x9fff0000` 起 | `bdinfo` TLB addr |
| 原厂保留区 | `[0x91000000, 0x93000000)`，32 MiB，用途未查明 | LMB `reserved.reg[0]`；原厂 Linux `/proc/iomem` 同区间也仅报 `reserved`，无驱动 |
| 原厂 multi-dtb FIT | `0x82b00000` | `multi_dtb_fit` |
| 原厂栈顶 | `0x9f6efd30` | `sp start` |

由此，`0x86000000` 位于原厂 FIT 区之上、32 MiB 保留区之下，**已确认未被原厂
U-Boot 自身占用**；链接地址沿用不变。原厂保留的 `[0x91000000, 0x93000000)`
已加入本树 `reserved-memory`，在查明用途前不交给 Linux。

### 本阶段布局

| 区域 | 地址 / 范围 |
| --- | --- |
| 本阶段 MMU 普通内存窗口 | `[0x80000000, 0x88000000)`，128 MiB |
| NPPT BMU / SE hash 保留窗口 | `[0x88000000, 0x8a000000)`，各 16 MiB；位于 `ram_top` 之上，由 `CONFIG_LMB_LIMIT_DMA_BELOW_RAM_TOP` 以 `LMB_NOOVERWRITE` 预留，DTS `reserved-memory` 同时声明该 carveout；MMU 映射为 Device-nGnRnE |
| U-Boot 链接/入口 | `0x86000000` |
| 实测镜像占用 | `0x86000000` 起 435,240 B，止于 `0x8606a428`（含 Image 头与附加控制 DTB） |
| 重定位、malloc、栈 | 从 `0x88000000` 向下分配，malloc 配额 16 MiB |
| 初始栈 | 相对 BSS + `0x80000`，由 ARM64 通用启动代码计算 |
| 厂商槽读取缓冲区 | `0x84000000`，最大 `0x01f80000` 字节 |
| Linux FIT 内核 load/entry | ZWRT 使用 `0x80200000` |
| 自动 bootm 分配范围 | `bootm_low=0x80000000`，`bootm_size=0x06000000` |
| 最大内核解压空间 | `0x03e00000`，62 MiB |

原厂 `printenv` 中**没有 `loadaddr`**：向本阶段传镜像时必须显式给出地址。
原厂 `bootdelay=1`，可中断窗口只有 1 秒；需要更长窗口时用 `setenv bootdelay 3`
（只在 RAM 中生效，**不要 `saveenv`**，该命令会写 NAND 环境区）。

### 构建产物（实测）

以 `95a3e70c` 的 CI run `47105239609` 为准，详见
[构建记录](docs/SK-D840N/sk-d840n-p0b-build.md)。

| 产物 | 字节 | SHA256（前 8 位） |
| --- | --- | --- |
| `u-boot.bin`（Image 头 + 代码 + 附加 DTB） | 435,240 | `85da13e6` |
| `u-boot.dtb` | 7,512 | `b4d57863` |
| `u-boot-sk-d840n-ram.itb` | 443,792 | `5130370d` |

ELF 入口与 FIT `load`/`entry` 均为 `0x86000000`；`__bss_end` 在 `0x86060390`，
可执行映像止于 `_end=0x860686d0`，其后 7,512 B 是与 `u-boot.dtb` 逐字节相同的
控制 DTB。`u-boot.bin` 占 1408 KiB flat-slot 预算的 30.2%，未触发超预算告警。

Image 头声明 `text_offset=0x06000000`（`TEXT_BASE − 0x80000000`）、
`image_size=890,168`、`flags=0x0a`。`booti_setup()` 据此反算的落点仍是
`0x86000000`，`flags` bit3 也允许该基址，因此标准 `bootm` 不会搬移镜像——
但这是静态推演，仍以原厂串口实测为准。`image_size` 含 512 KiB 初始栈余量，
比实际载荷大 454,928 B，不是文件长度。

### 执行级别

原厂 U-Boot 打印 `el=3`，日志中没有任何 BL31/ATF 输出，`bdinfo` 的 LMB
也没有固件区。因此本 SoC **没有独立的 EL3 安全固件**，原厂 U-Boot 自身就是
EL3 的 PSCI 提供者。

**本树的实测（run 4，2026-12-04）**：RAM 第二阶段被原厂当 kernel 跳到 **EL1**
（它不做 EL 切换），控制台原样三行：

```
ZX279133: started at EL1
ZX279133: probing PSCI_VERSION via SMC
ZX279133: PSCI v1.0 above us
```

即 `PSCI_VERSION` 经 SMC 返回 `0x00010000`，原厂 EL3 处理器仍在服务，`/psci`
不剥、双核照旧。EL1 也意味着本阶段既不能（需 EL3）也不需要自带 PSCI。

后果：

- `SYSRESET_PSCI` 不可用——从 EL3 发 SMC 会落回我们自己的 EL3 向量表。已从板级
  配置中去掉，改为 `SYSRESET_ZX279133`：SoC 没有可一步写入的复位寄存器，
  `reset` 通过 WDT0 超时实现（见「已接入的路径」）。该路径已在 P2-B 恢复验证中
  实测通过（串口打印 `reset route 0x0:0x10, 1 s` → `reset through WDT0 (wdt)`，
  随后原厂 U-Boot 冷启动并再次进入 ZWRT），见
  [P2-B 结果](docs/SK-D840N/sk-d840n-p2b-results.md)；十轮冷启动循环 10/10 通过，见 [C-6 结果](docs/SK-D840N/sk-d840n-p0c-c6-results.md)。
- 双 A53 的 SMP 走 PSCI，已实测确认。原厂 Linux：`grep -c processor
  /proc/cpuinfo` = `2`，`psci: PSCIv1.0 detected in firmware.` / `Using standard
  PSCI v0.2 function IDs` / `Trusted OS migration not required`，
  `CPU1: Booted secondary processor 0x0000000001 [0x410fd034]`。所以原厂 U-Boot
  是在 EL3 上真正的 PSCI 提供者（`psci_cpu_on` 可用），双核不是单核假象。
  后果与已落地的处理（详见 [PSCI 策略](docs/SK-D840N/sk-d840n-psci-strategy.md)）：

  - 提供者是原厂 U-Boot 本体，全盘没有独立的 ATF/BL31，所以把 boot 分区的原厂
    U-Boot 换掉后不能再指望有 monitor；`ARMV8_PSCI` 要等 CPU1 释放寄存器取证
    完成后才启用。RAM 链式路径（我们由原厂 `bootm` 跳到 EL1）上这一项已经不再是
    前置——双核由原厂 monitor 提供，实测可用。
  - 板级每次启动打印一行 `ZX279133: started at EL…`：EL3 表示下面没有 monitor，
    EL<3 则附带 `PSCI_VERSION` 的结果（即是否还有可用处理器）。这行是 PSCI 分支
    的唯一判据。实测值为 `EL1` + `PSCI v1.0 above us`。
  - `ft_board_setup()` 在无可用 monitor 时自动把 Linux DT 降为单核：删 `/psci`、
    删 `/cpus/idle-states`、清每核 `enable-method`、`cpu@1` 置 `disabled`。
  - Linux 的 DT 来自内核槽 FIT 的 `fdt@133`，不是本树的 DTS；本树 DTS 里的
    `psci` 节点已删除，避免以后引入 PSCI 客户端驱动时 bind 到一个空壳节点并在
    probe 阶段发 SMC。

入口遵循 ARM64 Linux 启动约定：DDR、UART 已工作，计数器频率有效，MMU 关闭，
数据缓存已按交接协议清理，进入非安全 EL1/EL2（实测原厂链式路径下是 **EL1**）。不编造 CNTFRQ。LMB 分配限制在
低 128 MiB，避免通用 FIT 解压在未映射的高地址写入。
Linux 的 512 MiB memory node 和 reserved-memory 由 Linux FIT 自身提供；
本阶段向通用 FDT fixup 报告实际 512 MiB DDR。

ZWRT 的固定 IPsec/SE-DDR 区域分别位于 `0x8f800000` 和 `0x91000000`，
后者与原厂 LMB 保留区重合，可作为该 32 MiB 保留区用途的一条线索，但尚未证实。
原厂 Linux 的 `/proc/iomem` 也只报 `91000000-92ffffff : reserved`（无驱动名），
说明两端都不用这块内存，用途仍是推测。
Linux 的动态 BMU/SE hash/IDM carveout 由内核分配。本阶段 U-Boot 驱动自己初始化 NPPT 的 BMU 与 SE hash：在 vendor RAM 中划出两个 16 MiB 窗口（BMU `0x88000000`、SE hash `0x89000000`，合计 32 MiB）。它们位于 `ram_top` 之上，已由 `CONFIG_LMB_LIMIT_DMA_BELOW_RAM_TOP` 以 `LMB_NOOVERWRITE` 预留（DTS `reserved-memory` 同步声明），驱动首次 start 时先逐页确认 LMB 预留，再按 Linux `zx279133_bmu_prepare()` / `zx279133_se_hash_prepare()` 的布局写入；IDM 仍由驱动自己初始化。

## 首次 RAM 启动

第 1 步（取证）已完成，结果见 [`docs/SK-D840N/sk-d840n-p0a-capture.md`](docs/SK-D840N/sk-d840n-p0a-capture.md)。
完整操作步骤、观察点和记录模板见
[P0-C 上板运行手册](docs/SK-D840N/sk-d840n-p0c-bringup.md)；首测用
`configs/zx279133_sk-d840n_debug_defconfig`（只比默认配置多禁自动启动与抬
`LOGLEVEL` 两项，见手册第 2 节）。
原厂 `help` 已确认提供 `bootm`、`loady`、`loadx`、`loadb`、`loads`、`tftpboot`、
`bootp`、`ping`、`nand`、`mtd`、`md`/`mw`、`memtester`、`fdt`、`saveenv`，
**没有** `booti`、`go`、`fatload`/`ext4load`、`mmc`、`usb`、`dhcp`。
`memtester` 可直接用于 RAM 稳定性预检，不需要额外下载工具。

实测结果见
[`docs/SK-D840N/sk-d840n-p2a-p0d-results.md`](docs/SK-D840N/sk-d840n-p2a-p0d-results.md)：

1. `tftpboot 0x84000000` 传 debug RAM FIT（`595200` 字节，crc32 `c4ad29f3`），
   `crc32 0x84000000 0x91500` 核对后 `bootm 0x84000000#conf@133` 已实测成功；
   `#conf@133` 这种配置名可正常找到，不需要退回无 unit address 写法。
2. 进入二级 U-Boot 后串口正常、`bdinfo` 与 `mtd list` 正常；`mtd list` 列出 15 个分区
   （`spi-nand0` 256 MiB）。
3. `zxboot` 从 `kernel1` 读出 ZTE 头 + 纯 FIT，跳过坏块、校验 SHA-1/CRC 后启动原厂
   Linux 4.19.136+（`CPU1: Jump to linux kernel entry`、PSCI v1.0）。P0-D 当时机上 `kernel1`
   仍是原厂镜像，该轮验证的是读取/校验路径；随后 P2-B 已将 ZWRT 正式系统写入
   `kernel1` + 共享 UBI 并验证自动启动，见 [P2-B 结果](docs/SK-D840N/sk-d840n-p2b-results.md)。
4. RAM-only 救援通道已实测：`httpd` 上传官方 15.5 MB initramfs FIT（15,552,288 B）启动
   Linux 7.3.8，双核 PSCI v1.0，`/proc/cpuinfo` 两条 `processor`；`zxrescue` 负向样例
   `-8`/`-22`/`-74` 正常返回，YMODEM 传官方 15.5 MB FIT 成功
   （`Recovery FIT validated; starting Linux from RAM...`）。
5. P0-D 该轮全部只读 NAND / RAM-only，未写 flash、未 `saveenv`；P2-B 已完成持久写入
   （见 [P2-B 结果](docs/SK-D840N/sk-d840n-p2b-results.md)）。

注意：`reset` 走 WDT0 超时（约 1 s 后掉电重启），已在 P2-B 恢复验证中实测通过
（`reset route 0x0:0x10, 1 s` → `reset through WDT0 (wdt)`，随后原厂 U-Boot
冷启动并回到 ZWRT；见 [P2-B 结果](docs/SK-D840N/sk-d840n-p2b-results.md)）；
十轮冷启动循环 10/10 通过，见 [C-6 结果](docs/SK-D840N/sk-d840n-p0c-c6-results.md)。若后续换板出现 `reset` 无反应，串口会打印
`watchdog never became ready` 或 `did not reset the SoC`，说明 WDT0 的时钟 gate
或复位路由与假设不符。原厂 `saveenv` 可用，但会改写 NAND 环境区，**不要使用**。

标准 `go` 的 cache/MMU 交接语义与 Linux 启动接口不同，原厂也没有该命令，
不作为本移植验证入口。RAM-only 入口已在单台机器上验证；完整替换首级引导
（P3）已有离线骨架（`p3spl/`，未上板/未刷写），DDR/EL3/安全启动与 BootROM 附加校验仍需另行评估，尚未承诺。

## flash 布局和启动格式

以下布局已从原厂 `printenv mtdparts` 确认，总容量 256 MiB：

| 分区 | 偏移 | 长度 |
| --- | --- | --- |
| boot | `0x00000000` | `0x00200000` |
| kernel0 | `0x00200000` | `0x02000000` |
| kernel1 | `0x02200000` | `0x02000000` |
| others | `0x04200000` | `0x00600000` |
| parameter tags | `0x04800000` | `0x00400000` |
| usercfg | `0x04c00000` | `0x00800000` |
| middleware | `0x05400000` | `0x00400000` |
| wlan | `0x05800000` | `0x00400000` |
| phoneapp0 | `0x05c00000` | `0x00200000` |
| phoneapp1 | `0x05e00000` | `0x00200000` |
| osgi0 | `0x06000000` | `0x01e00000` |
| osgi1 | `0x07e00000` | `0x01e00000` |
| plugin_data | `0x09c00000` | `0x06000000` |
| awifi | `0x0fc00000` | `0x00400000` |

原厂 `mtdparts` 还有一个覆盖整个芯片的 `whole`（{{SECRET_di4f5q48}}）视图，不属于
独立分区，本树未建模。第二轮 `mtd list` 输出的 14 个分区名称与边界与上表逐项一致。先前版本把 `0x00200000` 标成 `ubiconcat0`、把
`0x05c00000` 起 164 MiB 标成 `ubiconcat1`，那是 AN758x 的 UBI 假设；
实测厂商使用的是上述命名与边界，`kernel0` 是原厂实际引导的槽。
两个槽都按独立槽处理，不是 UBI 容器。槽头布局已在第二轮取证中实测确认
（日志 `../docs/TTL_UBoot_Command2.txt`）：`kernel0` 与 `kernel1` 的第一个
2048 字节页**逐字节相同**（原厂 `crc32 0x8f000000 0x800` = `0xa9c99f6c`），
头部声明的是同一份载荷（`fit_crc = 0x2fec7cea`、`total = 0x0129f050`），
`mtd bad kernel1` 未列出任何坏块。

两槽现存内容都是原厂 2025-04-17 构建的 OSGI 镜像：版本串 `V2.0.0`、产品串
`ZXIC 133 UNI V2.0.0 286632 CM OSGI`、时间戳 `202504171613`，与原厂 U-Boot
构建时间 `20250417161359` 同批，**不是 ZWRT 包**。ZWRT 打包会用 `DEVICE_MODEL`
和自己的版本串覆盖 `0x24` / `0x90` 两个字段。因此 `zxboot` 现在从 `kernel1`
读到的是原厂镜像。

头 CRC 只覆盖声明字段，载荷是否真的相同要等全槽读取后校验 `0x60`；若 `kernel1`
的实际载荷与头部声明不符，`zxboot` 会在 FIT CRC 阶段报错 —— 这本身也是 P0-D 的
有效结论，不是失败。

原厂备份机 NAND 识别结果为 `c8-92-c8`（GigaDevice/ESMT），256 MiB，128 KiB 块，
2048 字节页 + 64 字节 OOB；本树 `drivers/mtd/nand/spi/gigadevice.c` 已包含该
条目（`GD5F2GM7UExxG`, `0x92`, `NAND_MEMORG(1, 2048, 128, 64, 2048, 40, 1, 1, 1)`），
无需新增厂商表项。后续 P2-A/P0-D 实测机为 Winbond `ef-aa-22`（同容量与页/块规格），
GigaDevice 颗粒残留回归按用户决定不做。

原厂环境变量存在 NAND 中（`Loading Environment from NAND... OK`，131068 字节
扇区）。其具体扇区位置未查明，因此本树用 `CONFIG_ENV_IS_NOWHERE`，不写环境。
潜在安装路径必须先找到该扇区，否则可能覆盖厂商配置数据。
DT 的分区只读标记防止通过这些分区误写；它不等于硬件写保护，
也不限制手工修改设备树、操作整个 MTD master 或直接寄存器写入。

ZWRT kernel1 内容是 `0x1e0` 字节 ZTE 头 + FIT + 16 字节对齐填充。
包最大 `0x01f80000`，32 MiB 槽预留四个 128 KiB 坏块。

第二轮取证已用实测值逐项核对 `zxboot.c` 的头校验，全部成立：

| 字段 | `kernel1` 实测值 |
| --- | --- |
| `0x00` magic | 16 字节 outer magic（`zx_magic[]`），逐字节一致 |
| `0x50` flag / `0x5c` 头大小 | `1` / `0x1e0` |
| `0x54` total / `0x68` image total | 均为 `0x0129f050`（18.62 MiB，槽内余量 `0xd60fb0`） |
| `0x58` fit_size | `0x0129ee63`，`total == 0x1e0 + ALIGN(fit_size,16)` 成立 |
| `0x60` 载荷 CRC32 | `0x2fec7cea`，需全槽读取后才能验证 |
| `0x64` rootfs 偏移 / `0x6c` rootfs 大小 | 均为 `0`，确认为纯 FIT 槽 |
| `0x110` 头 CRC32 | `0x852fe247`，与 `crc32(header+0x14, 0xfc)` 计算结果一致 |
| `0x104` / `0x108` | 原厂写 `0x01000000` / `0`，本树 `mkfw` 留 0；含义未知，`zxboot` 不校验 |

`0x70` 的 32 字节槽位表与 `ZWRT/target/linux/zte/mkfw/zte-onu-mkfw.py` 的
`SLOT_PART_BOUNDS` 逐字节一致，说明该打包脚本的头部描述是准确的。

交叉核对用的黄金值：原厂 `crc32 0x8f000000 0x800` = **`0xa9c99f6c`**（两槽相同）。
本阶段 `mtd read kernel1` 后对同一 2048 字节取 CRC 必须得到相同值；不同即说明
ECC、OOB 或坏块跳读语义与原厂不一致，应先解释差异再谈启动。

`boot` 分区首 0x20 字节为 `00 02 00 14`、12 个零字节、`"133s"`（0x10）、`00 a0 00 00`，
即 §5.14 的 `0x800` 首级头：`0x00` 入口偏移 `0x800`、`0x10` 魔数 `133s`、`0x14` 长度上限 `0xa000`、`0xb0` 载荷长度、`0x2d4` 载荷 SHA-256（小端 u32）；`p3spl/build.py` 按同一布局打包，BootROM 附加校验规则仍未解。
本阶段重读完整槽时从逻辑偏移零重新遍历坏块，保持与 `nandwrite -p` 相同的
跳坏块数据顺序；不可纠正 ECC 失败立即返回控制台。
头/载荷 CRC 用于检错，FIT 哈希按标准 `bootm` 验证，不提供数字签名认证。
为保证所有载荷都位于已读取并校验的缓冲区，`zxboot` 拒绝带 `data-offset` 或
`data-position` 的外部载荷 FIT；ZWRT 当前的内嵌 FIT 打包方式不受影响。

SPI-NAND 型号、page/OOB 和 ECC 交给 NAND core 识别，不把某批次 geometry 写死
到控制器。已确认本机为 GigaDevice `GD5F2GM7UExxG`（README 上一节），
但不同生产批次仍须实测 READID、ECC 状态及跨坏块读取。

继承自上游 NAND core 的坏块标记缺陷已在本树修复：标记读取失败时不再被当成
坏块，也不会写进内存 BBT，而是作为负错误码向上传递（`nanddev_isbad_checked`）。
遇到 SFC 超时仍应记录串口输出并重新启动后排查，不要靠重复执行 `zxboot`
判断 NAND 坏块情况。

### 在原厂 U-Boot 下刷入 ZWRT

原厂 `zxboot` 里刷 ZWRT 的完整流程见
[`docs/SK-D840N/sk-d840n-zwrt-flash.md`](docs/SK-D840N/sk-d840n-zwrt-flash.md)：`tftpboot` 把
`initramfs.itb` 引到 `0x88000000`，再在内存版里 `sysupgrade -n` 写 `kernel1` +
196 MiB 拼接 UBI。该流程不改原厂 env、不写 `boot` 分区；原厂 U-Boot 在
`kernel0` 区间变成 UBI（`UBI#`）后自动跳过并启动 `kernel1`。本树自研 U-Boot
不参与此流程。

## 依据与验证边界

寄存器和板级布局来自相邻 `ZWRT/`：

- `target/linux/zte/files/arch/arm64/boot/dts/zte/zx279133-skyworth-sk-d840n.dts`
- `zx279133.dtsi`、`zx279133-xgpon-onu.dtsi`
- `target/linux/zte/patches-7.3/` 下的 100 clock、120 GPIO、140 watchdog、
  180 SFC、190 SPI-NAND 和 220 UART 补丁；UART 精确偏移参考 Linux 的
  `pl011_zte_offsets` / `vendor_zte`。
- `target/linux/zte/mkfw/zte-onu-mkfw.py` 及 SK-D840N image profile。

静态检查不能证明编译成功、厂商交接 ABI、原厂地址空闲、SFC FIFO 时序或网络恢复。
应先验证 RAM 入口与现有 ZWRT 的只读启动，再开展网口和持久启动布局移植。

刷写侧的落地记录见 [`docs/SK-D840N/sk-d840n-zwrt-flash.md`](docs/SK-D840N/sk-d840n-zwrt-flash.md)。
