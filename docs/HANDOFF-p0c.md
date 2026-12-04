# 交接：SK-D840N / ZX279133 第二阶段 U-Boot（P0-C 进行中）

> ⚠️ **已被 [`docs/HANDOFF-p0c-run4.md`](HANDOFF-p0c-run4.md) 取代**（2026-12-04，run 3 之后）。
> 本文件的硬事实（环境、内存布局、分区表、问题 1/3/5）仍然有效，但 §4–§5 的
> 取证步骤已作废：`md.w` / `mw.w` 是 16 位，写 `0x14F00034` 会失去控制台，
> 而且 `board_init()` / `board_late_init()` / `ft_board_setup()` 当时因为缺
> `CONFIG_BOARD_INIT` / `CONFIG_BOARD_LATE_INIT` / `CONFIG_OF_BOARD_SETUP` 而从未执行。
> 接手请直接读 run4 那份。

写给下一个接手的 agent。读完这一份就够接活，不需要重读历史会话。
最后更新：P0-C Step 1–6 已过、`.env` 已修并推送、**卡在「NAND 访问后 `reset` 挂死」**。

---

## 1. 一句话状态

RAM 第二阶段能从 `0x84000000` 启动并给出 `SK-D840N>` 控制台，`?` / `dm tree` / `bdinfo`
/ `sleep` / `mtd list` 全正常；**但 `mtd`（NAND 访问）之后再 `reset`，原厂引导会以
`pll init, cpu freq=880 MHz` 起来并卡死在 DDR 初始化**（2/2 复现，只能拔电）。
P0-C 的验收项「可重复进入控制台」因此还没闭合。

---

## 2. 环境与硬事实

| 项 | 值 |
| --- | --- |
| 仓库 | `E:/Project/OpenWrt/uboot-zx279133`（`uboot-an758x` 的 fork） |
| 板卡 | 光猫 SK-D840N，SoC ZX279133，DDR3 512 MiB，SPI NAND 256 MiB |
| 分支 / HEAD | `main`，`ce445911`（另有本地未推的文档改动） |
| 编译 | **一律 GitHub Actions**，不在本地编译。`.github/workflows/build.yml` |
| 串口 | 115200 8N1，YMODEM 1K 传 448 KB 约 40–60 s |

### 构建产物

```
bash ./build-zx279133.sh out/<dir> <defconfig>
```

| defconfig | artifact | 用途 |
| --- | --- | --- |
| `zx279133_sk-d840n_debug_defconfig` | `zx279133-sk-d840n-debug` | **首测用**：`LOGLEVEL=6`、`bootdelay=-1` 停控制台、bootcmd 只 echo `P0-C debug build: …` 不跑 `zxboot` |
| `zx279133_sk-d840n_defconfig` | `zx279133-sk-d840n` | 默认版：3 秒后自动跑 `zxboot` 读 NAND |

产物 `out/<dir>/u-boot.bin` 与 `out/<dir>/u-boot-sk-d840n-ram.itb`（`build-zx279133.sh:31-36`
用 `board/zte/sk-d840n/ram-boot.its` + `tools/mkimage` 生成）。
**两个 artifact 内层文件名完全相同**，只能靠 artifact 名区分，发错不报错但行为不同。

### 当前在测镜像（debug）

| 项 | 值 |
| --- | --- |
| itb 字节数 | 447,376 = `0x6D390` |
| itb CRC32 | `0x751793ed` |
| kernel 子镜像 | `438,400` B（= `u-boot.bin`），Data Start `0x840000f0` |
| ITS | kernel `load`/`entry` = `0x86000000`；fdt 无 `load`，由 `bootm` 自选 |
| 自查 | 二进制里含 `P0-C debug build` ×1，无残留 `# SPDX-License-Identifier` |

旧镜像 `447,488` B = `0x6D400`，CRC32 `0x44d32f9f`，**带 `.env` bug，作废**。

### 启动流程（自己手打，每次上电都要）

原厂 `=>`（要有 5 秒窗口，见下）：

```
setenv bootdelay 5
saveenv
loady 0x84000000
crc32 0x84000000 0x6D390        → 期望 751793ed
bootm 0x84000000#conf@133
```

厂商 `bootm` 把 kernel 搬到 `0x86000000`、fdt 搬到约 `0x9f6e9000`，`Starting kernel` 之后
是我们自己的 `SK-D840N>`。原厂 NAND env 里 `bootdelay=1`，`Hit any key to stop autoboot: 0`
一闪就过，所以建议 `setenv bootdelay 5; saveenv` 一次（原厂自己每次启动都在写这块 NAND env）。

### 运行期内存布局

| 项 | 值 |
| --- | --- |
| `relocaddr` | `0x87f8f000` |
| `sp start` / lmb 边界 | `0x85F6DF20` |
| 可用窗口 | `[0x80000000, 0x85F6DF20)` ≈ 95.43 MiB |
| lmb `reserved[0]` | `[0x85F6DF20, 0x9fffffff]` = `0x1A0920E0`，`no-overwrite` |
| MMU 映射上限 | `0x88000000`（`arch/arm/mach-zx279133/init.c:14` `ZX279133_UBOOT_RAM_SIZE = SZ_128M`，`:48-51` `board_get_usable_ram_top()`） |

`reserved[0]` = U-Boot 自身 `[sp-0x1000000, ram_top)`（`lib/lmb.c:542`，16 MiB 是
`CONFIG_STACK_SIZE` 默认值）+ `LMB_LIMIT_DMA_BELOW_RAM_TOP` 保留的 `[0x88000000,0xA0000000)`
（`lib/lmb.c:645`）。**是设计如此，不是 bug**，见问题 5。

### NAND 分区表（`mtd list` 实测，我们阶段就能拿到）

几何：block `0x20000`、min I/O `0x800`、OOB 128、OOB avail 63、ECC 8bit/512B step、
bitflip threshold 6，总容量 `0x10000000`（256 MiB）。

| 分区 | 偏移范围 | 大小 |
| --- | --- | --- |
| `boot` | `0x0000000`–`0x0200000` | 2 MiB |
| `kernel0` | `0x0200000`–`0x2200000` | 32 MiB |
| `kernel1` | `0x2200000`–`0x4200000` | 32 MiB |
| `others` | `0x4200000`–`0x4800000` | 6 MiB |
| `parameter tags` | `0x4800000`–`0x4c00000` | 4 MiB |
| `usercfg` | `0x4c00000`–`0x5400000` | 8 MiB |
| `middleware` | `0x5400000`–`0x5800000` | 4 MiB |
| `wlan` | `0x5800000`–`0x5c00000` | 4 MiB |
| `phoneapp0` | `0x5c00000`–`0x5e00000` | 2 MiB |
| `phoneapp1` | `0x5e00000`–`0x6000000` | 2 MiB |
| `osgi0` | `0x6000000`–`0x7e00000` | 30 MiB |
| `osgi1` | `0x7e00000`–`0x9c00000` | 30 MiB |
| `plugin_data` | `0x9c00000`–`0xfc00000` | 96 MiB |
| `awifi` | `0xfc00000`–`0x10000000` | 4 MiB |

---

## 3. 已定案的问题（不要重新调查）

### 问题 1 —— 默认环境导入失败（已修，commit `f8af33df`）

`board/zte/sk-d840n/sk-d840n.env` 前两行用 `#` 写注释。`.env` 先过
`cpp -x assembler-with-cpp`，`#` 既不是合法指令也不被剥掉；`scripts/env2string.awk`
把「没有 `=` 的行」当作上一个变量的续行，而那时 `var` 为空 → 生成**空变量名条目**，
还排在第一位。于是 `CONFIG_EXTRA_ENV_TEXT` 变成 `"=# SPDX…\0bootm_low=…"`，
`himport_r()` 在 `lib/hashtable.c:945-950` 命中空名 → `-EINVAL`、`errno=22`，
日志打 `## Error: Environment import failed: errno = 22`。

后果比报错严重：边解析边插入，失败点就在第一条，**`.env` 里 9 个变量全部丢失**
（`kernel_addr_r`/`fdt_addr_r`/`bootm_low`/`bootm_size`/`bootm_mapsize`/`verify`/
`bootmenu_0`/`bootmenu_1`/重复的 `loadaddr`），只剩 `include/env_default.h` 4 个静态变量，
`Environment size: 113/126972`。修复 = 改成 C 注释 `/* */`。

验收证据：新 itb 比旧的小 **112 B**（正好是那条空名条目），启动日志里
`## Error: Environment import failed` 消失。
**仍未验收**：在我们自己阶段跑 `printenv`，应看到 **12 个变量 / `Environment size` ≈ 310 B**。

### 问题 3 —— `fdt_blob` 报 `/soc/bdinfo` 写失败

厂商 `ft_board_setup` 打 `Unable to update property /soc/bdinfo:vid_list, err=FDT_ERR_NOTFOUND`。
我们的 DT 没这个节点。信息级，不影响启动，P0 阶段不修。

### 问题 5 —— 约 400 MiB DRAM 被 lmb 标 `no-overwrite`（不是 bug）

见上面内存布局。对 P0-D 的实际影响：

- `booti 0x80080000` 没问题（`arch/arm/lib/image.c:69-74` 两条分支都算出 `0x80080000`，
  `CONFIG_SYS_BOOTM_LEN` 62 MiB 也在窗口内）。
- `mtd read` **不查 LMB**，不会报错；但 **MMU 只映射到 `0x88000000`**，读到以上会
  translation fault **直接挂死**（不是报错）。
- 本 defconfig **没有 `CONFIG_CMD_NAND`**（`nand` 命令不存在），只有 `CONFIG_CMD_MTD=y`。
- 同一上电周期内第二次 `booti`/`bootm` 到同一地址会失败（lmb used 表不回收）。
- 想多拿 384 MiB 必须同时抬 `ZX279133_UBOOT_RAM_SIZE`、改 `init.c:24-27` 的 MMU 窗口、
  避开 DTS 两个 `reserved-memory`，**不要单删 `LMB_LIMIT_DMA_BELOW_RAM_TOP`**。

### 已验证的正面结论

- `reset` 之后整链回升（`resetting ...` → `SPI NAND` → 原厂 `U-Boot 2021.01-svn308776`
  → `Linux 4.19.136+`，`SMP: Total of 2 processors activated`）——**但只在没碰 NAND 时**。
- 原厂 PSCI 已在 EL3 工作，CPU1 已由其拉起（`SLAVECPU: Cpu = 00000001 online successfully
  in psci!`）。提供者就是原厂 U-Boot 本体，所以“复用”只在本条 RAM 链式路径上
  成立（`bootm` 将我们降到 EL2，`VBAR_EL3` 仍指向原厂代码）；判据与分支见
  [PSCI 策略](../doc/sk-d840n-psci-strategy.md)。注意：日志里的 `el=3` 是原厂横幅
  自报的它自己，**我们的 EL 尚未测过**，run 3 的 `ZX279133: started at EL…` 是
  第一次测量。
- 我们阶段能读 NAND：`mtd list` 完整列出 15 个分区 —— P0-D 的第一道门已过。

---

## 4. 未定案（这就是下一步）

### 问题 6 —— NAND 访问后 `reset` 挂死（**阻塞 P0-C**）

现象：`mtd list` 之后 `reset` → `pll init, cpu freq=880 MHz`（冷启动是 `1000 MHz`）
→ `crpm init ok` → **再无输出**（`DDR3 8bit 1600 Mbps` 从未打印），只能拔电。

| 轮次 | 日志 | 复位前做过 | 结果 |
| --- | --- | --- | --- |
| run 1 | `TTL_UBOOT_SK-D840N.txt` | `?`/`dm tree`/`bdinfo`/`sleep 10` | 正常，1000 MHz，原厂 Linux 起 |
| run 2 | `TTL_UBOOT_SK-D840N_2.txt` | 同上 + **`mtd list`** | 880 MHz，卡死 |
| run 3 | `TTL_UBOOT_SK-D840N_3.txt` | 同上 + **`mtd list`** | 880 MHz，卡死 |

带 `mtd` 2/2 卡，不带 1/1 正常。冷启动永远正常。
已排除：TTL 接触（日志停在换行边界、无乱码，且 run 1 用同一根线跑完 543 行）、镜像
（新镜像行为一致）、YMODEM。

嫌疑寄存器（`mtd list` 期间被我们写过，地址来自
`arch/arm/dts/zx279133-skyworth-sk-d840n.dts`）：

| 地址 | 含义 | 写它的人 |
| --- | --- | --- |
| `0x10D0002C` | LSP0 syscon + 0x2c = `SFC_CTRL`：分频 `GENMASK(11,6)`、门控 bit0/1、reset bit4（低有效）、CS bit29 | `drivers/clk/clk_zx279133.c:39-52`、`:60-73` |
| `0x10E10038` | **TOPCRM** + 0x38，bit16（wclk 门控） | 同上 `zx_clk_enable()`；TOPCRM 就是 PLL/时钟管理器，880 vs 1000 最可疑在此 |
| `0x10E10208` | WDT0 复位路由，mask `0x10` | `drivers/sysreset/sysreset_ZX279133.c` `zx_wdt_probe()` |
| `0x14F00034` | LSP1 时钟门控 bit0/1（`ZX_WDT_CLK_CTRL 0x34`） | 同上 |

WDT0 本体在 `0x14F09000`。假设：WDT0 复位**不复位 CRPM/LSP 块**，我们写进去的值被原厂
引导继承，它按残留分频算出 880 MHz，据此配 DDR 时序 → 挂死。**未证实**。

### 问题 4 —— `reset` 走的哪条路没有日志证据

`CONFIG_SYSRESET_PSCI is not set`，`CONFIG_SYSRESET=y` 时 `reset_cpu()` 由
`drivers/sysreset/sysreset-uclass.c:115` 提供（`sysreset_walk_halt(SYSRESET_WARM)`），
uclass 里唯一驱动就是我们自己的 `zx279133_sysreset`（DT
`compatible = "zte,zx279133-watchdog"`）。但 `zx_wdt_probe()` 结尾的
`dev_info("route %#x:%#x, %d s")`（`sysreset_ZX279133.c:233`）从未打印，`dm tree` 里
该设备也没 probe，同时没有任何 `dev_err`。**复位确实发生，但无代码点证据。**
定案办法：`setenv log_level 7` 之后 `reset`（以前 `log_level` 因问题 1 读不到，现在能生效）。

---

## 5. 下一步该做什么（按顺序）

### 实验 D —— 寄存器证据（一次上电，不会卡）

进 `SK-D840N>` 后按顺序（**先读、后 mtd、再读**）：

```
printenv
md.w 0x10D0002C 1
md.w 0x10E10038 1
md.w 0x10E10208 1
md.w 0x14F00034 1
mtd list
md.w 0x10D0002C 1
md.w 0x10E10038 1
md.w 0x10E10208 1
md.w 0x14F00034 1
mw.w 0x10D0002C 0x<第一组值>
mw.w 0x10E10038 0x<第一组值>
mw.w 0x10E10208 0x<第一组值>
mw.w 0x14F00034 0x<第一组值>
reset
```

- `printenv` 必须是 **12 个变量 / ≈310 B**（问题 1 的最终验收）。
- 对比前后两组，找出哪一位被改。若 `0x10E10038` 的 bit16 由 0→1，基本就是元凶。
- 写回原值后 `reset`：**正常启动（1000 MHz）** → 机制定案，办法是「`reset` 前恢复这些
  寄存器」（在 `zx_wdt_request()` 里、arm WDT 之前恢复；或在 probe 时保存原值）。
- 若仍 880 MHz → 追加 `md.w 0x10E10000 0x20`（TOPCRM 前 0x80 字节）前后对比，
  说明脏的不止这四个寄存器。

### 实验 A / C —— 把触发条件钉死

- **A**：冷启动 → `loady`/`crc32`/`bootm` → 只 `bdinfo` → `reset`。期望正常（run 1 已成功一次，
  但用的是旧镜像，需在新镜像上复现）。
- **C**：`mtd list` → `mtd read boot 0x81000000 0 0x800` → `md.b 0x81000000 0x80`
  → **直接拔电**（不要 `reset`）→ 上电。期望正常启动：证明脏状态不持久、NAND 只读本身安全，
  `md.b` 里应看到 BootROM 头，这是 P0-D 的第一个可用证据。

### 十轮循环（P0-C 的验收项）

当前只能**每轮断电**进入（NAND 访问后 `reset` 会挂）：

```
# 拔电 ≥10 s → 上电 → 原厂 =>
loady 0x84000000
crc32 0x84000000 0x6D390
bootm 0x84000000#conf@133
# SK-D840N>
sleep 10
```

- 第 1–9 轮：结尾用 `reset`（先确认实验 A 通过）。
- 第 10 轮：做 NAND 访问（`mtd list` / `mtd read`），做完**拔电**。
- 每轮记：`Total Size` / `crc32` 值 / 是否进 `SK-D840N>` / 复位后 `pll init` 的 MHz。
- Step 4–6（`?`/`dm tree`/`bdinfo`/`sleep`）只需首轮、第 5 轮、第 10 轮做。

### 做完之后

1. 修问题 6（恢复 CRPM 寄存器 / 或让 `sysreset` 走全片复位），然后才谈「`reset` 可靠」。
2. 回填 `README.sk-d840n.md`、`ROADMAP.sk-d840n.md` 的 P0-C 行。
3. 进 P0-D：`mtd read kernel0 0x81000000 0x200000` 读槽头、对照原厂 `zxboot` 校验路径。

---

## 6. 硬规则 / 别踩

- **NAND 访问之后不要 `reset`**，只能拔电（问题 6）。
- `mtd read` 落地地址必须 **< `0x88000000`**（实际 `< 0x85F6DF20` 更稳）；越界是
  translation fault 挂死，**没有报错**。
- 没有 `nand` 命令；语法是 `mtd read[.raw][.oob] <name> <addr> [<off> [<size>]]`（`cmd/mtd.c:1262`）。
- `crc32` 长度固定 `0x6D390`；`Total Size` 不是这个数就重传，别改地址凑。
- 别用 `0x6D400` / 447,488 的旧 itb（带 `.env` bug）。
- 两个 artifact 内层文件名相同，只能靠 artifact 名区分；发错不报错但行为不同。
- 原厂 env 只动 `bootdelay`（可选 `saveenv`）；不要 `saveenv` 别的东西。
- 不要在本地编译，走 GitHub Actions；推送 doc-only 改动同样会触发 CI。
- 卡死时 `Ctrl-C` 无效，只能拔电；复测时日志另存 `TTL_4.txt`、`TTL_5.txt`，别覆盖已有三份。

---

## 7. 文件地图

| 路径 | 内容 |
| --- | --- |
| `docs/HANDOFF-p0c.md` | 本文件 |
| `docs/p0c-run1.md` | run 1–3 实测证据、问题 1–6、原厂启动链对照数据 |
| `doc/sk-d840n-p0c-bringup.md` | 上板手册 Step 0–8、记录模板、作废判据 |
| `doc/sk-d840n-p0b-build.md` | 构建记录、工具链版本、`.config` 核对 |
| `doc/sk-d840n-p0a-capture.md` | 原厂固件现场（分区、启动链、PSCI） |
| `doc/sk-d840n-psci-strategy.md` | PSCI 提供者取证、分路径矩阵、上板判据 |
| `ROADMAP.sk-d840n.md` | P0–P3 路线与验收项 |
| `README.sk-d840n.md` | 板级说明 |
| `board/zte/sk-d840n/`（`sk-d840n.env`、`ram-boot.its`、`Makefile`） | 板级：环境变量、FIT、厂商 zxboot 命令 |
| `arch/arm/mach-zx279133/init.c` | DRAM/MMU 窗口与 `board_get_usable_ram_top()` |
| `arch/arm/dts/zx279133-skyworth-sk-d840n.dts` | DT：syscon、wdt0、sfc、uart、leds |
| `drivers/clk/clk_zx279133.c` | 最小 SFC 时钟提供者（改 `SFC_CTRL`、TOPCRM 门控） |
| `drivers/spi/zx279133_sfc.c` | SFC 驱动（spi-nand 挂它） |
| `drivers/sysreset/sysreset_ZX279133.c` | WDT0 复位（唯一的 `reset` 路径） |

串口日志（**不在 git 里**，在 `E:/Project/OpenWrt/docs/`）：
`TTL_UBOOT_SK-D840N.txt`（run 1）、`_2.txt`（run 2）、`_3.txt`（run 3）。

---

## 8. 验收清单

- [x] RAM 启动出 `SK-D840N>`（run 1）
- [x] 横幅 / DRAM 512 MiB / 设备模型 / 串口 / `?` / `dm tree` / `bdinfo` / `sleep`
- [x] `.env` 根因定案并修复（`f8af33df`），启动不再报 `import failed`
- [ ] 我们阶段 `printenv` = 12 变量 / ≈310 B
- [ ] `reset` 路径有日志证据（问题 4）
- [ ] NAND 访问后 `reset` 不再挂死（问题 6，**阻塞**）
- [ ] 连续 10 次进控制台、运行期间无意外重启（P0-C 验收项）
- [ ] `mtd read` 读槽头与 `md.b` 证据（P0-D 起点，实验 C 顺带就做了）
