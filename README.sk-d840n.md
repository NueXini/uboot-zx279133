# Skyworth SK-D840N / ZTE ZX279133

本目录基于 [pbs05/uboot-an758x](https://github.com/pbs05/uboot-an758x)，新增独立的
ZX279133 SoC 与 SK-D840N 板级目标。基础提交为 `339ff442`。

后续工作、依赖和验收标准见 [ROADMAP.sk-d840n.md](ROADMAP.sk-d840n.md)。

**当前交付是实验性的 RAM 第二阶段移植，尚未编译或上板验证。** 继续由原厂
bootloader 完成 DDR 训练、PLL/电源、串口 pinmux 和 EL3/PSCI 初始化；本阶段在
原厂启动 Linux 的位置接管。已有 ZWRT DTS 和驱动不能确定首级启动头、DDR 训练、
安全启动及 boot 分区内部布局，因此输出文件不能直接替换 flash 中的 boot 分区。

## 已接入的路径

- ARM64 Linux Image 头与 `conf@133` RAM FIT，便于通过厂商 Linux 启动接口实验。
- ZTE PL011 变体串口，32 位 MMIO，继承 115200 波特率，不改写原厂时钟/分频。
- 16 位 GPIO bank 驱动；reset 按钮和 power LED 节点。不配置 pinmux，也不自动点灯。
- 轮询 SPI-MEM 控制器、SFC 时钟 gate/divider、SPI-NAND/MTD，单线、最高 50 MHz。
- SK-D840N 九个固定分区，均设为只读；环境变量仅在 RAM 中。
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

等价板级配置为 `make O=out/sk-d840n zx279133_skyworth_sk-d840n_defconfig`。
脚本构建后调用本树 `tools/mkimage`，生成：

| 文件 | 用途 |
| --- | --- |
| `out/sk-d840n/u-boot.bin` | 带 ARM64 Image 头和附加控制 DTB 的 RAM 第二阶段 |
| `out/sk-d840n/u-boot-sk-d840n-ram.itb` | Linux 类型、未压缩、含 SHA256 的 `conf@133` FIT |

RAM FIT 不带 ZTE flash 槽头，不是 ZWRT sysupgrade 包，也不生成原厂 boot 区刷写镜像。
`build-an758x.sh` 及 `tf-a/` 是 fork 保留的 AN758x 上游实现，此目标不调用它们。

## RAM 与入口约定

| 区域 | 地址 / 范围 |
| --- | --- |
| 实际 DDR | `[0x80000000, 0xa0000000)`，512 MiB |
| EL3 安全监控保留 | `[0x9ff70000, 0xa0000000)`，576 KiB，保持原状 |
| 本阶段 MMU 普通内存窗口 | `[0x80000000, 0x88000000)`，128 MiB |
| U-Boot 链接/入口 | `0x86000000` |
| 重定位、malloc、栈 | 从 `0x88000000` 向下分配，malloc 配额 16 MiB |
| 初始栈 | 相对 BSS + `0x80000`，由 ARM64 通用启动代码计算 |
| 厂商槽读取缓冲区 | `0x84000000`，最大 `0x01f80000` 字节 |
| Linux FIT 内核 load/entry | ZWRT 使用 `0x80200000` |
| 自动 bootm 分配范围 | `bootm_low=0x80000000`，`bootm_size=0x06000000` |
| 最大内核解压空间 | `0x03e00000`，62 MiB |

上表中的 U-Boot 链接/缓冲/重定位地址是本移植的**待验证设计**，不是已从原厂日志确认
的可用空闲区。首测须用原厂 `bdinfo`、`printenv` 与启动日志确认旧 U-Boot、
临时 FIT、FDT、栈及新阶段占用互不覆盖。不要仅因地址位于 DDR 就认定可以下载。

入口遵循 ARM64 Linux 启动约定：DDR、UART 已工作，计数器频率有效，MMU 关闭，
数据缓存已按交接协议清理，进入非安全 EL1/EL2。沿用厂商计数器频率与 PSCI，
不编造 CNTFRQ 或替换 EL3。LMB 分配也限制在低 128 MiB，避免通用 FIT 解压
在未映射的高地址写入。复位通过既有 PSCI 的 SYSRESET 驱动完成。
Linux 的 512 MiB memory node 和 reserved-memory 由 Linux FIT 自身提供；
本阶段向通用 FDT fixup 报告实际 512 MiB DDR。

ZWRT 的固定 IPsec/SE-DDR 区域分别位于 `0x8f800000` 和 `0x91000000`，
均在本阶段 128 MiB 工作窗口之外。Linux 的动态 BMU/SE hash/IDM carveout
由内核分配，本阶段不为它们猜固定地址。

## 首次 RAM 启动

1. 中断原厂启动，保存 `help`、`printenv`、`bdinfo` 和完整启动日志。
   先确认是否有 `bootm` 或 `booti`、可用的 RAM 下载方式及启动认证要求。
2. 用原厂已支持的下载方式把 RAM FIT 放到确认空闲的地址。目标镜像将加载到
   `0x86000000`；源 FIT、厂商重定位区、FDT 和栈不能与目标重叠。
3. 若原厂支持标准 FIT 命令，候选形式为 `bootm <RAM-FIT地址>#conf@133`。
   这是待实机确认的调用形式；本仓库没有证明厂商 CLI 一定提供它。
   若只有原厂私有 `zxboot`，不能据此推定它接受 RAM 地址参数。
4. 出现 `SK-D840N>` 后先检查串口、计时和 `bdinfo`。默认三秒后执行本阶段
   的 `zxboot`；可中断倒计时进入控制台。
5. 执行 `mtd list` 核对 NAND 型号、容量与分区，再用 `zxboot` 验证读取已有
   ZWRT `kernel1`。该命令只读槽数据，不更新原厂槽选择元数据。
6. 串口临时启动 ZWRT initramfs 可使用 `loady 0x84000000`，接收完成后执行
   `bootm 0x84000000#conf@133`；这需要发送裸 FIT，不能发送 sysupgrade tar。

标准 `go` 的 cache/MMU 交接语义与 Linux 启动接口不同，不作为本移植验证入口。
RAM 入口仍未验证，因此当前不能承诺替换原厂 U-Boot 后可启动或可救援。

## flash 布局和启动格式

全部范围与 ZWRT SK-D840N DTS 一致，总容量 256 MiB：

| 分区 | 偏移 | 长度 |
| --- | --- | --- |
| boot | `0x00000000` | `0x00200000` |
| ubiconcat0 | `0x00200000` | `0x02000000` |
| kernel1 | `0x02200000` | `0x02000000` |
| others | `0x04200000` | `0x00600000` |
| parameter tags | `0x04800000` | `0x00400000` |
| usercfg | `0x04c00000` | `0x00800000` |
| middleware | `0x05400000` | `0x00400000` |
| wlan | `0x05800000` | `0x00400000` |
| ubiconcat1 | `0x05c00000` | `0x0a400000` |

Linux 将两个 ubiconcat 区拼成 196 MiB UBI；本阶段只需读取独立的 kernel1，
不实现拼接或修改 UBI。DT 的分区只读标记防止通过这些分区误写；它不等于硬件写保护，
也不限制手工修改设备树、操作整个 MTD master 或直接寄存器写入。

ZWRT kernel1 内容是 `0x1e0` 字节 ZTE 头 + FIT + 16 字节对齐填充。
包最大 `0x01f80000`，32 MiB 槽预留四个 128 KiB 坏块。
本阶段重读完整槽时从逻辑偏移零重新遍历坏块，保持与 `nandwrite -p` 相同的
跳坏块数据顺序；不可纠正 ECC 失败立即返回控制台。
头/载荷 CRC 用于检错，FIT 哈希按标准 `bootm` 验证，不提供数字签名认证。
为保证所有载荷都位于已读取并校验的缓冲区，`zxboot` 拒绝带 `data-offset` 或
`data-position` 的外部载荷 FIT；ZWRT 当前的内嵌 FIT 打包方式不受影响。

SPI-NAND 型号、page/OOB 和 ECC 交给 NAND core 识别，不把某批次 geometry 写死
到控制器。不同生产批次仍须实测 READID、ECC 状态及跨坏块读取。
还需注意继承的 NAND core 限制：坏块标记读取失败可能被缓存为坏块，改变当次
会话的跳坏块映射。遇到 SFC 超时或错误应记录串口输出并重新启动后排查，
不要靠重复执行 `zxboot` 判断 NAND 坏块情况。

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
