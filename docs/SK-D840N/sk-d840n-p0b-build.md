# SK-D840N P0-B 构建与镜像结构记录

**状态：静态部分已核对（commit `95a3e70c`，CI run `47105239609`）。**
本文件只记录可复核的产物事实。运行期占用（重定位地址、malloc、栈顶）必须上板读取，
属于 P0-C，不在本项范围内。

## 环境与入口

| 项 | 值 |
| --- | --- |
| 源码快照 | `95a3e70c`（`main`），`git status` 干净 |
| 构建 | GitHub Actions `Build ZX279133 U-Boot`，run `47105239609`，job `144249196130` |
| 运行环境 | `ubuntu-latest`，`gcc-aarch64-linux-gnu`（发行版包），`device-tree-compiler`，`python3-pyelftools` |
| 命令 | `bash ./build-zx279133.sh`，`CROSS_COMPILE=aarch64-linux-gnu-`、`JOBS=4`（等价 `make O=out/sk-d840n zx279133_sk-d840n_defconfig` + `make -j4 all`） |
| 产物 | artifact `zx279133-sk-d840n`，zip 1,758,432 B |

## 尺寸与哈希

| 文件 | 字节 | 大小 | SHA256 |
| --- | --- | --- | --- |
| `u-boot`（ELF，含调试节） | 4,076,144 | 3.89 MiB | — |
| `u-boot.bin` | 435,240 | 425.0 KiB | `85da13e63ae71f523bb9c8d0b0a82cf5b039f6f134ccf512347c91c287bee542` |
| `u-boot.dtb` | 7,512 | 7.34 KiB | `b4d57863e9ed2fdf1184e61d532263147fbecd99acaf73c47b9f21cd481a8c3a` |
| `u-boot-sk-d840n-ram.itb` | 443,792 | 433.4 KiB | `5130370d7e483ff618190faa34b521c3a1e282c7041f4077a0bc59e28086c9e6` |
| `u-boot.map` | 723,265 | 706.3 KiB | — |

`u-boot.bin` 结构：偏移 `0` 起 `0x686d0`（427,728 B）是可执行映像（`__image_copy_start`
到 `_end`），其后紧接控制 DTB 7,512 B。附带的 DTB 与 `u-boot.dtb` 逐字节相同
（同一 SHA256），即 `427,728 + 7,512 = 435,240`，中间没有额外对齐填充。

## ELF 与段范围

入口 `0x86000000`，ELF64 / AArch64，等于 `CONFIG_TEXT_BASE` 与 FIT 的 `load`/`entry`。

| 段 | 起始 | 结束 | 大小 |
| --- | --- | --- | --- |
| `.text` | `0x86000000` | `0x860001b0` | 432 B |
| `.text_rest` | `0x86000800` | `0x8603e494` | 247.1 KiB |
| `.rodata` | `0x8603e498` | `0x860528f4` | 81.1 KiB |
| `__u_boot_list` | `0x860528f8` | `0x86054b50` | 8.6 KiB |
| `.data` | `0x86054b50` | `0x86059518` | 18.4 KiB |
| `.got` / `.got.plt` | `0x86059518` | `0x86059538` | 32 B |
| `.rela.dyn` | `0x86059538` | `0x860686d0` | 60.4 KiB |
| `.bss` | `0x86059538` | `0x86060390` | 27.6 KiB |

链接符号：`__image_copy_start` = `0x86000000`、`__text_end` = `0x8603e494`、
`__image_copy_end` = `__bss_start` = `0x86059538`、`__bss_end` = `0x86060390`、
`_end` = `__rel_dyn_end` = `0x860686d0`。
调试节合计 3,468,409 B（3.31 MiB），只存在于 ELF，不进 `u-boot.bin`。

整个可执行映像 `0x86000000`..`0x860686d0` 位于 `0x82b00000` 原厂 FIT 之上、
`0x91000000` 保留区之下，距离 176 MiB，不重叠。

## ARM64 Image 头（`u-boot.bin` 偏移 0）

| 字段 | 偏移 | 值 | 含义 |
| --- | --- | --- | --- |
| `code0` | `0x00` | `0x14000018` | `b` 到 `reset` |
| `code1` | `0x04` | `0` | 保留 |
| `text_offset` | `0x08` | `0x06000000` | `CONFIG_TEXT_BASE − CONFIG_LNX_KRNL_IMG_TEXT_OFFSET_BASE`，即 `0x86000000 − 0x80000000` |
| `image_size` | `0x10` | `0x0d9538`（890,168） | `__MEM_USAGE` |
| `flags` | `0x18` | `0x0a` | bit1 页大小 4 KiB、bit3 允许位于任意 2 MiB 对齐基址 |
| `magic` | `0x38` | `ARM\x64` | 标准 ARM64 Image 头 |

`booti_setup()` 用 `ALIGN(image − text_offset, 2 MiB) + text_offset` 反算落点：
`ALIGN(0x86000000 − 0x06000000, 2 MiB) + 0x06000000 = 0x86000000`，与 FIT 的
`load`/`entry` 一致，`flags` bit3 又允许该基址，因此加载器不会把镜像搬到别处。
这是静态推演，实际仍以原厂 `bootm 0x86000000#conf@133` 的串口输出为准。

`image_size`（890,168）比实际载荷大 454,928 B，按
`arch/arm/cpu/armv8/linux-kernel-image-header-vars.h` 的定义它是
`__bss_start − _start`（`0x59538` = 365,880）+ `CONFIG_SYS_INIT_SP_BSS_OFFSET`
（`0x80000`，初始栈余量），并不是文件长度。`loady` 只传入 443,792 B 的 FIT，
`0x8606a428` 之后到 `0x860d9538` 是 RAM 旧内容。它只影响按该字段计算范围的加载器
（例如把 LMB 预留拉到 `0x860d9538`），不影响入口地址。

## RAM FIT 结构

`tools/mkimage -l` 输出要点：描述 `Skyworth SK-D840N RAM U-Boot second stage`；
默认配置 `conf@133`；`kernel` 镜像类型 `Kernel Image`、AArch64、Linux、未压缩、
load/entry 均为 `0x86000000`、SHA256 `85da13e6…`；`fdt` 镜像 7,512 B、
SHA256 `b4d57863…`。与 [RAM FIT 描述](../board/zte/sk-d840n/ram-boot.its) 一致。

## flat-slot 预算

计划安装器的 flat slot 为 1408 KiB = 1,441,792 B。`u-boot.bin` 435,240 B，占 30.2%，
余量 1,006,552 B（983.0 KiB），CI 未触发超预算告警；原厂 2 MiB boot 分区更宽裕。
RAM 第二阶段本身不受该预算约束，这里只是把数字留档给 P2。

## 板级钩子的 Kconfig 闸门

`board_init()` / `board_late_init()` / `ft_board_setup()` 在 U-Boot 里都是可选项
（`common/board_r.c`、`boot/image-fdt.c` 用 `CONFIG_IS_ENABLED()` 包住调用点）。
未开启时编译链接全过、板子照常启动，PSCI 策略静默失效——P0-C run 3 就是这样白跑了一轮。

三道闸门，任何一道都足以让问题暴露：

1. `configs/zx279133_sk-d840n_defconfig:6-8` 与 `configs/zx279133_sk-d840n_debug_defconfig:16-18`
   显式写 `CONFIG_BOARD_INIT=y`、`CONFIG_BOARD_LATE_INIT=y`、`CONFIG_OF_BOARD_SETUP=y`。
2. `board/zte/sk-d840n/sk-d840n.c:36-44` 用 `#error` 挡住缺项的编译。
3. CI 的 `Check required Kconfig` 步骤逐项 `grep -qx "$sym=y" .config`，缺项报 `::error::`
   并失败；同一份 `.config` 的三行也写进 `build-report.txt` 的 `## Required Kconfig` 段。

上板前的核对方式因此变成：读 `build-report.txt`，`## Required Kconfig` 段必须恰好三行 `=y`。

## 未闭合项

- 运行期占用（重定位地址、malloc 16 MiB、初始栈实际位置）必须上板读取，转 P0-C。
- ~~`.config` 未出现在 artifact 内~~：已加 `include-hidden-files: true`，run `47346007773`
  的 artifact 已含 `.config`。
- 本文的尺寸与哈希取自 `95a3e70c`。`13daa58c`（钩子修复）之后 `u-boot.bin` 与 `.itb`
  必然变化，run 4 的权威值一律读那一轮的 `build-report.txt`，其中新增的
  `## RAM image identity` 段直接给出 `.itb` 的字节数、`hex(len)` 与 CRC32。
- 工具链版本：CI 已新增 “Record toolchain versions” 步骤，并把
  `gcc`/`ld` 的版本行写进 `build-report.txt` 的 `## Inputs` 段（同时记录
  `defconfig` 名）；首次应用后的 run 待回填。
