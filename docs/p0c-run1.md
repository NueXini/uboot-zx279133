# P0-C 首轮实测（run 1）

- 原始串口日志：`E:/Project/OpenWrt/docs/TTL_UBOOT_SK-D840N.txt`（不在本仓库内）
- 镜像：`u-boot-sk-d840n-ram.itb`，447,488 B（`0x6D400`），
  CRC32 `0x44d32f9f`，
  SHA256 `5780697d5d60fc1d67b97e1be8aab170bfe7cf1181f649688e418377e0049373`
- 版本串：`U-Boot 2026.07-g6ad5965ce79e`（debug 配置，提交 `6ad5965c`）
- 进入方式：原厂控制台 `loady 0x84000000` → `crc32` → `bootm 0x84000000#conf@133`

## 结论

**第二阶段起来了**：`SK-D840N> ` 提示符正常出现，横幅、DRAM、设备模型、
串口全部正确。

```
U-Boot 2026.07-g6ad5965ce79e (Dec 03 2026 - 13:07:40 +0000)
CPU:   ZTE ZX279133 (vendor-initialized second stage)
Model: Skyworth SK-D840N (RAM second stage)
DRAM:  512 MiB
Core:  20 devices, 15 uclasses, devicetree: separate
In:    serial@10d0d000
```

原厂侧交接正常：YMODEM 收到 `0x6d400` 字节，`crc32 ... 8406d3ff ==> 44d32f9f`
与本地一致；`bootm` 接受 FIT，kernel 与 fdt 子镜像 SHA256 校验均 `OK`，
`Load Address` / `Entry Point` 都是 `0x86000000`，`Starting kernel ...` 后跳转成功。

## 已作废的判据

原计划用 `Moving Image from 0x… to 0x…` 是否出现来判定原厂是否启用
`CONFIG_CMD_BOOTI`。**实测未出现，但这个判据本身无效**：该行由
`boot/bootm.c:695` 打印，前提是 `IS_ENABLED(CONFIG_CMD_BOOTI)` 且
`relocated_addr != load`（`boot/bootm.c:694`）；我们的 Image 头
`text_offset=0`，`booti_setup()` 反算落点与原地址相同，所以即使开了 `booti`
也不会打印。这一项对 P0-D 的 `zxboot` 交接假设也不再是前置条件——已验证
原厂 `bootm` 能直接启动 FIT 并跳到 `entry`。

## 问题 1：默认环境导入失败，环境停在「受限」状态

```
Loading Environment from nowhere... ## Error: Environment import failed: errno = 22
OK
...
env_buf [32 bytes] too small for value of "bootcmd"
```

根因已定案（不是"看起来像"的空变量名推测）：`board/zte/sk-d840n/sk-d840n.env`
前两行用 `#` 写注释。`.env` 先过 `cpp -x assembler-with-cpp`，`#` 既不是合法
预处理指令也不会被剥掉，`scripts/env2string.awk:31-44,60-79` 把"没有 `=` 的行"
当成上一个变量的续行，而此时 `var` 还是空串，于是生成 `vars[""]`；`END` 里的
`PROCINFO["sorted_in"]="@ind_str_asc"` 让空名排第一，`CONFIG_EXTRA_ENV_TEXT`
就变成 `"=# SPDX…\0bootm_low=…"`。

`himport_r()` 解析到空变量名 → `lib/hashtable.c:945-950` 的
`__set_errno(EINVAL); return 0`（errno = 22）→ `env/common.c:402-408` 打印错误并
提前 `return`，`GD_FLG_ENV_READY` 不置位。

**连带后果比"丢了 bootcmd"严重得多**：`himport_r()` 是边解析边插入
（`lib/hashtable.c:956-960`），失败点就在 `.env` 的第一条，所以只有
`include/env_default.h` 里那 4 个静态变量进了哈希表
（`bootcmd`/`bootdelay`/`baudrate`/`loadaddr`），`.env` 里 9 个**全部丢失**：
`kernel_addr_r`、`fdt_addr_r`、`bootm_low`、`bootm_size`、`bootm_mapsize`、
`verify`、`bootmenu_0`、`bootmenu_1`。字节数可对账：63+13+16+20 = 112，+1 = 113，
正好等于 `Environment size: 113/126972`。

`env_buf [32 bytes] too small for value of "bootcmd"` 是次生现象：
`GD_FLG_ENV_READY` 未置位 → `env_get()` 走 `env/common.c:232` 的受限分支，用 32 字节的
`gd->env_buf`（`include/asm-generic/global_data.h:156-158`）；`common/autoboot.c:484`
取 `bootcmd`（54 字节）超长 → `env/common.c:287-291` 告警。
`printenv` 仍然"看着正常"是因为它不走 `env_get()`，而是
`hexport_r(&env_htab, …)` 直接 dump 哈希表（`cmd/nvedit.c:73`），表里存的是
malloc 出来的完整字符串。

修复（已提交）：前两行改成 `/* … */`，cpp 会先剥掉。修复后
`CONFIG_EXTRA_ENV_TEXT` 不再以 `=` 开头 → 导入成功 → 9 个变量恢复、两条错误同时消失，
而且 **`setenv log_level 7` 这类运行时调试开关才真正可用**（此前 `ENV_READY`
未置位，`log_level` 取不到）。

全树只有这一个 `.env` 用 `#` 写注释（其它用 `/* */` 或真正的 `#include`/`#ifdef`），
属本板独有回归，不涉及上游。

## 问题 2：原厂 PSCI 已在 EL3 工作，CPU1 已被它拉起来

跳转前原厂打印（这些字符串在我们的树里都搜不到，属于厂商 U-Boot）：

```
CPU0: Set slave cpu addr = 0x00211A8C
SLAVECPU: Cpu = 00000001 online successfully in psci!
init psci ok!!
```

这是 ROADMAP 里「PSCI 策略待定」的实测答案：

- 厂商固件**已经在 EL3 提供 PSCI** 且 CPU1 上线成功，所以不需要
  `CONFIG_ARMV8_PSCI`（那是让 U-Boot 自己在 EL3 装固件，位置已被占）。
- U-Boot 阶段必须保持**单核 DT**：CPU1 正跑在厂商的 PSCI 循环里，若 DT 再声明
  spin-table 会互相打。
- 到 Linux/ZWRT 阶段，DT 写 `psci { compatible = "arm,psci-1.0"; method = "smc"; }`
  并给 CPU 节点 `enable-method = "psci"` 即可复用该固件，多核可用。

## 问题 3：DT 缺 `/soc/bdinfo`，原厂 `ft_board_setup` 写 `vid` 失败

```
Unable to update property /soc/bdinfo:vid_list, err=FDT_ERR_NOTFOUND
```

原厂 `vid` 是 `[5]`，用于 LED/PHY 等板级行为。当前无害，但 P0-D/P2 若需要
`vid` 相关行为，得在第二阶段 DT 里补 `bdinfo` 节点。同处的
`NOTICE: reserving fdt memory region failed (addr=9ff70000 size=90000)` 也是
原厂自己的抱怨（区域顶到 512 MiB 边界），可忽略。

## 顺带确认

- `non secure boot`：安全启动关闭，RAM 阶段可直接加载。
- 原厂 `Relocation Offset is: 17f3c000, fdt_blob: 0x9f6efd40`，全套运行在
  512 MiB 顶部；我们的第二阶段从 `0x86000000` 起，两者不冲突。
- `MMC:` 后面为空（没有 SD 控制器），本阶段无关。
- `mmc` 类出现在 `15 uclasses` 里，确认驱动模型已启用。

## Step 4–6 实测（同一份日志）

`?` / `help` / `printenv` / `dm tree` / `sleep 10` / `bdinfo` / `reset` 全部正常，
提示符无丢字、无 `Illegal`、运行期间无意外重启。

`bdinfo` 补齐 P0-B 仅剩的两个运行期未知数：

| 项 | 值 |
| --- | --- |
| `relocaddr` | `0x87f8f000` |
| `reloc off` | `0x1f8f000`（= 0x87f8f000 - `CONFIG_TEXT_BASE` 0x86000000 ✓） |
| `sp start` / `irq_sp` | `0x86f6df20` |
| `TLB addr` | `0x87ff0000` |
| `fdt_blob` | `0x86f6df30`（`sp start` + 0x10） |
| `boot_params` | `0x80000100` |
| `Early malloc usage` | `3c0 / 4000` |
| DRAM bank 0 | start `0x80000000` size `0x20000000`（512 MiB） |
| `flashsize` | `0`（SFC/NAND 尚未 probe） |

`printenv` 正常输出全部变量，`bootcmd` 55 字符**完整未截断**，
`Environment size: 113/126972 bytes`。即前文的「问题 1」影响面比最初判断的小：
环境最终可用，两条错误报在启动早期（详见问题 1 的正文与实际出处的修正）。

## 问题 4：`reset` 生效，但走的哪条路**没有日志证据**

`reset` 后整链回升：`resetting ...` → `SPI NAND / start read bootloader` →
`U-Boot 2021.01-svn308776` → 自动启动 → `Linux 4.19.136+` 起内核，
且 `SMP: Total of 2 processors activated`。

归因比想象中麻烦（先前"由 PSCI `SYSTEM_RESET` 完成"的判断**作废**）：

- `CONFIG_SYSRESET=y`，而 **`# CONFIG_SYSRESET_PSCI is not set`** ——
  PSCI 那个 sysreset 驱动根本没编进去，不可能是本次路径。
- `CONFIG_SYSRESET=y` 时 `reset_cpu()` 由 `drivers/sysreset/sysreset-uclass.c:115`
  提供，即 `sysreset_walk_halt(SYSRESET_WARM)`；uclass 里 UCLASS_SYSRESET 只有我们自
  己写的 `zx279133_sysreset`（`drivers/sysreset/sysreset_ZX279133.c`，DT
  `compatible = "zte,zx279133-watchdog"`）。**唯一候选就是我们自己的 WDT0 路径。**
- 但 `zx_wdt_probe()` 结尾的 `dev_info(dev, "route %#x:%#x, %d s")`
  （`sysreset_ZX279133.c:233`）在日志里**没有出现**，`dm tree` 里该设备也仍是未 probe；
  同时没有任何 `dev_err`（`missing zte,reset-offset` /
  `watchdog never became ready` / `watchdog reached zero without resetting the SoC` /
  `System reset not supported on this platform`）。
- 结论：**复位确实发生了，但没有任何一行日志能指明它经过哪个代码点。**
  嫌疑最大的是 `zx_wdt_probe()` 里
  `regmap_update_bits(priv->rst, offset, mask, mask)` 打开复位路由、
  或 `zx_wdt_halt()` 时就把 SoC 打掉了，**未证实**。

定案实验（下一轮，约 1 分钟）：`.env` 修好后 `setenv log_level 7`，再 `reset`，
看是否出现 `route 0x0:0x10, 1 s` 或 WDT 的 `dev_dbg`。

含义：P0-C 的验收项"复位能工作"**成立**；但证据缺失的结果是
**看门狗超时复位这条设计路径仍未验证**，P2 的看门狗恢复不能据此认为已具备。


## 问题 6：`reset` 之后原厂引导卡死在 DDR 初始化（run 2 新发现，P0-C 阻塞项）

第二轮日志 `docs/TTL_UBOOT_SK-D840N_2.txt`：`reset` 之后原厂第二阶段起得来，但
`pll init, cpu freq=880 MHz`（冷启动是 `1000 MHz`），`crpm init ok` 之后**再无任何输出**，
`DDR3 8bit 1600 Mbps` 一行从未出现 → 卡死在 DDR 初始化，只能拔电恢复。

run 1 的 `reset` 是正常的（1000 MHz → DDR 起来 → 原厂 Linux 起内核）。两轮唯一的差别是
复位前我们这一侧做过什么：

| 轮次 | 复位前做过的命令 | 复位结果 |
| --- | --- | --- |
| run 1 | `?` / `dm tree` / `bdinfo` / `sleep 10` | 正常，1000 MHz |
| run 2 | `bdinfo` / `sleep 10` / **`mtd list`** | 卡死，880 MHz |

首要嫌疑：`mtd list` 触发 SFC 驱动（`drivers/spi/zx279133_sfc.c:355`）probe，
而 `drivers/clk/clk_zx279133.c:39-52` 的 `zx_clk_set_rate()` 会对 LSP/CRPM 块的
`SFC_CTRL` 写分频（`SFC_DIV_MASK` = `GENMASK(11, 6)`）并打开门控。WDT0 复位看来
**不复位 CRPM/LSP 块**，这些写入被原厂引导继承，它按残留分频算出 `880 MHz`，
再据此配 DDR 时序 → 挂死。**未证实**，判据见下方实验。

含义（对 P0-C / P2 都重要）：

1. 「复位能工作」只在**没有改动 CRPM/LSP**的前提下成立。
2. 做过 NAND/SFC 访问之后，本阶段**不能再 `reset`**，必须断电。
3. P2 的看门狗恢复、P0-D 的 NAND 读写，都要重新审视「复位后状态是否干净」。

判定实验（每步一次上电，约 2 分钟）：

- **A**：冷启动 → `loady`/`crc32`/`bootm` → 只 `bdinfo` → `reset` → 期望正常（复现 run 1）。
- **B**：冷启动 → 同上，但 `reset` 前加 `mtd list` → 期望复现 880 MHz 卡死（证实 mtd 是
  触发条件）。
- **C**：`mtd list` 之后**不 reset，直接拔电** → 上电应正常（证明脏状态不持久，NAND
  只读本身安全）。
- 若 A 也挂：与 mtd 无关，是 warm reset 本身不稳（`mtd list` 只是运气），结论变成
  「本阶段复位后不可靠，十轮循环必须全部断电」。

修复方向（未定，P0-C 之后单独立项）：让 `sysreset` 走能复位 CRPM/LSP 的全片复位；
或在本阶段退出前把 `SFC_CTRL` 恢复成继承值。短期靠「做过 NAND 就断电」兜底。

### 复现（run 3，同镜像）

`docs/TTL_UBOOT_SK-D840N_3.txt`：冷启动正常（`1000 MHz` → `DDR3 size 0x20000000`），
跑完 `?` / `dm tree` / `bdinfo` / `sleep 10` / **`mtd list`** 后 `reset` →
再次 `pll init, cpu freq=880 MHz` + `crpm init ok` 后卡死。

累计：**带 `mtd` 2/2 卡死，不带 `mtd` 1/1 正常** → 确定是 `mtd`/SFC 访问与复位
的交互，不是偶发、不是 TTL。

### 寄存器证据（下一步实验，一次上电够）

`mtd list` 期间被我们写过的寄存器（地址均来自 DTS）：

- `0x10D0002C` = LSP0 syscon + 0x2c = `SFC_CTRL`（分频 `GENMASK(11,6)`、门控 bit0/bit1、
  reset bit4、chipselect bit29）—— `drivers/clk/clk_zx279133.c:39-52`、`:60-73`
- `0x10E10038` = TOPCRM + 0x38，bit16 —— `zx_clk_enable()` 里的 wclk 门控；
  **TOPCRM 正是 PLL/时钟管理器**，00 与 880 的偏差最可疑就是这里
- `0x10E10208` mask `0x10` —— WDT0 复位路由（`zx_wdt_probe()`）
- `0x14F00034` —— LSP1 时钟门控 bit0/bit1（`ZX_WDT_CLK_CTRL`）

实验：`mtd list` 前后各 `md.w` 这四个地址，比出哪一位变；再把变了的寄存器
`mw.w` 写回原值后 `reset`。若正常启动，机制定案且有了变通方案
（`sysreset` 在 arm WDT 前恢复这些寄存器，或干脆不写 TOPCRM bit16）。

### 同一轮拿到的正面结果

- 新镜像（含 `.env` 修复）：`447,376` B = `0x6D390`，CRC32 `0x751793ed`，
  kernel 子镜像 `438,400` B，Data Start `0x840000f0`。比旧镜像小 112 B ——
  正好是那个空名条目 `=# SPDX …` 的长度，与修复吻合。
- 启动日志里 **`## Error: Environment import failed` 已消失**（问题 1 修复生效），
  但仍只显示 `Loading Environment from nowhere... OK`；`printenv` 还没在本阶段跑过，
  **12 变量 / ~310 B 尚未验收**。
- `mtd list` 在**我们自己的阶段**里成功列出全部 15 个分区：block size `0x20000`、
  min I/O `0x800`、OOB 128、ECC 8bit/512B step、flip threshold 6、总容量
  `0x10000000`（256 MiB）。P0-D 的第一道门（第二阶段能否读 NAND）**已过**。


## 问题 5：约 400 MiB DRAM 被 lmb 标成 `no-overwrite`，P0-D 需先解决

```
lmb_dump_all:
 memory.count = 0x1
 memory[0]      [0x80000000-0x9fffffff], 0x20000000 bytes, flags: none
 reserved.count = 0x1
 reserved[0]    [0x85f6df20-0x9fffffff], 0x1a0920e0 bytes, flags: no-overwrite
```

矛盾点：DRAM 是 0x80000000–0x9FFFFFFF（512 MiB），但 U-Boot 把 `ram_top`
当成 **0x88000000**（`relocaddr` 0x87f8f000 = 0x88000000 − U-Boot 体积），
并把这以上的 0x1a0920e0 字节全标了 `no-overwrite`。保留区起点
0x85f6df20 与 `sp start` 0x86f6df20 相差正好 `0x1000000`
（= `CONFIG_SYS_MALLOC_LEN`）。

影响：P0-D 要把 ZWRT kernel 载到低地址（原厂就是 `Load Address /
Entry Point = 0x80080000`）时，这段残留保留区可能让 `bootm`/`booti`/`nand read`
报 LMB 重叠而拒绝加载。根因与最小修复待查（已派代码调查）。

### 根因（已定案）

**`ram_top = 0x88000000` 是本树故意写死的，不是配置错误**：

```c
/* arch/arm/mach-zx279133/init.c:13-14 */
/* Only the lower 128 MiB is used by U-Boot; leave vendor DMA/EL3 RAM alone. */
#define ZX279133_UBOOT_RAM_SIZE SZ_128M
/* init.c:48-51 */
phys_addr_t board_get_usable_ram_top(phys_size_t total_size)
{
	return CFG_SYS_SDRAM_BASE + ZX279133_UBOOT_RAM_SIZE;
}
```

调用点 `common/board_f.c:355`；同一文件 `init.c:24-27` 的 MMU 映射窗口也只有 128 MiB。
DTS `/memory` 是 512 MiB，没问题；`dram_init()` 也是 `SZ_512M`（所以 `bdinfo` 的
DRAM bank 显示 512 MiB）。逐字节对账：`0x88000000` − 64 KiB 页表
(`arch/arm/lib/cache.c:141-153`) − `gd->mon_len` `0x60390` 向下 4 KiB 对齐
= `0x87F8F000` ✅。

`reserved[0]` 是**两段 `no-overwrite` 相邻合并**的结果：

| 段 | 范围 | 来源 |
| --- | --- | --- |
| U-Boot 自身 | `[0x85f6df20, 0x88000000)` | `lib/lmb.c:542`：`rsv_start = gd->start_addr_sp - CONFIG_STACK_SIZE` |
| `ram_top` 以上 | `[0x88000000, 0xA0000000)` | `lib/lmb.c:645` + `arch/arm/mach-zx279133/Kconfig:19` 的 `select LMB_LIMIT_DMA_BELOW_RAM_TOP` |

两段起点差 `0x1000000` 是 **`CONFIG_STACK_SIZE` 默认值**（`Kconfig:641-646`），
与 `CONFIG_SYS_MALLOC_LEN` 同值纯属巧合——malloc 实际预留
`TOTAL_MALLOC_LEN = 0x101F000`（`include/env_internal.h:66-75`：
`CONFIG_SYS_MALLOC_LEN + CONFIG_ENV_SIZE(0x1f000)`，这也解释了 `printenv` 里的
`126972`）。两段长度相加 `0x20920E0 + 0x18000000 = 0x1A0920E0` ✅ 与实测一致。

**可用窗口只有 `[0x80000000, 0x85F6DF20)` ≈ 95.43 MiB**，`0x88000000` 是硬墙。

对 P0-D 的结论：

- `booti 0x80080000` / `bootm` **不会被 LMB 挡住**：`arch/arm/lib/image.c:69-74`
  两条分支都算出落点 `0x80080000`（与原厂 `Load/Entry` 一致），只要镜像尾端
  < `0x85F6DF20`；`bootm` 分配上限 `CONFIG_SYS_BOOTM_LEN=0x3e00000`（62 MiB）
  也在窗口内。
- `mtd read` **完全不查 LMB**（`cmd/mtd.c`、`drivers/mtd/*` 无 `lmb` 引用），
  不会报 LMB 错；真正的风险是：**MMU 只映射到 `0x88000000`**，
  `mtd read 0x88000000 …` 会 translation fault 挂死；以及 `0x85F6DF20` 以上躺着
  bd/gd/fdt/malloc/U-Boot 自身，raw read 没有任何保护。
- 本 defconfig **没有 `CONFIG_CMD_NAND`**（`CONFIG_CMD_MTD=y`，所以用 `mtd read`；
  `nand read` 命令不存在）。
- ⚠️ 同一上电周期内**第二次**对同一地址 `booti`/`bootm` 会失败：LMB 的 used 表在失败后
  不回收（只有 `boot/image-fdt.c:700` 会 `lmb_free` fdt），会报
  `Unable to allocate memory … for loading OS`。这与 `reserved[0]` 无关，是 kernel
  os 区残留。
- 不建议为多拿 384 MiB 去删 `MACH_LU445182` 的 `select LMB_LIMIT_DMA_BELOW_RAM_TOP`：
  必须同时改 `init.c:14` 的 `ZX279133_UBOOT_RAM_SIZE` 与 `init.c:24-27` 的 MMU 窗口，
  并避开 DTS 的 `reserved-memory`（`vendor-secure@91000000` 32 MiB、`0x9ff70000`），
  否则 `bootm` 会把 ramdisk/FDT 分配到不可访问内存后面挂死。


## 原厂启动链的对照数据（P0-D / P2 的直接输入）

同一份日志里 reset 之后跑了完整一轮原厂启动，等价于白拿一份寄存器与布局现场：

原厂 FIT（`## Loading ... from FIT Image at 88000000`，注意 FIT 本身在 0x88000000）：

| 子镜像 | 压缩 | Data Start | Data Size | Load Address | 最终落点 |
| --- | --- | --- | --- | --- | --- |
| kernel | gzip | `0x880000f4` | 4,816,371 | `0x80080000` | `0x80080000`（Entry 相同） |
| ramdisk | lzma | `0x884a4120` | 14,657,198 | `0x0` | `0x9e201000`–`0x9effb6ae` |
| fdt | 无 | `0x88497fc4` | 49,307 | `0x82000000` | `0x9f6de000` |

NAND 与分区：

- `spi_nand` READ ID `c8-92-c8`，256 MiB，block 128 KiB，page 2048，OOB 64，
  `Creating 15 MTD partitions`。
- `kernel0 @ 0x200000`，19,527,680 B（`BootImageNum=0x00000000,0`，即 A 槽）。
- 原厂 `boot` 分区 1,572,864 B（768 页）。
- **原厂每次启动都写一次 NAND**：`Saving Environment to NAND ...
  Erasing at 0x1c0000 ... Writing to NAND ... OK`。env 块在 0x1c0000 附近，
  启动过程反复擦写；我们做 zxboot 的 env/恢复策略时要避免抢这块，
  并注意它本身就在磨损。
- 原厂 kernel cmdline：`console=ttyAMA0,115200n8 rdinit=/sbin/init ...
  regioncode=0x0`，保留内存 `zx_resv_mem: base 0x80b23000 size 0x3245000`
  （约 50 MiB，即 `pon_rsvmem`），`Memory: 405172K/524288K available`。

## PSCI 结论已坐实

```
psci: probing for conduit method from DT.
psci: PSCIv1.0 detected in firmware.
psci: Using standard PSCI v0.2 function IDs
psci: SMC Calling Convention v1.0
psci: Trusted OS migration not required
CPU ON: Target cpu = 00000001 entry = 0x8072A1E0
CPU1: Jump to linux kernel entry = 0x8072A1E0
CPU1: Booted secondary processor 0x0000000001
smp: Brought up 1 node, 2 CPUs
CPU: All CPU(s) started at EL1
```

EL3 固件提供 PSCI v1.0，`SMC` conduit，`enable-method` 走 `psci`，
全部 CPU 在 EL1。所以：U-Boot 阶段**保持单核 DT**、不启用 `CONFIG_ARMV8_PSCI`；
ZWRT 阶段 DT 写 `psci { method = "smc"; }` + CPU 节点 `enable-method = "psci"`
就能拿到 2 核。

## 待做

- [x] Step 4–6：`?` / `dm tree` / `bdinfo` / `sleep 10` / `mtd list`
- [ ] `printenv`：确认 12 个变量、`Environment size` ~310 B（run 2 漏做）
- [ ] 问题 6 的判定实验 A / B / C，定 `reset` 卡死是否由 NAND 访问引起
- [ ] `setenv log_level 7` 后再 `reset` 一次，补问题 4 的日志证据
- [ ] 十轮循环（**全部断电进入**，NAND 访问只放最后一轮）
- [ ] 回填 `README.sk-d840n.md`、`ROADMAP.sk-d840n.md`
