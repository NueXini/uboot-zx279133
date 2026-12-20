# SK-D840N 上板操作清单（run 4+，TTL）

**用途：** 一次上板把两件剩下的事做完——(1) `reset` 路径取证，钉死「NAND 后 `reset`
卡在 880 MHz」（问题 6），(2) 补完 P0-C 的十轮循环。

> ✅ **run 4（2026-12-04）已完成本清单的前半部分**：三个 Kconfig 钩子生效、
> 镜像身份（`0x6dc58`/`0x9bf5ff9c`）对上、**EL 已测为 `EL1` + `PSCI v1.0 above us`**。
> 详见 [`docs/HANDOFF-p0c-run4.md` §3.5](../docs/HANDOFF-p0c-run4.md)。所以下面
> Step 2.4 的 EL 判定表只用在于重跑时复查；本次剩下的只有 Step 2.6（复位路径，
> 问题 4）、Step 3（寄存器对比，问题 6）与 Step 4（十轮循环）。

**前提：** 镜像来自 `main` 上最新一次成功的 CI run 的 artifact `zx279133-sk-d840n-debug`
（run 4 用的是 run `47347624796`，commit `78d54858`）。本清单只用 debug 版；默认版留给 P0-D。
**不要**用 `psci-strategy` @ `3bc887ad` 的 artifact：那一版三个 Kconfig 钩子仍被裁掉，
发进去只会原样复现 run 3 的「没有 EL 打印」。

> ⚠️ 全程唯一的写操作风险点是 Step 1.3 的 `saveenv`（只写 `bootdelay` 一个键）。
> 除此之外不写 flash，断电即回原厂。

---

## run 3 / run 4 已经确认的事（下次直接从这里起步）

1. **原厂 U-Boot 自带 PSCI，并在跳转到我们之前就装好了。** 日志（`docs/logs/TTL_ psci-strategy_2.txt`）
   在 `Starting kernel ...` 之后打印：

   ```
   CPU0: Set slave cpu addr = 0x00211A8C
   SLAVECPU: Cpu = 00000001 online successfully in psci!
   init psci ok!!
   ```

   即：原厂 U-Boot（自身横幅 `el=3`）把 CPU1 释放到 SRAM `0x00211A8C` 上跑 PSCI 固件，
   然后把我们的镜像当 "kernel" 跳进来。**我们下面有一个活着的 EL3 PSCI 提供者**，
   所以策略方向从「单核 DT」翻成「PSCI 客户端」。仍需实测我们自己所在的 EL。
2. **我们的镜像里 `board_init()` / `board_late_init()` / `ft_board_setup()` 一个都没跑。**
   两个 defconfig 都缺 `CONFIG_BOARD_INIT`、`CONFIG_BOARD_LATE_INIT`、`CONFIG_OF_BOARD_SETUP`
   （`common/board_r.c` 与 `boot/image-fdt.c` 用 `IS_ENABLED()` 把它们整段裁掉了）。
   所以 run 3 没有 `ZX279133: started at EL…`，而且交给 Linux 的 DT 里 `/psci` + `cpu@1`
   也没被剥掉。**已在代码与配置里修好，下次镜像才会有这些打印。**
3. `md.w` / `mw.w` 是 16 位，读 32 位寄存器要用 `md.l` / `mw.l`。
4. `mtd list` 会把 `0x10D0002C` 的 bit 6 置 1（`0x001b` → `0x005b`），即 `GENMASK(11,6)`
   分频字段 0→1。这是 `zx_sfc_probe` 的确定副作用。
5. **写 `0x14F00034`（LSP1 时钟门控）会当场失去控制台**，不要写。
6. **（run 4）我们自己在 `EL1`，下面有 `PSCI v1.0`。** 横幅下三行依次是
   `ZX279133: started at EL1` / `ZX279133: probing PSCI_VERSION via SMC` /
   `ZX279133: PSCI v1.0 above us`。原厂不做 EL 切换（直接当 kernel 跳），所以
   入口级别 = 原厂 kernel 入口级别 = EL1。三个 Kconfig 钩子已生效，双核白拿。
7. **（run 4）横幅哈希不可信。** 实测 `U-Boot 2026.07-g78d54858b485`（13 字符、含 `o`），
   与 commit `78d54858b485` 不符。镜像身份只用 `Total Size` + `crc32` 两道对；
   代码版本用「有没有 `ZX279133:` 三行」判。待用 `version` 命令复核。

## Step 0：PC 侧准备（上电前做完）

1. Actions 页面下载 artifact `zx279133-sk-d840n-debug`，解压取出两个文件：
   - `u-boot-sk-d840n-ram.itb` ← 要发送的镜像
   - `build-report.txt` ← 尺寸、SHA256、`.itb` 长度与 CRC32、三个 Kconfig 的**唯一权威来源**
2. 先核 report 里两段，任一段不对就别上板：
   - `## Required Kconfig`：必须恰好三行 `=y`（`BOARD_INIT` / `BOARD_LATE_INIT` / `OF_BOARD_SETUP`）
   - `## RAM image identity`：给出 `bytes` / `hex` / `crc32`

   把 `N`、`0x<长度>`、`0x<crc32>` 三个值抄在纸上。**run 4 已核实（run `47347624796`，
   commit `78d54858`，artifact zip 1,789,054 B）**：

   ```
   ## Required Kconfig
   CONFIG_OF_BOARD_SETUP=y
   CONFIG_BOARD_INIT=y
   CONFIG_BOARD_LATE_INIT=y

   ## RAM image identity
   bytes 449624, hex 0x6dc58, crc32 0x9bf5ff9c
   ```

   上板三条命令直接抄（`Bytes transferred` 必须回 `449624`，`crc32` 必须回 `9bf5ff9c`）：

   ```
   loady 0x84000000
   crc32 0x84000000 0x6dc58
   bootm 0x84000000#conf@133
   ```
3. 若 report 里没有这两段（`3e9faff2` 及更早的 run 是旧 workflow 生成的），手工补：

   ```sh
   grep -E 'CONFIG_(BOARD_INIT|BOARD_LATE_INIT|OF_BOARD_SETUP)=' .config
   python3 -c "import zlib,sys;d=open(sys.argv[1],'rb').read();print(len(d), hex(len(d)), hex(zlib.crc32(d)))" \
     u-boot-sk-d840n-ram.itb
   ```

   `grep` 必须出三行 `=y`；CRC32 与 U-Boot 的 `crc32` 一致（同一个 zlib 多项式）。
4. 终端设置：**115200 8N1、无流控、必须开日志落盘**（建议 `p0c-run4.log`）。
5. 终端要支持 YMODEM 发送（SecureCRT: Transfer → Send Ymodem；Tera Term:
   File → Transfer → YMODEM → Send；`picocom --send-cmd "sb -vv"`）。
6. 手机秒表备好（Step 2 的 `sleep 10`、Step 5 的复位延时要用）。

**不要**把 `.itb` 发到 `0x86000000`。`0x86000000` 是 FIT 里 kernel 的 `load`
地址，`bootm` 自己会把镜像搬上去；下载地址用 `CONFIG_SYS_LOAD_ADDR = 0x84000000`。

---

## Step 1：进原厂控制台，抢不到就先放宽窗口

1. 终端连好再上电。原厂 NAND env 里 `bootdelay=0`，窗口 0 秒，冷启动会直接进原厂
   Linux。**先按住一个键再上电**能提高命中率。
2. 进到 `=>` 后打标记并记录：

   ```
   S0-CONSOLE
   version
   printenv bootdelay
   ```

3. 若 `bootdelay` 不是 5，做一次（**本清单唯一的 `saveenv`**）：

   ```
   setenv bootdelay 5
   saveenv
   ```

   - 为什么可以写：原厂自己在每次启动的 `bootcmd` 里就执行 `Saving Environment to
     NAND`（run 1 日志可见 `Erasing at 0x1c0000`），只改一个键，不是新增风险类别。
   - 回退：`setenv bootdelay 0; saveenv`。
   - 之后每次上电和每次 `reset` 都有稳定 5 秒窗口。

---

## Step 2：第一次上电 —— 零 NAND 风险的 A 阶段

**这一轮完全不碰 NAND**，只回答「我们在哪个 EL」和「`reset` 走哪条路」。

### 2.1 下载

```
S1-LOADY
loady 0x84000000
```

终端用 YMODEM 发送 `u-boot-sk-d840n-ram.itb`（约 1 分钟）。
期望 `## Ready for binary (ymodem) download to 0x84000000 at 115200 bps...`，
结束打印 `Bytes transferred = <N>`。

- `<N>` 必须与 Step 0 的 `N` 逐位相同。**不等就重传，不要改地址凑。**

### 2.2 校验

```
S1-CHECK
crc32 0x84000000 0x<长度>
```

`0x<长度>` 用 Step 0 算出的十六进制。结果必须与 Step 0 的 `0x<crc32>` 完全相同。
不同就重传，不要继续。

### 2.3 启动

```
S1-BOOTM
bootm 0x84000000#conf@133
```

**照抄这段输出**（P0-D 要用）：`Load Address` / `Entry Point`（应均为 `0x86000000`）、
`Verifying Hash Integrity ... OK`、`Loading Device Tree to 0x…`。

已知且无害的两行，不要当故障：
- `NOTICE: reserving fdt memory region failed`
- `Unable to update property /soc/bdinfo:vid_list, err=FDT_ERR_NOTFOUND`

### 2.4 ★ 两个观察点（run 4 已测，重跑时复查）

出现 `CPU:   ZTE ZX279133 (vendor-initialized second stage)` 和 `SK-D840N> ` 之后，
出现 `CPU:   ZTE ZX279133 (vendor-initialized second stage)` 和 `SK-D840N> ` 之后，
**镜像身份用两道对，不要只看横幅哈希**：`## Total Size = 0x0006dc58 = 449624 Bytes`
+ `crc32 for 84000000 ... 8406dc57 ==> 9bf5ff9c`，两者都对上就是本次镜像。

> ⚠️ **run 4 实测教训**：横幅打出来的是 `U-Boot 2026.07-g78d54858b485`（原样抄录，
> 13 个字符且含非十六进制 `o`），既不是 `scripts/setlocalversion` 的 `-g` + 12 hex
> 格式，也与 commit `78d54858b485` 不符，待 `version` 命令复核。**所以哈希不能当
> 闸门**——按旧版清单你会把好镜像扔掉。真正的判据是下面这三行 `ZX279133:` 打出来：
> `started at EL…` / `probing PSCI_VERSION via SMC` / `PSCI v… above us`。

**然后往上看这几行并原样抄下**：

| 打印 | 含义 | 后续 |
| --- | --- | --- |
| `ZX279133: started at EL3` 然后 `ZX279133: no EL3 monitor below, Linux gets one CPU` | 我们就是最高异常级，下面没有任何固件 | 单核 DT 已由 `ft_board_setup()` 自动完成；SMP 成为独立里程碑 |
| `ZX279133: started at EL2` → `probing PSCI_VERSION via SMC` → `ZX279133: PSCI v1.0 above us` | 原厂 EL3 处理器还活着。**run 4 实测命中，首行是 `started at EL1`** | **最理想**：双核白拿，P0-D 可直进 ZWRT，SMP 不是阻塞项 |
| `ZX279133: started at EL2` → `probing PSCI_VERSION via SMC` → `ZX279133: no PSCI above us, Linux gets one CPU` | 在 EL2 但下面没有处理器（SMC 被吞或返回 NOT_SUPPORTED） | 记录返回值，说明原厂向量已被打掉 |
| `probing PSCI_VERSION via SMC` 之后出现 `"Synchronous Abort" handler, esr 0x…` | SMC 陷入同步异常（`arch/arm/lib/interrupts_64.c` 的 `do_sync`），没有可用的 PSCI | **这就是答案**：抄下 esr 和 EL 行，拔电；后面用默认版做实验 D |
| `probing PSCI_VERSION via SMC` 之后**再无输出、也不重启** | 最坏情况：异常处理本身也没跑到 | **立即拔电**，记下最后一行，别重试 |

### 2.5 控制台稳定性 + 占用核对

```
echo ==== S4-CONSOLE ====
?
help
printenv
dm tree
sleep 10
```

- `sleep 10` 对秒表，误差 > 5% 记下实际读数。
- `printenv` 必须是 **12 个变量 / ≈310 B**（问题 1 的最终验收）。

```
echo ==== S5-BDINFO ====
bdinfo
```

抄全，硬边界只有一条：`relocaddr ≥ 0x8606a428`（`_end`）且 `< 0x88000000`。
重点字段：`Top of RAM` 应 `0x88000000`、`relocaddr` 约 `0x87f9f000`、`sp start`。

### 2.6 复位（问题 4 定案）

```
echo ==== S6-RESET ====
setenv log_level 7
reset
```

期望顺序：
1. `route 0x0:0x10, 1 s`（debug 版 `LOGLEVEL=6` 才会打这一行）
2. 约 1–2 s 后掉电重启，串口静默后重新出现原厂启动日志

| 现象 | 定位 | 只改这里 |
| --- | --- | --- |
| `watchdog never became ready (status 0x…)` | LSP1 `0x34` 的 gate 位号/极性 | `drivers/sysreset/sysreset_zx279133.c` 常量 |
| `watchdog reached zero without resetting the SoC` | 复位路由 `0x10e10208` bit 4 | 同上 / DTS `zte,reset-mask` |
| `reset route did not latch` / `cannot enable the reset route` | DTS `zte,reset-offset` / `zte,reset-mask` | DTS |
| 完全静默且没重启 | 卡在 WDT 等待 | 拔电，保留最后输出 |
| 约 2 s 才掉电 | WDT 分频是 32 而非 16 | **这是结论不是故障**，记录即可 |

> 这一轮 `reset` 时**还没碰过 NAND**，所以正常情况下应该干净地回到原厂并 1000 MHz
> 起 DDR。如果这里就已经 880 MHz 卡死，说明脏状态另有来源（不是 SFC 分频），
> 这是很强的信息，务必记下。

---

## Step 3：第二次上电 —— B 阶段，实验 D（寄存器对比）

> ⚠️ **修正（run 3 实测）**
>
> - `md.w` / `mw.w` 在 U-Boot 里是 **16 位**（`common/command.c` 的 `cmd_get_data_size()`：
>   `.b`=1、`.w`=2、`.l`=4）。上一版用 `.w` 读 32 位寄存器，只拿到低半字，
>   `0x10E10038` 的 bit16 根本没被读到。**全部改用 `.l`**；读到 4 位十六进制就是后缀用错了。
> - **不要再写 `0x14F00034`**。它是 LSP1 时钟门控（DTS 里 `lsp1_clk` 的基址 + 0x34），
>   16 位写进去会当场失去控制台（run 3 就卡在这里）。驱动里用的是 32 位 regmap 写。

目的：找出 `mtd list` 到底改了哪一位。**先读、后 mtd、再读、写回、reset。**

### 3.1 重新下载（RAM 已丢）

```
S1-LOADY
loady 0x84000000
crc32 0x84000000 0x<长度>
bootm 0x84000000#conf@133
```

（同 Step 2.1–2.3，`Bytes transferred` 与 `crc32` 都要再核一次。）

### 3.2 第一组：`mtd` 之前的原始值

```
==== S7-REG-BEFORE ====
md.l 0x10D0002C 1
md.l 0x10E10038 1
md.l 0x10E10208 1
md.l 0x14F00034 1
```

**四个值全部抄下来**（后面写回要用），格式类似 `10d0002c: 00000000`。

### 3.3 触发 NAND

```
==== S7-MTDLIST ====
mtd list
```

记下输出（分区表本身就是 P0-D 的证据，run 2/3 已取过，这次确认一致即可）。

### 3.4 第二组：`mtd` 之后

```
==== S7-REG-AFTER ====
md.l 0x10D0002C 1
md.l 0x10E10038 1
md.l 0x10E10208 1
md.l 0x14F00034 1
```

**逐位对比 3.2 与 3.4。** 判据：

| 发现 | 结论 |
| --- | --- |
| `0x10E10038` 的 **bit16** 由 0→1 | 基本定案：TOPCRM wclk 门控被打开，原厂继承后算出 880 MHz |
| `0x10D0002C` 的分频字段（`GENMASK(11,6)`）变化 | SFC 分频脏，同样定案（机制相同） |
| `0x14F00034` 的 bit0/1 变化 | WDT0 时钟门控脏 |
| 四个都没变 | 脏的不止这四个寄存器，走 3.6 的扩展读 |

**run 3 已观测到的部分**（16 位读数，只有低半字）：`0x10D0002C` 从 `0x001b` 变成 `0x005b`，
即 **bit 6 置 1**，也就是 `GENMASK(11,6)` 分频字段 0→1 —— 这是 `mtd list`（即
`zx_sfc_probe`）确定会改的寄存器。其余三个的低半字没变，但 `0x10E10038` 的 bit16 在
上半字，这一轮等于没测。

### 3.5 写回原值再 `reset`

用 3.2 抄下的原始值：

```
mw.l 0x10D0002C 0x<原值1>
mw.l 0x10E10038 0x<原值2>
mw.l 0x10E10208 0x<原值3>
md.l 0x10E10038 1
==== S7-RESET ====
reset
```

- **回到 1000 MHz 并正常起 DDR** → 机制定案。修法：在 `zx_wdt_request()` 里、arm
  WDT 之前恢复这些寄存器（或在 probe 时保存原值）。
- **仍 880 MHz 卡死** → 走 3.6。卡死后 `Ctrl-C` 无效，**只能拔电**。

### 3.6 扩展读（仅当 3.4 四项全没变或 3.5 仍卡死时）

重新上电下载启动后：

```
==== S7-TOPCRM ====
md.l 0x10E10000 0x20
mtd list
md.l 0x10E10000 0x20
```

对比 TOPCRM 前 0x80 字节的完整快照。

---

## Step 4：十轮循环（P0-C 的 C-6 验收）

**每轮都断电进入，不靠 `reset`**（问题 6 未修前，`reset` 会卡在 DDR 初始化）。

每轮：
1. 拔电 ≥ 10 s，再上电（有 `bootdelay=5` 就能淡定敲键）。
2. `loady 0x84000000` → YMODEM → `crc32` → `bootm 0x84000000#conf@133`。
3. 确认到 `SK-D840N> `，`echo` 一行证明交互正常。
4. **`mtd list` / `mtd read` 只放在最后一轮**，做完直接拔电，不 `reset`。

第 1、5、10 轮各做一次完整 Step 2.5 + 2.6。

记录表：

| 轮次 | 进入方式 | 进控制台 | `Bytes transferred` | `crc32` 一致 | `Entry Point` | `relocaddr` | `sp start` | 备注 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | 冷启动 | | | | | | | |
| 2 | 冷启动 | | | | | | | |
| … | | | | | | | | |

---

## Step 5：收尾

1. 若做过 Step 1.3：原厂控制台 `setenv bootdelay 0; saveenv` 恢复原值。
2. 断电重启，确认能正常进原厂并启动原厂 Linux。
3. 日志改名 `p0c-run4.log`，与 `build-report.txt`、CI run 编号、镜像 SHA256 一起
   放进 `docs/`（run 4 的已存档为 [`docs/p0c-run4.log`](../docs/p0c-run4.log)）。

---

## 红线（别踩）

- ❌ 不 `saveenv`，除非是 Step 1.3 那一次（只改 `bootdelay`）。
- ❌ 不 `mtd erase` / `mtd write` / 任何 flash 写。
- ❌ 不用 `0x86000000` 作下载地址。
- ❌ `Bytes transferred` 或 `crc32` 对不上就继续——重传。
- ❌ 卡死后反复重试同一命令。拔电、留日志、只改一个条件。
- ❌ 不在同一轮里把 `mtd list` 和 `reset` 混着做（除了 Step 3 这个专门的实验）。
- ❌ 不跑 `zxboot`（那是 P0-D，且现机两槽都是原厂镜像，跑了也只能验读取路径）。

---

## 回填清单

- [x] `ZX279133: started at EL…` 那一行（run 4：**`EL1`**）
- [x] 其后 PSCI 判据行（run 4：**`PSCI v1.0 above us`**）
- [ ] `bdinfo` 的 `relocaddr`、`sp start`、`Top of RAM`
- [ ] `sleep 10` 实测秒数
- [ ] `reset` 打印的 `route …` 与实测延时（1 s 还是 2 s）
- [ ] 实验 D 的寄存器前后两组值
- [ ] 十轮结果（10/10 进控制台？）
- [x] `.config` 已在 artifact 内（`include-hidden-files: true` 已确认）
