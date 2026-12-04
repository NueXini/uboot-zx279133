# 交接：SK-D840N / ZX279133 第二阶段 U-Boot（run 4 已上板）

写给下一个接手的 agent。读完这一份就够接活，不需要重读历史会话。
**取代** [`docs/HANDOFF-p0c.md`](HANDOFF-p0c.md)（那份写于 run 3 之前，问题 6 的取证
步骤和 `md.w` 用法都已作废，硬事实仍然有效）。

最后更新：2026-12-04，run 4 已上板。**钩子修复已重建（run `47347624796`，commit
`78d54858`），EL 已测：`EL1` + `PSCI v1.0 above us`（§3.5）。**

---

## 1. 一句话状态

RAM 第二阶段能从 `0x84000000` 启动、给出 `SK-D840N>` 控制台、`mtd list` 能列出 15 个
分区；**但 run 3 证明三件事**：

1. 我们自己的 `board_init()` / `board_late_init()` / `ft_board_setup()` **一个都没跑**
   —— 两个 defconfig 缺 `CONFIG_BOARD_INIT` / `CONFIG_BOARD_LATE_INIT` /
   `CONFIG_OF_BOARD_SETUP`，U-Boot 把这三个钩子整段裁掉了。**已修并重建，run 4 的镜像
   已带这些打印；闸门见 §5 Step 1。**
2. 原厂 U-Boot 在跳进我们之前就已经把 PSCI 装好了（实测打印，见 §3.3）——
   **PSCI 策略从「单核 DT」翻成「PSCI 客户端」**，方向定了。
3. ~~我们自己的 EL 仍然未知~~ **run 4 已测：`EL1` + `PSCI v1.0 above us`**（§3.5），
   双核在 RAM 链式路径下直接可用。run 4 剩下的未知量只有「`reset` 走哪条路」与
   「NAND 访问后 `reset` 为何挂死」。

---

## 2. 硬事实

| 项 | 值 |
| --- | --- |
| 仓库 | `E:/Project/OpenWrt/uboot-zx279133`（`uboot-an758x` 的 fork） |
| 板卡 | 光猫 SK-D840N，SoC ZX279133，DDR3 512 MiB，SPI NAND 256 MiB |
| 分支 / HEAD | `main`，`78d54858`（工作区干净） |
| run 4 镜像 | CI run `47347624796`，artifact `zx279133-sk-d840n-debug`（zip 1,789,054 B） |
| 提交 | 钩子修复 `13daa58c`、交接与清单 `3e9faff2`、CI 闸门 `78d54858`，均已推到 `origin/main` |
| **旧镜像，别用** | `psci-strategy` @ `3bc887ad`：三个 Kconfig 钩子仍被裁掉，就是 run 3 那个 |
| 编译 | **一律 GitHub Actions**，不在本地编译，`.github/workflows/build.yml` |
| 串口 | 115200 8N1 无流控，YMODEM 1K，449 KB 约 40–60 s |

### 构建产物

```
bash ./build-zx279133.sh out/<dir> <defconfig>
```

| defconfig | artifact | 用途 |
| --- | --- | --- |
| `zx279133_sk-d840n_debug_defconfig` | `zx279133-sk-d840n-debug` | `LOGLEVEL=6`、`BOOTDELAY=-1` 停控制台、bootcmd 只 echo 不读 NAND |
| `zx279133_sk-d840n_defconfig` | `zx279133-sk-d840n` | 默认版：3 秒后自动 `zxboot` 读 NAND |

产物 `out/<dir>/u-boot.bin` 与 `out/<dir>/u-boot-sk-d840n-ram.itb`（`build-zx279133.sh:31-36`
用 `board/zte/sk-d840n/ram-boot.its` + `tools/mkimage`）。**两个 artifact 内层文件名相同**，
只能靠 artifact 名区分，发错不报错但行为不同。

**尺寸与 CRC32 一律从 artifact 里的 `build-report.txt` 读，不要抄文档里的数字**
（run 4 实测 449,624 B = `0x6dc58` / CRC32 `0x9bf5ff9c`；run 3 是 448,328 B = `0x6D748` /
`0x9a32e274`。重建后必然变）。

### 启动流程（每次上电手打）

原厂 `=>`：

```
loady 0x84000000                        # 然后 YMODEM 发 .itb
crc32 0x84000000 0x6dc58                # 必须回 9bf5ff9c（run 4 实测）
bootm 0x84000000#conf@133
```

**注意：run 3 日志里是 `Hit any key to stop autoboot: 0`，5 秒窗口没生效。**
上一轮做的 `setenv bootdelay 5; saveenv` 要么没执行、要么没落到 NAND。进原厂 `=>` 后
先 `printenv bootdelay` 确认；不是 5 就补一次 `setenv bootdelay 5; saveenv`
（原厂自己每次启动都在写这块 NAND env，只改一个键不是新增风险）。

厂商 `bootm` 把 kernel 搬到 `0x86000000`、fdt 搬到约 `0x9f6e9000`，
`Starting kernel ...` 之后才是我们自己的 `SK-D840N>`。

**横幅身份校验：** 新镜像必须打 `U-Boot 2026.07-g78d54858b485`（run 3 是
`g3bc887ad3798`）。hash 不对就是发错 artifact，拔电重来——旧镜像不会打 EL 行，
测下去只会把 run 3 的结论再抄一遍。hash 就是 `git rev-parse --short=12 <commit>`，
换 run 时按 commit 现算，别信文档里的旧值。

### 运行期内存布局

| 项 | 值 |
| --- | --- |
| `relocaddr` | `0x87f8f000`（run 1–2 实测；run 3 未打 `bdinfo`） |
| `sp start` / lmb 边界 | `0x85F6DF20` |
| 可用窗口 | `[0x80000000, 0x85F6DF20)` ≈ 95.43 MiB |
| lmb `reserved[0]` | `[0x85F6DF20, 0x9fffffff]`，`no-overwrite`（设计如此，不是 bug） |
| MMU 映射上限 | `0x88000000`（`arch/arm/mach-zx279133/init.c:14` `ZX279133_UBOOT_RAM_SIZE = SZ_128M`，`:48-51` `board_get_usable_ram_top()`） |

### NAND 分区表（`mtd list` 实测，两次一致）

几何：block `0x20000`、min I/O `0x800`、ECC 8bit/512B step、bitflip threshold 6，
总容量 `0x10000000`。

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

（`mtd list` 报 `OOB size: 128`、`OOB available: 63`，**而原厂 SPI NAND probe 报
`OOB size: 64`** —— 见 §4.3。）

---

## 3. run 3 发生了什么（时间线，含关键日志）

日志：`E:/Project/OpenWrt/docs/logs/TTL_ psci-strategy_2.txt`（209 行，注意文件名里有空格）。
同目录另有 `TTL_ psci-strategy_1.txt`（100 KB，run 2 及更早）。

### 3.1 第一次上电：启动成功，但没有 EL 打印

我们镜像的横幅（`U-Boot 2026.07-g3bc887ad3798 (Dec 04 2026 - 12:36:41 +0000)`）下面直接是
`CPU:` / `Model:` / `DRAM:` / `Core:  19 devices, 14 uclasses` / `MMC:` /
`Loading Environment from nowhere... OK` / `In:` / `Out:` / `Err:` → 然后是 `SK-D840N> `。

**中间没有 `ZX279133: started at EL…`。** 这就是 §3.2 那个 bug。

### 3.2 根因：三个 Kconfig 钩子全被裁掉

| 钩子 | 调用点 | 依赖 |
| --- | --- | --- |
| `board_init()` | `common/board_r.c:635-637` | `#if CONFIG_IS_ENABLED(BOARD_INIT)` |
| `board_late_init()` | `common/board_r.c:757-759` | `#if CONFIG_IS_ENABLED(BOARD_LATE_INIT)` |
| `ft_board_setup()` | `boot/image-fdt.c:653` | `if (IS_ENABLED(CONFIG_OF_BOARD_SETUP))` |

两个 defconfig 一个都没有。后果：编译链接全过、板子照常启动、PSCI 策略**静默失效**；
连 `board_init()` 里的 `bi_boot_params` 都没设过。

已修（工作区未提交）：

- `configs/zx279133_sk-d840n_debug_defconfig` 与 `configs/zx279133_sk-d840n_defconfig`
  都加 `CONFIG_BOARD_INIT=y`、`CONFIG_BOARD_LATE_INIT=y`、`CONFIG_OF_BOARD_SETUP=y`
- `board/zte/sk-d840n/sk-d840n.c:25-45` 加编译期闸门，缺任何一个直接 `#error`：

```c
#if !IS_ENABLED(CONFIG_BOARD_LATE_INIT)
#error "board_late_init() would never be called: set CONFIG_BOARD_LATE_INIT=y"
#endif
```

### 3.3 原厂 PSCI 实测在跑（任务 A 的答案）

`Starting kernel ...` 之后、我们横幅之前，**原厂 U-Boot** 打印：

```
CPU0: Set slave cpu addr = 0x00211A8C
SLAVECPU: Cpu = 00000001 online successfully in psci!
init psci ok!!
```

含义：原厂 U-Boot（自身横幅 `el=3`）把 CPU1 释放到 SRAM `0x00211A8C` 上运行 PSCI 固件，
然后才把我们的镜像当 "kernel" 跳进来。**我们下面有一个活着的 PSCI 提供者。**

这行 `init psci ok!!` 在 `stock-backup/mtd1-boot.bin` 的 `0x9331b`、
`SLAVECPU…` 在 `0x8c67c` —— 之前只有静态字符串证据，现在是**实测执行**。
已写进 `doc/sk-d840n-psci-strategy.md` 的证据表。

### 3.4 实验 D：`.w` 是 16 位，白测一半；写 LSP1 把控制台写死了

用户在 `SK-D840N> ` 下执行（原清单给的命令）：

```
md.w 0x10D0002C 1  → 10d0002c: 001b
md.w 0x10E10038 1  → 10e10038: f77f
md.w 0x10E10208 1  → 10e10208: 0101
md.w 0x14F00034 1  → 14f00034: 081b
mtd list
md.w 0x10D0002C 1  → 10d0002c: 005b     ← 变了
md.w 0x10E10038 1  → 10e10038: f77f
md.w 0x10E10208 1  → 10e10208: 0101
md.w 0x14F00034 1  → 14f00034: 081b
mw.w 0x10D0002C 0x001b   → 正常返回提示符
mw.w 0x10E10038 0xf77f   → 正常
mw.w 0x10E10208 0x0101   → 正常
mw.w 0x14F00034 0x081b   → 卡死，再无输出
```

两条教训：

1. **`md.w` / `mw.w` 是 16 位**（`common/command.c` 的 `cmd_get_data_size()`：
   `.b`=1、`.w`=2、`.l`=4）。上面 8 条读到的都只是低半字，`0x10E10038` 的 **bit16 在
   上半字，等于没测**。要读 32 位必须 `md.l` / `mw.l`。看到 4 位十六进制就是后缀用错了。
2. **`0x14F00034` 只能读不能写**。它是 LSP1 时钟门控（DTS
   `arch/arm/dts/zx279133-skyworth-sk-d840n.dts:107` 的 `lsp1_clk: syscon@14f00000` + 0x34），
   写回去的是刚读到的同一个值，**值没错，错在 16 位存储**，写下去当场丢控制台。
   驱动 `drivers/sysreset/sysreset_ZX279133.c` 用的是 32 位 regmap 写，所以一直没出事。

唯一有效的收获：**`0x10D0002C` 从 `0x001b` 变成 `0x005b`，即 bit 6 置 1**
（`GENMASK(11,6)` 分频字段 0→1）。这是 `mtd list`（`zx_sfc_probe`）的确定副作用。

### 3.5 run 4：EL 已测，`EL1` + `PSCI v1.0 above us`

镜像：run `47347624796`（commit `78d54858`）的 `zx279133-sk-d840n-debug`。
**完整串口日志已存档：[`docs/p0c-run4.log`](p0c-run4.log)。**
`## Required Kconfig` 三行均为 `=y`；`## RAM image identity` =
`bytes 449624, hex 0x6dc58, crc32 0x9bf5ff9c`，上板两条都逐位对上了：
`## Total Size = 0x0006dc58 = 449624 Bytes`、`crc32 for 84000000 ... 8406dc57 ==> 9bf5ff9c`。

原厂段再次确认 `el=3` 与 `init psci ok!!`（与 §3.3 一致），随后我们的横幅下面打出：

```
ZX279133: started at EL1
ZX279133: probing PSCI_VERSION via SMC
ZX279133: PSCI v1.0 above us
```

判读：

1. **`EL1`，不是先前推演的 `EL2`。** 原厂把我们当 Linux kernel 直接跳进
   `0x86000000` 的 ARM64 image header，跳转前不做任何 EL 切换，所以我们就在原厂
   kernel 的入口级别起来。`arch/arm/lib/bootm.c` 的 `armv8_switch_to_el2()` 只在
   我们**自己** bootm 别人时才走，且 `arch/arm/cpu/armv8/transition.S` 的 `switch_el`
   在 EL1 直接 `br x4`，不会去写 EL2 寄存器。
2. **`PSCI_VERSION` 经 SMC 返回 `0x00010000`**，原厂 EL3 处理器仍在服务 →
   `zx_psci_unusable` 保持 false → `ft_board_setup()` 立即返回，`/psci` 与 `cpu@1`
   原样交给 Linux。**双核白拿，SMP 不再是本阶段的里程碑。**
3. EL1 也意味着 `CONFIG_ARMV8_PSCI`（需 EL3）在本阶段既不可用也不需要。

三个 Kconfig 钩子已生效的直接证据：`ZX279133:` 三行全部打出（它们都在
`board_late_init()` 里），且 `ft_board_setup` 出现在 bootm 路径上。

**横幅哈希不可用作闸门：** 本次横幅实测为 `U-Boot 2026.07-g78d54858b485`（原样抄录，
13 个字符且含非十六进制 `o`），与 `scripts/setlocalversion` 的 `-g` + 12 hex 格式
不符，也与 commit `78d54858b485` 不符，**待用 `version` 命令复核**。所以镜像身份
一律用 `Total Size` + `crc32` 两道对上，再用「有没有 `ZX279133:` 行」判断代码版本。

---

## 4. 未定案（这就是下一步）

### 4.1 问题 6 —— NAND 访问后 `reset` 挂死（**仍阻塞 P0-C**）

`mtd list` 之后 `reset` → `pll init, cpu freq=880 MHz`（冷启动是 `1000 MHz`）
→ `crpm init ok` → **再无输出**（`DDR3 8bit 1600 Mbps` 从未打印），只能拔电。

| 轮次 | 复位前做过 | 结果 |
| --- | --- | --- |
| run 1 | `?`/`dm tree`/`bdinfo`/`sleep 10` | 正常，1000 MHz，原厂 Linux 起 |
| run 2 | 同上 + **`mtd list`** | 880 MHz，卡死 |
| run 3 | **没有做 reset**（卡在 §3.4） | 无数据 |

带 `mtd` 2/2 卡，不带 1/1 正常。冷启动永远正常。

已确认的脏寄存器：`0x10D0002C` bit6（SFC 分频）。
**未测**：`0x10E10038` bit16（TOPCRM wclk 门控，PLL/时钟管理器，880 vs 1000 最可疑在此）、
`0x10E10208`（WDT0 复位路由，mask `0x10`）、`0x14F00034`（WDT0 时钟门控 bit0/1）。

假设：WDT0 复位**不复位 CRPM/LSP 块**，我们写进去的值被原厂引导继承，它按残留分频算出
880 MHz，据此配 DDR 时序 → 挂死。**未证实。**

### 4.2 问题 4 —— `reset` 走的哪条路没有日志证据（**仍未取证**）

`CONFIG_SYSRESET_PSCI is not set`，`CONFIG_SYSRESET=y` 时 `reset_cpu()` 由
`drivers/sysreset/sysreset-uclass.c:115` 提供，uclass 里唯一驱动就是
`drivers/sysreset/sysreset_ZX279133.c`（DT `compatible = "zte,zx279133-watchdog"`）。
但 `zx_wdt_probe()` 结尾的 `dev_info("route %#x:%#x, %d s")` 从未打印，
`dm tree` 里该设备也没 probe，同时没有任何 `dev_err`。

run 3 没做 `reset`，所以这条依然零证据。定案办法：`setenv log_level 7` 之后 `reset`。

### 4.3 新发现 —— OOB size 报 128，硬件是 64

`mtd list` 报 `OOB size: 128 bytes, OOB available: 63 bytes`；
原厂 probe 报 `spi_nand spi-flash@0: 256 MiB, block size: 128 KiB, page size: 2048, OOB size: 64`。

DTS 的 `flash@0`（`arch/arm/dts/zx279133-skyworth-sk-d840n.dts:144`）没写
`nand-ecc-*` / `oob-size`，是驱动从参数页推的。读主数据不受影响，但 `mtd read.oob`
和将来写入会受影响。低优先级，记在 P1-A 里。

---

## 5. 下一步该做什么（按顺序）

### Step 1 —— 提交并重建（**已完成**，run 4 直接用 `47347624796`）

1. ~~复查工作区~~：`13daa58c` + `3e9faff2` + `78d54858` 已在 `main` 上，工作区干净。
2. ~~提交推送~~：CI run `47347624796`（commit `78d54858`）成功，两个 artifact 都已生成。
   **用它，不要用 `47346007773`**：`78d54858` 只改 workflow 与文档、代码零差异，
   但只有它的 `build-report.txt` 带下面两段（`47346007773` 是旧 workflow 生成的，只能手算）。
3. 三个 Kconfig 现在由 CI 的 `Check required Kconfig` 步骤硬挡（缺一个就 `::error::` 失败），
   并写进 `build-report.txt` 的 `## Required Kconfig` 段。run 4 实测三行 `=y`：
   `CONFIG_OF_BOARD_SETUP=y` / `CONFIG_BOARD_INIT=y` / `CONFIG_BOARD_LATE_INIT=y`。
4. `.itb` 身份从 `## RAM image identity` 段抄，run 4 实测
   `bytes 449624, hex 0x6dc58, crc32 0x9bf5ff9c`（≈439 KiB，YMODEM 约 40–60 s）。

闸门共三道，任何一道都足以拦住 §3.2 那种静默失效：defconfig 显式三项、
`board/zte/sk-d840n/sk-d840n.c:36-44` 的 `#error`、CI 的 grep 步骤。

### Step 2 —— run 4 上板（一次上电，按顺序做）

完整命令在 `doc/sk-d840n-run4-checklist.md`（已按 run 3 的教训改过：`.w`→`.l`、
删掉 LSP1 写入、补了 `"Synchronous Abort"` 判据行、新增「run 3 已经确认的事」章节）。
要点：

1. **启动后立刻看横幅下面有没有 `ZX279133: started at EL…`**。这是 run 4 的头号目标，
   **已测（2026-12-04）：`EL1` + `PSCI v1.0 above us`，见 §3.5**。判定表保留给后续重跑：
   - `EL3` + `no EL3 monitor below, Linux gets one CPU` → 我们就是最高级，与 §3.3 矛盾，
     需要重新解释原厂的 `init psci`（可能只装在某颗核的 SRAM 上而我们不在它下面）
   - `EL1`/`EL2` + `probing PSCI_VERSION via SMC` + `PSCI v1.0 above us` → **最理想**，
     双核白拿（**已实测命中**）
   - `EL1`/`EL2` + `no PSCI above us` → SMC 被吞或返回 NOT_SUPPORTED，记返回值
   - `probing …` 之后出现 `"Synchronous Abort" handler, esr 0x…`
     （`arch/arm/lib/interrupts_64.c` 的 `do_sync`）→ **这就是答案**，抄下 esr 拔电
   - `probing …` 之后完全静默 → 拔电，别重试
2. `printenv`（必须 12 变量 / ≈310 B）、`dm tree`（看 `zte,zx279133-watchdog` 有没有 probe，
   问题 4）、`bdinfo`（`relocaddr` 必须 `≥ 0x8606a428` 且 `< 0x88000000`）、`sleep 10` 对秒表。
3. 实验 D，全部用 `.l`，**不写 `0x14F00034`**：

```
md.l 0x10D0002C 1
md.l 0x10E10038 1
md.l 0x10E10208 1
md.l 0x14F00034 1
mtd list
md.l 0x10D0002C 1
md.l 0x10E10038 1
md.l 0x10E10208 1
md.l 0x14F00034 1
```

4. **先做一次最小化二分**：只把 `0x10D0002C` 写回 `0x001b`（已知脏的那一个），
   `md.l` 确认写进去了，然后 `reset`。

```
mw.l 0x10D0002C 0x0000001b
md.l 0x10D0002C 1
setenv log_level 7
reset
```

- **回到 1000 MHz 且原厂 Linux 起** → SFC 分频就是元凶，机制定案。
  修法：`zx_wdt_request()` 里在 arm WDT 之前恢复（或 probe 时保存原值）。
- **仍 880 MHz 卡死** → 不是它。下次上电把 `0x10E10038`（含 bit16）写回原值再试，
  两个都写回还卡，就做 `md.l 0x10E10000 0x20` 前后对比（TOPCRM 前 0x80 字节）。
- 注意 `reset` 这一步同时是问题 4 的取证点：`setenv log_level 7` 之后应看到
  `route 0x0:0x10, 1 s`（debug 版 `LOGLEVEL=6` 编译进 dev_info）。

5. 每轮都要记：`Total Size`、`crc32`、`pll init` 的 MHz、有没有进控制台。

### Step 3 —— 把 PSCI 策略落到文档与配置

§3.3 之后方向已经明确，**等 §5 Step 2 第 1 条的实测 EL 才能定稿** ——
**已于 run 4 定稿（见 §3.5）**：

- 实测为 `EL1` + `PSCI v1.0 above us`（先前推演的是 `EL2`，实测低一级，结论不变）：
  `ft_board_setup()` 的剥离分支保持不触发（`zx_psci_unusable` 由 `el < 3` 判为 false），
  `/psci` 与 `cpu@1` 原样交给 Linux。`doc/sk-d840n-psci-strategy.md` 的「分路径矩阵」、
  `ROADMAP.sk-d840n.md` 的 P0-D 前置、`README.sk-d840n.md` 的 EL 说明**均已改完**，
  SMP 已从「独立里程碑」降级为「直接可用」（仅 P2/P3 由 preloader 跳 EL3 时才需要）。
- `EL1` 还意味着 `CONFIG_ARMV8_PSCI`（需 EL3）在本阶段既不可用也不需要。
- 若后续重跑出现 `EL3`：策略回到单核 DT，且要重新解释 §3.3。

### Step 4 —— 十轮循环（P0-C 的验收项，问题 6 未修前只能每轮断电）

```
# 拔电 ≥10 s → 上电 → 原厂 => → loady / crc32 / bootm → SK-D840N>
sleep 10
```

第 1–9 轮结尾用 `reset`（先确认 Step 2 的二分结果），第 10 轮做 NAND 访问后**拔电**。
Step 2 的第 2 条（`?`/`dm tree`/`bdinfo`/`sleep`）只在首轮、第 5 轮、第 10 轮做。

### Step 5 —— 做完之后

1. 修问题 6，然后才谈「`reset` 可靠」。
2. 回填 `README.sk-d840n.md`、`ROADMAP.sk-d840n.md` 的 P0-C 行。
3. 进 P0-D：`mtd read kernel0 0x81000000 0x200000` 读槽头、对照原厂 `zxboot` 校验路径。

---

## 6. 硬规则 / 别踩

- **`0x14F00034` 只读不写**（run 3 实测写死控制台）。任何寄存器写回一律用 `mw.l`。
- **NAND 访问之后不要 `reset`**，只能拔电（问题 6）。
- `mtd read` 落地地址必须 **< `0x88000000`**（实际 `< 0x85F6DF20` 更稳）；越界是
  translation fault 挂死，**没有报错**。
- 没有 `nand` 命令；语法是 `mtd read[.raw][.oob][.benchmark] <name> <addr> [<off> [<size>]]`（`cmd/mtd.c:1262`）。
- 长度 / CRC32 一律用 `build-report.txt` 的值；`Total Size` 对不上就重传，别改地址凑。
- 下载地址是 `CONFIG_SYS_LOAD_ADDR = 0x84000000`；`0x86000000` 是 kernel 的 `load` 地址，
  用错会让镜像自己压自己。
- 两个 artifact 内层文件名相同，只能靠 artifact 名区分；发错不报错但行为不同。
- 原厂 env 只动 `bootdelay`；不要 `saveenv` 别的东西。
- 不要在本地编译，走 GitHub Actions；推送 doc-only 改动同样会触发 CI。
- **禁止自动提交**，提交前问用户。
- 卡死时 `Ctrl-C` 无效，只能拔电；新日志另存 `TTL_ psci-strategy_3.txt`，别覆盖已有两份。
- 修改板级钩子时先确认对应 Kconfig 选项是 `=y`——`board_init` / `board_late_init` /
  `ft_board_setup` 三个都是可选的，漏了就是 §3.2 那种静默失效。

---

## 7. 文件地图

| 路径 | 内容 |
| --- | --- |
| `docs/HANDOFF-p0c-run4.md` | 本文件 |
| `docs/HANDOFF-p0c.md` | 上一份交接（硬事实仍有效，取证步骤已作废） |
| `docs/p0c-run1.md` | run 1–3 实测证据、问题 1–6、原厂启动链对照数据 |
| `doc/sk-d840n-run4-checklist.md` | **上板照着敲的清单**（已按 run 3 修正；run 4 已跑过前半） |
| `doc/sk-d840n-psci-strategy.md` | PSCI 提供者取证（含 §3.3 实测行）、分路径矩阵、上板判据 |
| `doc/sk-d840n-p0c-bringup.md` | 上板手册 Step 0–8、记录模板、作废判据 |
| `doc/sk-d840n-p0b-build.md` | 构建记录、工具链版本、`.config` 核对 |
| `doc/sk-d840n-p0a-capture.md` | 原厂固件现场（分区、启动链、PSCI） |
| `ROADMAP.sk-d840n.md` | P0–P3 路线与验收项 |
| `README.sk-d840n.md` | 板级说明 |
| `board/zte/sk-d840n/sk-d840n.c` | 板级：`board_init()` :52、`board_late_init()` :58（EL + SMC 探测）、`ft_board_setup()` :109（剥 `/psci`） |
| `board/zte/sk-d840n/smc.S` | `zx_smc_version()`：PSCI_VERSION over SMC，arm64 独立汇编 |
| `board/zte/sk-d840n/sk-d840n.env`、`ram-boot.its`、`Makefile` | 环境变量、FIT、厂商 zxboot 命令 |
| `arch/arm/mach-zx279133/init.c` | DRAM/MMU 窗口与 `board_get_usable_ram_top()` |
| `arch/arm/dts/zx279133-skyworth-sk-d840n.dts` | DT：`lsp0_syscon` :91、`topcrm` :95、`topcrm_wdt` :101、`lsp1_clk` :107、`wdt0` :117、`spifc` :134 |
| `drivers/clk/clk_zx279133.c` | 最小 SFC 时钟提供者（改 `SFC_CTRL`、TOPCRM 门控） |
| `drivers/spi/zx279133_sfc.c` | SFC 驱动（spi-nand 挂它） |
| `drivers/sysreset/sysreset_ZX279133.c` | WDT0 复位（唯一的 `reset` 路径） |

串口日志（**不在 git 里**）：`E:/Project/OpenWrt/docs/logs/`
`TTL_ psci-strategy_1.txt`（run 2 及更早）、`TTL_ psci-strategy_2.txt`（run 3，209 行）。
文件名里**有空格**，`grep` 时要引号。

原厂备份（只读证据）：`E:/Project/OpenWrt/stock-backup/`，
`mtd1-boot.bin`（boot 分区，含原厂 U-Boot 与 PSCI 字符串）、
`mtd6-kernel1.bin`（内核槽 FIT，`fdt@133` 在 FIT 内偏移 `0x1e0`）。

---

## 8. 验收清单

- [x] RAM 启动出 `SK-D840N>`（run 1）
- [x] 横幅 / DRAM 512 MiB / 设备模型 / 串口 / `?` / `dm tree` / `bdinfo` / `sleep`（run 1–2）
- [x] `.env` 根因定案并修复（`f8af33df`）
- [x] 我们阶段能读 NAND：`mtd list` 完整列出 15 个分区（run 2–3）
- [x] 原厂 PSCI 实测在跑（run 3，§3.3）
- [x] 三个 Kconfig 钩子真正生效（`build-report.txt` 的 `## Required Kconfig` 段三行 `=y`）
- [x] **`ZX279133: started at EL…` 打印出来**（run 4：`EL1` + `PSCI v1.0 above us`）
- [ ] 我们阶段 `printenv` = 12 变量 / ≈310 B
- [ ] `reset` 路径有日志证据（问题 4，`setenv log_level 7` + `dm tree`）
- [ ] NAND 访问后 `reset` 不再挂死（问题 6，**阻塞**）
- [ ] 连续 10 次进控制台、运行期间无意外重启（P0-C 验收项）
- [ ] `mtd read` 读槽头与 `md.b` 证据（P0-D 起点）
