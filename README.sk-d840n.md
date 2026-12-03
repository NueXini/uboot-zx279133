# Skyworth SK-D840N / ZTE ZX279133

本目录基于 [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x)，新增独立的
ZX279133 SoC 与 SK-D840N 板级目标。基础提交为 `339ff442`。

后续工作、依赖和验收标准见 [ROADMAP.sk-d840n.md](ROADMAP.sk-d840n.md)。

**当前交付是实验性的 RAM 第二阶段移植，已由 GitHub Actions 编译，尚未上板验证。**
继续由原厂 bootloader 完成 DDR 训练、PLL/电源、串口 pinmux 和 EL3 初始化；
本阶段在原厂启动 Linux 的位置接管。已有 ZWRT DTS 和驱动不能确定首级启动头、
DDR 训练、安全启动及 boot 分区内部布局，因此输出文件不能直接替换 flash 中的
boot 分区。

原厂串口取证结论见 [`doc/sk-d840n-p0a-capture.md`](doc/sk-d840n-p0a-capture.md)，
原始日志为上级目录 `docs/TTL_UBoot_Command.txt`。下面标注「已确认」的行来自该日志，
未标注的仍是设计假设。

## 已接入的路径

- ARM64 Linux Image 头与 `conf@133` RAM FIT，便于通过厂商 Linux 启动接口实验。
- ZTE PL011 变体串口，32 位 MMIO，继承 115200 波特率，不改写原厂时钟/分频。
- 16 位 GPIO bank 驱动；reset 按钮和 power LED 节点。不配置 pinmux，也不自动点灯。
- 轮询 SPI-MEM 控制器、SFC 时钟 gate/divider、SPI-NAND/MTD，单线、最高 50 MHz。
- SK-D840N 十四个厂商固定分区，均设为只读；环境变量仅在 RAM 中。
- `zxboot`：跳坏块读取 `kernel1`，使用 NAND core 的 on-die ECC，验证厂商头
  magic、头 CRC32、长度和 FIT CRC32，只接受载荷内嵌的 FIT，再调用
  `bootm ...#conf@133`。
- 补齐 UNIM UM19A1HISW（`b0:24`）和 FMSH FM25S02A（`a1:e5`）识别及 ECC/OOB。
- 串口 `loadb` / `loady`、FIT/Linux 启动命令及 `bootmenu`。

尚未接入以太网、TFTP、HTTP 恢复、PON、USB、持久环境或刷写/升级流程。
AN758x 的 Web 页面依赖其以太网驱动和板级升级逻辑，不能直接用于此 SoC。
网口 PHY 建链之外，还需要移植 NPPT/IDM/BMU、微码和收发队列。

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
| 原厂保留区 | `[0x91000000, 0x93000000)`，32 MiB，用途未查明 | LMB `reserved.reg[0]` |
| 原厂 multi-dtb FIT | `0x82b00000` | `multi_dtb_fit` |
| 原厂栈顶 | `0x9f6efd30` | `sp start` |

由此，`0x86000000` 位于原厂 FIT 区之上、32 MiB 保留区之下，**已确认未被原厂
U-Boot 自身占用**；链接地址沿用不变。原厂保留的 `[0x91000000, 0x93000000)`
已加入本树 `reserved-memory`，在查明用途前不交给 Linux。

### 本阶段布局

| 区域 | 地址 / 范围 |
| --- | --- |
| 本阶段 MMU 普通内存窗口 | `[0x80000000, 0x88000000)`，128 MiB |
| U-Boot 链接/入口 | `0x86000000` |
| 重定位、malloc、栈 | 从 `0x88000000` 向下分配，malloc 配额 16 MiB |
| 初始栈 | 相对 BSS + `0x80000`，由 ARM64 通用启动代码计算 |
| 厂商槽读取缓冲区 | `0x84000000`，最大 `0x01f80000` 字节 |
| Linux FIT 内核 load/entry | ZWRT 使用 `0x80200000` |
| 自动 bootm 分配范围 | `bootm_low=0x80000000`，`bootm_size=0x06000000` |
| 最大内核解压空间 | `0x03e00000`，62 MiB |

原厂 `printenv` 中**没有 `loadaddr`**：向本阶段传镜像时必须显式给出地址。
原厂 `bootdelay=1`，可中断窗口只有 1 秒；需要更长窗口时用 `setenv bootdelay 3`
（只在 RAM 中生效，**不要 `saveenv`**，该命令会写 NAND 环境区）。

### 执行级别

原厂 U-Boot 打印 `el=3`，日志中没有任何 BL31/ATF 输出，`bdinfo` 的 LMB
也没有固件区。因此本 SoC **没有独立的 EL3 安全固件**，原厂 U-Boot 自身就是
EL3 的 PSCI 提供者。

后果：

- `SYSRESET_PSCI` 在当前配置中不可用——从 EL3 发 SMC 会落回我们自己的 EL3
  向量表。已从板级配置中去掉；在实现 ZX279133 复位驱动前，`reset` 命令不可用，
  验证时请断电重启。
- 双 A53 的 SMP 需要 PSCI。原厂 Linux 是否真的使用 PSCI 尚未取证
  （建议下一轮在原厂 Linux 里取 `grep -c processor /proc/cpuinfo` 与
  `dmesg | grep -i psci`）。只有确认为 PSCI 客户端，才在本 U-Boot 中启用
  `ARMV8_PSCI` 并提供 `psci_system_reset()`；否则 Linux 侧不会等待内核级
  CPU_ON，双核无法起来。

入口遵循 ARM64 Linux 启动约定：DDR、UART 已工作，计数器频率有效，MMU 关闭，
数据缓存已按交接协议清理，进入非安全 EL1/EL2。不编造 CNTFRQ。LMB 分配限制在
低 128 MiB，避免通用 FIT 解压在未映射的高地址写入。
Linux 的 512 MiB memory node 和 reserved-memory 由 Linux FIT 自身提供；
本阶段向通用 FDT fixup 报告实际 512 MiB DDR。

ZWRT 的固定 IPsec/SE-DDR 区域分别位于 `0x8f800000` 和 `0x91000000`，
后者与原厂 LMB 保留区重合，可作为该 32 MiB 保留区用途的一条线索，但尚未证实。
Linux 的动态 BMU/SE hash/IDM carveout 由内核分配，本阶段不为它们猜固定地址。

## 首次 RAM 启动

第 1 步（取证）已完成，结果见 [`doc/sk-d840n-p0a-capture.md`](doc/sk-d840n-p0a-capture.md)。
原厂 `help` 已确认提供 `bootm`、`loady`、`loadx`、`loadb`、`loads`、`tftpboot`、
`bootp`、`ping`、`nand`、`mtd`、`md`/`mw`、`memtester`、`fdt`、`saveenv`，
**没有** `booti`、`go`、`fatload`/`ext4load`、`mmc`、`usb`、`dhcp`。
`memtester` 可直接用于 RAM 稳定性预检，不需要额外下载工具。

剩余步骤：

1. 用 `loady 0x86000000`（ymodem，串口）把 RAM FIT 传入已确认空闲的
   `0x86000000`；原厂没有预设 `loadaddr`，地址必须显式给出。
2. 原厂支持标准 FIT 命令，候选形式为 `bootm 0x86000000#conf@133`。
   `#conf@133` 这种带 unit address 的配置名在 FDT 中不常见，仍属待实测项；
   若 `bootm` 报“找不到配置”，改用 `bootm 0x86000000` 或改配置节点名。
3. 出现 `SK-D840N> ` 后先检查串口、计时和 `bdinfo`。默认三秒后执行本阶段
   的 `zxboot`；可中断倒计时进入控制台。
4. 执行 `mtd list` 核对 NAND 型号、容量与分区，再用 `zxboot` 验证读取已有
   ZWRT `kernel1`。该命令只读槽数据，不更新原厂槽选择元数据。
5. 串口临时启动 ZWRT initramfs 可使用 `loady 0x84000000`，接收完成后执行
   `bootm 0x84000000#conf@133`；这需要发送裸 FIT，不能发送 sysupgrade tar。

验证时注意：本阶段没有可用的 `reset`（见「执行级别」），需要重启时断电或
用原厂加载器。原厂 `saveenv` 可用，但会改写 NAND 环境区，**不要使用**。

标准 `go` 的 cache/MMU 交接语义与 Linux 启动接口不同，原厂也没有该命令，
不作为本移植验证入口。RAM 入口仍未验证，因此当前不能承诺替换原厂
U-Boot 后可启动或可救援。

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
独立分区，本树未建模。先前版本把 `0x00200000` 标成 `ubiconcat0`、把
`0x05c00000` 起 164 MiB 标成 `ubiconcat1`，那是 AN758x 的 UBI 假设；
实测厂商使用的是上述命名与边界，`kernel0` 是原厂实际引导的槽。
两个槽都按独立槽处理，不是 UBI 容器；槽内头格式仅在 `kernel1` 上被
ZWRT 打包方式使用过，`kernel0` 内容尚未采样。

原厂 NAND 识别结果为 `c8-92-c8`（GigaDevice/ESMT），256 MiB，128 KiB 块，
2048 字节页 + 64 字节 OOB。本树 `drivers/mtd/nand/spi/gigadevice.c` 已包含该
条目（`GD5F2GM7UExxG`, `0x92`, `NAND_MEMORG(1, 2048, 128, 64, 2048, 40, 1, 1, 1)`），
无需新增厂商表项。

原厂环境变量存在 NAND 中（`Loading Environment from NAND... OK`，131068 字节
扇区）。其具体扇区位置未查明，因此本树用 `CONFIG_ENV_IS_NOWHERE`，不写环境。
潜在安装路径必须先找到该扇区，否则可能覆盖厂商配置数据。
DT 的分区只读标记防止通过这些分区误写；它不等于硬件写保护，
也不限制手工修改设备树、操作整个 MTD master 或直接寄存器写入。

ZWRT kernel1 内容是 `0x1e0` 字节 ZTE 头 + FIT + 16 字节对齐填充。
包最大 `0x01f80000`，32 MiB 槽预留四个 128 KiB 坏块。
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
