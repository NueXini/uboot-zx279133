# SK-D840N / ZX279133 P3 完整首级替换准入评估

**状态：只读取证完成，结论 NO-GO（不具备准入条件）。**
关联 issue：[NueXini/uboot-zx279133#6](https://github.com/NueXini/uboot-zx279133/issues/6)；
路线图 [ROADMAP P3](../ROADMAP.sk-d840n.md#p3完整首级替换的准入条件)。

**红线（本阶段全程未触碰）**：不写 `boot` 分区、不 `mtd erase/write`、不 `saveenv`；
本轮只读备份文件与既有串口日志，未对板子执行任何写入操作。

当前稳定方案保持不变：**原厂 U-Boot 引导 + RAM 二级自研 U-Boot + `kernel1` ZWRT 7.3.8**
（见 [P2-B 结果](sk-d840n-p2b-results.md)）。

---

## 0. 方法与证据边界

- 证据来源只有三类：`stock-backup/`、`stock-backup2/`、`.tmp/p2b/live-bak/` 的原厂分区备份；
  `uboot-zx279133` 源码与配置；既有串口日志（`docs/SK-D840N/Full_TTL_Log.txt`、
  `docs/SK-D840N/sk-d840n-p0a-capture.md`、`sk-d840n-psci-strategy.md`、
  `.tmp/p2b/sysupgrade.out`）。
- 本机没有 aarch64 反汇编器（不安装本地编译/分析工具），二进制取证只做到
  **头字段 + 字符串 + 引用扫描**（`.tmp/spl_xrefs.txt`、`.tmp/p3_analysis.txt`）。
  需要反汇编才能定的项一律标为「未知」并写明取证方法。
- 确认程度三档：**已确认**（有可复核的文件/日志证据）、**推测**（有间接证据但不构成证明）、
  **未知**（无证据，不得据以决策）。

---

## 1. 任务 0：P0-C 收尾（十轮冷启动）

| 项 | 状态 | 说明 |
| --- | --- | --- |
| C-1–C-5（进控制台、串口稳定、重定位、计时、`reset` 走 WDT0） | 已确认 | [P0-C 手册](sk-d840n-p0c-bringup.md)；`reset` 的 WDT0 路径已由 P2-B 恢复验证实测（`reset route 0x0:0x10, 1 s` → `reset through WDT0 (wdt)` → 原厂冷启动） |
| C-6 十轮冷启动循环 | **未执行** | 本轮未连接板子做任何操作；样本数仍为 0/10 |

**结论**：任务 0 未闭合，但按 issue 约定它是「低风险可先做」，不是 P3 准入的前置；
本项保持为下一轮可选项（见 §6）。

---

## 2. 原厂首级镜像与 BootROM 规则

### 2.1 `boot` 分区镜像（已确认）

| 项 | 值 | 证据 |
| --- | --- | --- |
| 分区大小 | 2 MiB（`0x200000`） | `stock-backup/mtd1-boot.bin`、`stock-backup2/boot.bin` |
| `stock-backup/mtd1-boot.bin` sha256 | `f20d848dbaf9384c3a4b67765b6be5b3c04f70a0c279b2ce885faf4219f9f2cb` | 本轮 `sha256sum` |
| `stock-backup2/boot.bin` sha256 | `8c8b2b642070b066f7af1ac078e7af4fcc2d7f6411589c26ebda31f0bb72f34a` | 本轮 `sha256sum` |
| 两份备份的 SPL 段 | 逐字节一致（`cmp` 头部与 `0x800–0x9c6a`） | 逐字节比对；差异只在第二阶段 U-Boot/DTB/env 版本内容 |
| 实机在用的 `boot`（写前） | `8c8b2b64…`（与 `stock-backup2/boot.bin` 相同批次） | `.tmp/p2b/live-bak/boot.bin`、[P2-B 结果](sk-d840n-p2b-results.md) |
| 实机在用的 `boot`（P2-B 后） | `72a84d9bd0e92d1f8d6f0eb82ab8b63937a9c6235aa391056eaf5dd5f7c79192`，**仅 env 扇区**（`0x180000–0x1e0000`）被原厂 U-Boot 自身 saveenv 重写；引导本体 `68fe3852088b9f12f29034b8a2f07c05394b3e8ad25c9962b1863fe8ab9372f0`、尾部 `b5a41c3758763bbec72769fab4a2533bf2db0b6312d93d25a695f9e4b9e02260` 未变 | 同上 |

分区内部布局（已确认）：

| 区间 | 内容 |
| --- | --- |
| `0x0–0x800` | 首级（SPL）头 |
| `0x800–0x9c6a` | 首级明文 ARM64 代码（最大非零字节 `0x9c6a`），无 ELF/压缩/加密封装 |
| `0xa000–0x20000` | 全零填充 |
| `0x20000–0xc52a8` | 第二阶段镜像（原厂 U-Boot 本体，含 `u-boot.dtb` gzip 成员 @`0xc52a8`） |
| `0x180000–0x1e0000` | 原厂环境变量（3 个 128 KiB 擦除块，环境大小 790/131068） |
| `0x1e0000–0x200000` | 未使用（`0xff`） |

### 2.2 首级头字段（已确认的字节 / 推测的语义）

| 偏移 | 原始值 | 确认程度 | 说明 |
| --- | --- | --- | --- |
| `0x0` | `00 02 00 14` | 已确认字节 / 推测语义 | 推测为 AArch64 `B +0x800`（小端 `0x14000200`），即首指令跳 `0x800` |
| `0x10` | ASCII `133s` | 已确认字节 / 未知语义 | 型号/平台标识，BootROM 可能据此选镜像类型 |
| `0x14` | u32 `0xa000` | 已确认字节 / 推测语义 | 首级镜像长度（与 `0x0–0xa000` 段对齐） |
| `0x80` | `0001ZXIC..` | 已确认字节 / 未知语义 | 平台/厂商 ID 段 |
| `0x90` | `BOOTROM` | 已确认字节 | 字面量 |
| `0xa0` | `RSA2048` | 已确认字节 | 字面量，是否代表**强制**校验未知 |
| `0xac` | u32 `4` | 已确认字节 / 未知语义 | 可能为头版本或段数 |
| `0xb0` | u32 `0x9480` | 已确认字节 / 推测语义 | `0xb0+0x800=0x9c80`，与首级代码末尾 `0x9c6a` 对齐，推测为代码长度 |
| `0x2d4` | 32 字节 `9f38306c...8f43` = SHA-256(载荷 `0x800` 起 `0xb0`=`0x9480` B) 小端 u32 字（§5.14 已复算一致） | 已确认（§5.14） |

### 2.3 首级内字符串（已确认）

`enter bootloader...`、`pll init, cpu freq=%d MHz`、`crpm init ok`、`DDR3 %dbit %d Mbps`、
`DDR3 size 0x%x=%dMiB`、`ddr init ok`、`non secure boot`、`Trigger debug mode !`、`ZXICVID`、
`xmodem receive at 0x87fe0000`、`Boot at 0x88000000`、`BTL# `、
`REC: pls x-Modem send uboot.bin. Save addr:`、`x [addr]` / `b <n|o|s|u>` / `r addr [size]` /
`w addr data` / `g addr`、`HASH timeout` / `RSA timeout` / `AES timeout`、`verify OK!`、
`secure uboot `、`chip id err! id =0x%x should be 0x%x`、`backup header!!`、`Jump`。

### 2.4 结论

| 准入问题 | 结论 | 等级 |
| --- | --- | --- |
| 首级镜像结构（magic / 头长度 / 载荷偏移 / 总长度） | 头 `0x0–0x800`，载荷 `0x800` 起明文 ARM64，总长 `0xa000`；第二阶段从 `0x20000` 起 | **已确认** |
| 校验/哈希字段算法与覆盖范围 | **`0x2d4` 32 B = SHA-256(载荷 `0x800` 起 `0xb0`=`0x9480` B) 每 4 B 按小端字反转**（§5.14 已离线复算一致）；头 `0x100..0x2d4` 全 0（无 RSA 签名数据，仅 `0xa0` 字符串 `RSA2048`） | **已确认** |
| BootROM 加载地址 / 入口地址 | 首级加载到 SRAM `0x200000`（`md 0x204010` 与文件 `0x4010` 逐字节一致，§5.10/§5.11），入口 `0x200800`（首字 `B +0x800`） | **已确认（实机只读）** |
| 可接受的镜像类型 | 只观察到本机这一种头；`133s` / `0001ZXIC..` 是否被 BootROM 解析未知 | **推测/未知** |
| 安全启动 / 签名强制 / 防回滚 / 加密 | 实机启动日志明确打印 `non secure boot`；首级与第二阶段主体均为明文，无 ELF/压缩/加密；全盘 256 MiB 搜不到 `NOTICE: BL31` / `BL31: v`。但 SPL 内存在 `secure uboot`、`verify OK!`、`RSA/AES/HASH timeout` 分支，**无法凭静态字符串证明 BootROM 不强制签名** | **推测**（本机可能为 non-secure 变体） |
| NAND 逻辑偏移映射（坏块 / OOB / ECC 对首级读取的影响） | **已确认（§5.12）**：SPL 按 2048 B 页 / 64 页块顺序读裸页；坏块 = 页 0/页 1 的 spare 首字节（列 `0x800`）≠ `0xff`，命中则跳整块（`+0x40` 页），逻辑数据按好块连续排列；SPL 不检查 ECC 状态寄存器。本机 `ef-aa-22`（Winbond 256 MiB）与 `mtd0-whole.bin`（256 MiB 纯数据）一致，无坏块样本 | **已确认** |

---

## 3. DDR / 时钟 / 复位与启动初始化

### 3.1 原机启动顺序（已确认，`Full_TTL_Log.txt` 第 1–41 行）

```text
SPI NAND
start read bootloader
non secure boot
Jump
enter bootloader...
pll init, cpu freq=1000 MHz
crpm init ok
DDR3 8bit 1600 Mbps
DDR3 size 0x20000000=512MiB
ddr init ok
U-Boot 2021.01-svn308776 ...
（其后自报 el=3）
```

### 3.2 初始化分工（已确认）

| 阶段 | 由谁完成 | 证据 |
| --- | --- | --- |
| SPI NAND 读取 | 首级（原厂 SPL） | 日志 `SPI NAND` / `start read bootloader` |
| PLL / CPU 1000 MHz | 首级 | 日志 `pll init, cpu freq=1000 MHz`（字符串在首级 `0x9af1` 附近，xref `0x942c`） |
| CRPM / 电源 | 首级 | 日志 `crpm init ok` |
| DDR3 8bit 1600 Mbps / 512 MiB 训练 | 首级 | 日志 `DDR3 %dbit %d Mbps` / `DDR3 size …=512MiB` / `ddr init ok`（xref `0x93a0`） |
| EL3 运行时 + PSCI v1.0 + CPU1 释放 | 原厂第二阶段 U-Boot 自身（`el=3`） | [PSCI 策略](sk-d840n-psci-strategy.md)：`CPU0: Set slave cpu addr = 0x00211A8C` / `SLAVECPU: Cpu = 00000001 online successfully in psci!` / `init psci ok!!`（字符串 `0x8c67c` / `0x9331b`） |
| 我们的自研 U-Boot | 只做内存阶段：`dram_init`/`arch_cpu_init`/cache/MMU，跑在 **EL1** | `arch/arm/mach-zx279133/init.c:2` 注释「Second stage: vendor firmware owns DDR training, PLLs and PSCI.」 |

### 3.3 替换首级后自研镜像需要补齐的最小集合

| 类别 | 条目 | 说明 |
| --- | --- | --- |
| 可直接复用 | MMU/缓存设置、`dram_init`、串口、`mach-zx279133` 驱动框架、`SYSRESET_ZX279133`（WDT0 超时复位，已实测） | 现有代码，见 `arch/arm/mach-zx279133/init.c`、`drivers/sysreset/sysreset_zx279133.c` |
| 需移植 | PLL/CPU 频率设置、CRPM 初始化、SPI/SFC 控制器初始化与 NAND 读取（读第二阶段/内核）、时钟与复位释放 | 目前全部由原厂 SPL 完成，本树无对应代码；寄存器序列需从首级反汇编取证 |
| 完全缺失 | DDR3 控制器初始化与训练（8bit 1600 Mbps / 512 MiB）、EL3 运行时与 PSCI 提供、CPU1 释放（`SLAVECPU` 路径）、`psci_cpu_on_64()` / `psci_system_reset()` 平台实现 | 本树 `CONFIG_ARMV8_PSCI`、`CONFIG_SYSRESET_PSCI` 均未开；`arch/arm/cpu/armv8/psci.S` 的 weak 默认返回 `ARM_PSCI_RET_NI` |

### 3.4 链接地址 / 入口 / 重定位 / BSS 与 BootROM 规则的匹配（结论：不匹配，不可直接外推）

- 自研镜像现状：`CONFIG_TEXT_BASE=0x86000000`、`CONFIG_POSITION_INDEPENDENT=y`、
  `CONFIG_SYS_LOAD_ADDR=0x84000000`（`configs/zx279133_sk-d840n_defconfig:4,9,14`），
  `arch/arm/mach-zx279133/init.c:14` 的 `ZX279133_UBOOT_RAM_SIZE SZ_128M` 把可用内存限在
  低 128 MiB（lmb 实际只放行低 95 MiB，`[0x80000000,0x85F6DF20)`，见 ROADMAP P0-C 行）。
- 这些参数都是为「**已被原厂 SPL 初始化完 DDR、由原厂 U-Boot 当 kernel 跳入**」这一条
  路径设计的。首级替换后 DDR 未初始化、入口级别为 EL3、栈/BSS/重定位窗口都还没被
  任何人建立，**当前配置不能直接用作首级镜像**。
- 首级必须自带：DDR 训练后的可用内存窗口、自己的栈与 BSS 清零、重定位目标、
  以及 `0x0`/`0x800` 入口与头字段（`133s`、长度 `0xa000`、`0x2d4` 摘要）的一致写法。
  **未知**：BootROM 是否要求镜像严格 `0xa000` 长；摘要算法已确认（§5.14）。

---

## 4. EL3 / PSCI / SMP

| 问题 | 结论 | 等级 |
| --- | --- | --- |
| 首级替换后进入级别 | 预期 **EL3**（原厂首级在 EL3 初始化后交棒；替换首级后无人提供 monitor） | **推测**（无首级自研镜像实测，不能冒险刷 `boot` 验证） |
| 当前 RAM 链式路径实测级别 | **EL1**，且原厂 EL3 monitor 在下方服务：`ZX279133: started at EL1` → `probing PSCI_VERSION via SMC` → `PSCI v1.0 above us`（run 4，2026-12-04） | **已确认** |
| PSCI 提供者 | 原厂第二阶段 U-Boot 自身（`el=3`），非独立 ATF/BL31；全盘无 BL31 | **已确认** |
| 替换后谁提供 PSCI | 只能自研：`CONFIG_ARMV8_PSCI` 或自研 EL3 处理器；无 monitor 时现有 `ft_board_setup()` 会把 Linux DT 降为单核（删 `/psci`、`cpu@1` 置 `disabled`） | **已确认**（降级行为）/ **未知**（EL3 实现） |
| CPU1 释放路径 | 原厂 PSCI `CPU_ON` 代码在第二阶段 `0x8806b138–0x8806c0e0`：入口寄存器 `0x204000 + 8*cpu` 写 SRAM 跳板 `0x00211A8C`，per-cpu 表在 `0x8806c058`（步长 `0x220`），`sev` 释放；**跳板 `0x00211A8C` 内容与逐寄存器细节未取证** | 部分已确认（见 §5.7）/ **未知**（跳板） |
| `psci_system_reset()` | 预期复用 WDT0 超时常量（与 `SYSRESET_ZX279133` 同源），未在 EL3 路径验证 | **推测** |
| Linux DT / PSCI / 双核 / reset 的预期行为 | EL3 无 monitor 时：单核可用、`reset` 走 WDT0、Linux 无 PSCI 报错（现有降级路径已就绪）；**以上仅在 EL1 路径实测过，EL3 路径未实测** | **推测** |

未决：`ARMV8_PSCI` 与现有 `ft_board_setup()` 降级策略的一致性需要在实现时复核
（`CONFIG_ARMV8_PSCI` 打开后 PSCI 提供者变为我们自己，`/psci` 不应再被剥）。

---

## 5. 独立恢复路径与 go/no-go

### 5.1 恢复手段盘点

| 手段 | 状态 | 证据 / 缺什么 |
| --- | --- | --- |
| 原厂 `=>` 控制台（`bootdelay` 打断） | **已实测可用** | P2-B 恢复入口验证：`printenv` 正常，可 TFTP 加载 debug RAM FIT 并 `bootm` 进二级 `SK-D840N>` |
| 二级 U-Boot `httpd` / `zxrescue` 通道 | **已实测可用** | [P2-A/P0-D 结果](sk-d840n-p2a-p0d-results.md)、`.tmp/p2a/` 日志 |
| 完整分区回写（15 个文件 + `SHA256SUMS`） | **备份已就绪，回写未演练** | `stock-backup/`、`stock-backup2/`、`.tmp/p2b/live-bak/`（421 MiB，实机批次） |
| 首级内 `BTL#` / XMODEM（`0x87fe0000`）恢复 | **已定位入口，未实测** | §5.7：触发由 strap `0x10e10170 & 3` 决定（非 GPIO/WPS），`0 → 0x2ea0`（非安全），自动 `x 0x87fe0000` + `xmodem receive at 0x87fe0000` 再 `blr 0x88000000`；安全分支进 `0x2f18` 的 `BTL# ` 命令行。能否在不拆机下独立恢复 `boot` 仍未实测 |
| BootROM 串口/下载恢复模式 | **未知** | 未找到触发方式，无文档 |
| SPI 编程器 / 烧录夹 | **未知（本机无设备）** | 需要硬件，未验证 |

⚠️ 关键点：现有两条「已实测可用」的恢复入口（原厂 `=>`、二级 `httpd`）**都依赖 `boot` 分区里的原厂代码本身**。
一旦 `boot` 被写坏，它们同时失效，剩下的只有未实测的 `BTL#`/XMODEM、BootROM 恢复或拆机烧录。

### 5.2 恢复演练方案（先不刷 `boot`）

1. 备份完整性校验：对 `.tmp/p2b/live-bak/` 15 个文件重算 sha256 并与 `SHA256SUMS` 对齐（本轮已确认存在，重算留作演练第一步）。
2. 全分区回写路径：在 RAM Linux（initramfs）里用 `mtd`/`dd` 按分区偏移回写 `boot`（`mtd0`），回写后立刻校验分区哈希等于写前值。
3. 恢复后验收判据：原厂 `=>` 可进、`printenv` 输出与写前一致（`bootcmd=zxboot`、`bootdelay=1`、`mtdparts` 15 项）、重启后 `zxboot` 自动落到 `kernel1` 启动 ZWRT、`mtd0` 哈希稳定。
4. 只有在 1–3 全部通过且**另有不依赖 `boot` 的恢复手段实测可用**之后，才允许讨论首级写入实验。

### 5.3 go/no-go 证据表

| 准入问题 | 结论 | 等级 |
| --- | --- | --- |
| BootROM 接受什么首级镜像 | 头布局/加载地址/入口/摘要算法均已确认（§5.10/§5.14）；BootROM 是否额外要求长度严格 `0xa000` 或其它字段约束仍不可见 | 大部分已确认 / 校验细节待实测 |
| 自研镜像缺哪些初始化 | 缺 PLL/CRPM、DDR3 训练、SPI/SFC、EL3/PSCI、CPU1 释放（§3.3） | 已确认（缺口清单） |
| 替换后 EL3/PSCI/SMP 如何工作 | 预期 EL3 + 自研 PSCI；PSCI/EL3 blob 已离线还原（§5.11：`0x211a8c` = blob+`0x1a8c`，CPU1 热启动 1–8 步），blob 由第二阶段 `0x88000c40` 在 `bootm` 前拷到 SRAM `0x210000` | **已确认（只读还原）** |
| 变砖后如何恢复 | 现有恢复入口全部依赖 `boot` 内原厂代码；独立恢复手段未实测 | 未知（致命） |

**结论：NO-GO。** 在独立恢复路径实测、BootROM 规则取证和 DDR/EL3/PSCI 补齐之前，
不进行任何 `boot` 分区写实验，保持当前稳定方案。

### 5.4 风险清单

1. **砖机风险最高**：`boot` 写坏后两条已实测恢复入口同时失效，无已验证的替代路径。
2. ~~首级摘要算法未知~~ → **已确认（§5.14）**：`0x2d4` = payload SHA-256（小端字）；残留：BootROM 是否额外校验长度/字段不可见。
3. DDR PHY 训练序列已整理（§5.13：`0x7c60` 五阶段）与配置表 `0x9bc4`；训练参数全部内嵌于 SPL（无 NAND 参数区路径）。
4. ~~`SLAVECPU` 跳板 `0x211A8C` 内容未知~~ → **已关闭**：`0x211a8c` = 第二阶段内嵌 EL3/PSCI blob +`0x1a8c`，CPU1 热启动入口已离线还原（§5.11）。
5. ~~只读分区/坏块处理未取证~~ → **已关闭**：NAND 读取与坏块跳过已从 SPL 反汇编还原（§5.12，2048 B 页 / 128 KiB 块、spare 首字节判坏、跳块）。

### 5.5 后续最小实验步骤与停止条件

1. **（低风险，可先做）** P0-C 十轮冷启动循环（§6）。
2. **（离线，零风险，已接入 CI，结论见 §5.7）** GitHub Actions `Build ZX279133 U-Boot` 的 `forensics` job
   用 `aarch64-linux-gnu-objdump -D -b binary -m aarch64` 反汇编
   `docs/SK-D840N/stock-backup/mtd1-boot.bin` 的 `0x800–0x9c6a`，产出报告不入库（见 §5.6）：
   - `133s` / `0x2d4` 摘要字段的读取与比较代码（校验规则）；
   - PLL/CRPM/DDR3 初始化的寄存器写入序列与参数来源；
   - `SLAVECPU`（`0x8c67c` 附近）→ CPU1 释放的 TOPCRM 寄存器序列；
   - `BTL#` / XMODEM 分支的触发条件（是否读 GPIO/WPS 键）。
3. **（不写 `boot`）** 实测独立恢复手段：验证 `BTL#`/XMODEM 是否可触发、SPI 编程器是否可得。
4. 以上三项有结论后重评 go/no-go；任何首级写入实验必须另行批准。

**停止条件**：出现任一情况即停手并记录——恢复路径无法在不写 `boot` 的前提下验证；
BootROM 规则仍无法确认；DDR 训练参数来源无法确定。

### 5.6 离线反汇编取证（CI 已接入）

- 镜像入库：`docs/SK-D840N/stock-backup/mtd1-boot.bin`（2 MiB，sha256
  `f20d848dbaf9384c3a4b67765b6be5b3c04f70a0c279b2ce885faf4219f9f2cb`；`.gitignore` 为它加了
  `*.bin` 例外）。
- 取证脚本：`scripts/boot-forensics.py`（只读；校验 sha256 → 反汇编 `0x800–0x9c6a` →
  输出头字段 hexdump、`0x2d4` 摘要立即数引用、23 个 marker 字符串的 `adrp`+`add/ldr`
  引用上下文）。地址等于文件偏移，依据是首字 `B +0x800`（`0x14000200`）与载荷起点 `0x800`。
- CI：`.github/workflows/build.yml` 的 `forensics` job（每次 push/PR/dispatch 跑，约 1 分钟），
  产物 artifact `sk-d840n-boot-forensics`：`forensics-report.txt` + `mtd1-boot-disasm.txt`；
  报告前 60 行同时写入该 job 的 step summary。**产物不入库**。
- 本地复现（需 `aarch64-linux-gnu-objdump`）：`python3 scripts/boot-forensics.py`（默认读
  `docs/SK-D840N/stock-backup/mtd1-boot.bin`，输出 `forensics-report.txt`、`mtd1-boot-disasm.txt`）。
- 取证结论见 §5.7（run `52051150457`，commit `bb55ed9f`，`forensics` job success）。

### 5.7 离线反汇编取证结果（run `52051150457` / commit `bb55ed9f`）

- 产物：`mtd1-boot-disasm.txt` 167363 行 / 166543 条指令；`forensics-report.txt` 2149 行（均不入库，本地 `.tmp/forensics/`）。

**首级头与入口**
- `0x0` = `0x14000200`（`B +0x800`）；`0x10` `"133s"`；`0x14` `0xa000`；`0xb0` `0x9480`（SPL 载荷长，`0x800+0x9480=0x9c80`）；`0x2d4..0x2f4` = `9f38306c530e6e4b685a0e85a763bce9ca32cb6724e6e96912a95697c8e68f43`。
- `0x800`：`b 0x804`；`adr x0,0x1000` 按 `currentel` 设 `VBAR_EL3/2/1`；PMU `pmcr_el0`；清零 BSS `0x1788..0x1790`；`mrs mpidr_el1` → `bl 0x8a8`（cpu 索引）→ `bl 0x17a8` → `bl 0x8e0` → `bl 0x1858` → `ret`。
- `0x1858` 读 `0x10e10170 & 3` 分派（BootROM strap）：`0` → `0x2ea0` 调试/XMODEM；`1` → `0x2aec` + `0x242c`；`3` → `0x2aec` + `0x1f54`；`2` → 打印 `bootloader err!!!` + `Trigger debug mode !` 后 `0x2ea0`。

**0x2d4 摘要与安全启动**
- SPL 代码**不读** `0x2d4`。唯一读取者是第二阶段 `0x880446c0`（调用点 `0x8803e3dc`、`0x88042be0`）：把 `头+0x2d4` 的 32 字节复制到 `0x880af008`，与计算出的哈希 `0x880aef88` 逐字比较（`0x88044738: add x26,x21,#0x2d4`，比较函数 `0x88044014`），打印 `Failed/Successful detection code hash !!`（`0x88084558`/`0x88084578`）并清零两段。
- SPL `0x4bb0`：轮询 `0x14f11080` 直到非零，返回 `0x14f1101c & 1`。`0`（non-secure）→ 读入后直接 `br x0` 跳 `0x88000000`；`1`（secure）→ `0x4c90`：打印 `secure uboot `，校验 `头+0x10 == 0x73333331`（`133s`，否则 `chip id err!`），`bl 0x47ac` 验签（成功 `verify OK!`，失败 `uE1..uE15`），再 `0x4bd4` 备份头恢复（`0x80080000`、`0x800` 字节、magic `0xaaaaaaaa/0x55555555/0x44444444/0x99999999`）并打印 `Jump`。
- 加载：`0x1f54`/`0x242c` 调 `0x1e98(0x20000, 0x88000000 或 0x88800000, 0x180000)`（NAND 绝对偏移 `0x20000`，长 `0x180000`）；失败打印 `bootloader err!!!` + `Trigger debug mode !` 进 `0x2ea0`。
- 本机启动日志（`Full_TTL_Log.txt`）只有 BootROM 阶段的 `non secure boot`，无 `secure uboot`/`verify OK!` → 本机走非安全分支，不校验直接跳转。

**PLL / CRPM / DDR3**
- `0x9428` 打印 `pll init, cpu freq=%d MHz`（`0x9430` 引用，参数 1000），`bl 0x7c44` 后写 `0x10e10084/0x10e10080/0x10e10090/0x10e100a0/0x10e100b0` 等。
- `0x9370`：读 `[x19,#36]`，`bl 0x91c8`，打印 `DDR3 %dbit %d Mbps`（`0x93a8` 引用）与 `DDR3 size 0x%x=%dMiB`（`0x93a0` 引用，`0x20000000`=512MiB），`bl 0x92ec`；`crpm init ok` 引用在 `0x98ae`（`adrp 0x9000; add #0x8ae`）。
- 寄存器级细节仍在 disasm artifact 中（`0x8000–0x9c6a` 段），本树无对应实现。

**CPU1 释放 / PSCI（第二阶段 `0x8806b138–0x8806c0e0`）**
- `0x8806c034`：`mrs mpidr_el1` → `w20=cpu`；`0x8806b198(2)`、`0x8806b22c`、`0x8806b3c4`、`0x8806b478`、`0x8806b560`（`dmb sy; strh wzr,[x0,x1]; dsb sy; sev`，`x1=cpu<<1`）；per-cpu 表基址 `0x8806c058`、步长 `0x220`，entry 存在 `+0x200`；随后 `ldr x19,[x20]`，`x20 = (cpu<<3) + 0x204000`，直到值非 `-1`，最后 `br x19`。
- 实测日志佐证：`CPU0: Set slave cpu addr = 0x00211A8C`、`SLAVECPU: Cpu = 00000001 online successfully in psci!`、`CPU ON: Target cpu = 00000001 entry = 0x8072A1E0`、`CPU1: Jump to linux kernel entry = 0x8072A1E0` → CPU1 入口寄存器在 `0x204000 + 8*cpu`，写的是 SRAM 跳板 `0x00211A8C`。
- 以下 4 个字符串 `CPU0: Set slave cpu addr = 0x`（`0x8806c1d8`）、`CPU1: Jump to linux kernel entry = 0x`（`0x8806c3f8`）、`SLAVECPU: Cpu = `（`0x8806c618`）、` online successfully in psci!`（`0x8806c67c`）在第二阶段代码中**无 `adrp+add/ldr` 直接引用**（`0x8806c000` 页 adrp 偏移只有 `0x58/0xf48/0xf88/0xa8c/0xf60`），打印者未定位。
- `init psci ok!!`（`0x8807331b`）引用在 `0x88000cac`。

**BTL# / XMODEM 触发条件**
- 由 strap `0x10e10170 & 3` 决定（见上）；**不读 GPIO/WPS 键**。
- `0x2ea0`：`bl 0x4bb0`；**非安全**：构造并执行 `x 0x87fe0000`（`0x98ff`）→ `xmodem receive at 0x87fe0000`（`0x990d`），延时 `0x18c8(0x186a0)`，打印 `Boot at 0x88000000`（`0x992b`），`blr 0x88000000`；**安全**：跳过，直接进 `0x2f18` 的 `BTL# ` 交互循环（`0x2ff4` 解析器，命令串 `x [addr]`、`b <n|o|s|u>`、`r addr [size]`、`w addr data`、`g addr`）。
- `x 0x87fe0000` 收到 `0x87fe0000`，跳 `0x88000000`（= `+0x20000`），与「发送带 `0x20000` 前导的头 + 镜像」一致。
- SPL 里的 `0x9534`（`enter wps key`/`not enter wps key`，读 `0x10d10054` bit7 等）**无调用者**，不在启动路径。

**仍未决（更新 §5.4 / §6；实机只读见 §5.10，跳板见 §5.11，摘要见 §5.14）**
1. BootROM 对首级头的附加校验（长度 `0xa000`、`0xb0`、是否要求某类镜像头）：只有 SPL/第二阶段可反汇编，BootROM 不可见；需首级写入实测（高风险）。`0x2d4` 算法与覆盖已确认（§5.14）。
2. ~~跳板 `0x00211A8C` 内容与 `SLAVECPU` 打印者未定位~~ → **已离线还原（§5.11）：`0x211a8c` = PSCI/EL3 blob +`0x1a8c`（`0x8806bbfc`）的 CPU1 热启动入口；blob 由 `0x88000c40` 在 `bootm` 时拷到 SRAM `0x210000`**。
3. ~~DDR PHY 训练序列未逐条整理~~ → **已整理（§5.13：`0x7c60` 五阶段，`0x9bc4` 配置表）**。
4. `0x14f1101c` bit0 来源（实机已测得 `=0`，见 §5.10；寄存器写入者未知）。
5. ~~`SLAVECPU` 跳板内容可从第二阶段 `0x8806b138–0x8806c0e0` 的写入指令离线还原（待做）~~ → **已完成（§5.11）**。
6. **实机已证实**：strap `0x10e10170 = 0x00010013`（`&3=3`）、`0x14f1101c = 0`（非安全路径）、PLL/DDR 寄存器值均与静态推断一致（§5.10）；BootROM 把首级镜像加载到 SRAM `0x200000`（`md 0x204010` 与文件 `0x4010` 逐字节一致）。

### 5.8 首级初始化寄存器级取证（SPL，同 run `52051150457` artifact）

- **启动顺序**：`0x800` 入口 → `0x8a8`（cpu 索引）→ `0x17a8`（设 `sp = ram_top - 0x20ab20`，`sp` 取 `x0`）→ `0x8e0` → `0x1858`（读 `0x10e10170 & 3` 分派启动模式）→ `0x17cc`（打印 `crpm init ok`，内含 PLL/DDR3 初始化）→ 加载并跳第二阶段。
- **PLL（`0x9428` → `0x7c44` → `0x4d24`）**：打印 `pll init, cpu freq=%d MHz`（参数 1000）。`0x7c44` = `0x4d24(x0=0x10e10080, w1=1, w2=0x50, w3=2, w4=1)`：先置/清 `0x10e10084` bit28，再写 `[27:20]=1`、`[19:8]=0x50`、`[11:8]=2`（`0x4d24` 通用字段写）；回 `0x9428` 后清 `0x10e10084/90/a0/b0/c0` 的 bit29（`and #0xefffffff`）并轮询各自 bit30；再调 `0x24a8`（`0x10e10000 |= 3`，`0x10e10004 |= 0x70|0x7`，`0x10e10008 |= 0x3000|0x700|0x10|0x1`，清 `0x10e10008` bit29，置 `0x10e10008` bit24/26/23/16/20/13/12 等），最后写 `0x10e10000 |= 3`。
- **分频档位选择（`0x93dc`，入参 MHz）**：`1100` → 写 `0x10e10080` 前 `w2=0x58`；`1200` → `w2=0x60`；`1000` → 直接 `0x7c44`（`w2=0x50`）。
- **CRPM（`0x17cc`）**：打印 `\ncrpm init ok\n`（`0x98ae`）→ `0x952c`（=`0x9428` PLL）→ 循环 `0x936c(0x10)`、`0x7be4(0x10)`、`0x936c(8)` 等 DDR3/DDR4 初始化/打印（`0x98bd` 的 `\nddr init ok\n` 在其后）。
- **DDR3（`0x936c`/`0x7be4` → `0x91c8`/`0x92ec`）**：`0x936c` 打印 `DDR3 %dbit %d Mbps`（`0x93a8`）与 `DDR3 size 0x%x=%dMiB`（`0x93a0`，`0x20000000`=512MiB），调用 `0x92ec` 后返回。`0x92ec` 的重置序列（写后静默重置）：`0x0900a110`/`0x09008110`/`0x09009110` ← `0xc0000000`；`0x0900a114`/`0x09008114`/`0x09009114` ← `0xffffffff`；`0x09008114+0x1ef4`=`0x0900a008`、`0x09008008`/`0x09009008` ← `0xf`；`0x14f0901c`/`0x14f0a01c`/`0x14f0b01c`/`0x14f0c01c` ← `0x12340000`。
- `0x7be4` 是 DDR4 分支：打印 `DDR4 %d Mbps`（`0x9aa2`）与 `DDR4 size, 0x%x=%dMiB`（`0x9ab0`），失败时同样调 `0x92ec`。
- **结论**：自研 SPL 最小初始化集合 = PLL 的 `0x10e10000/04/08/80/84/90/a0/b0/c0` 序列 + DDR3 控制寄存器 `0x09008110/a110/…` 与 `0x14f0901c` 族 + `0x0900a008` 位 + 启动模式 `0x10e10170 & 3`；PLL/DDR 数据表与字段编码见 §5.9。

### 5.9 PLL/DDR 配置表与字段编码（提取自同 artifact）

- **`0x4d24(x0=寄存器基址, w1, w2, w3, w4)` 字段写**：写 `[x0+4] |= 0x10000000` → `[x0] |= 0x20000000` → `[x0] &= 0xefffffff`；`[27:20]=w1`、`[19:8]=w2`（w3 非 0 时 `[7:4]=w3`，w4 非 0 时 `[3:0]=w4`）；清 `[x0+4]` bit26/25/24、`&= 0xff000000`、清 bit28，轮询 `[x0]` bit30。所有 PLL/DDR 频率设置都是 `0x10e100b0` 这一个基址。
- **`0x4ed8(x0, w1, w2, w3, w4, w5)` 字段写（带 24 位小数域）**：`[x0+4] |= 0x10000000`；`[x0] &= 0xdfffffff` → `&= 0xefffffff`；`[27:20]=w1`、`[19:8]=w2`、`[7:4]=w4`、`[3:0]=w5`；`[x0+4]` 清 bit26/25/24、`&= 0xff000000`、`|= w3`、清 bit28；轮询 `[x0]` bit30。
- **DDR3 频率分派（`0x91c8(mode, flags)`，首参即频率表值 `0x9bc4[9]`）**：
  - `0x320`(800) → `0x4d24(0x10e100b0, 1, 0x28, 5, 1)`
  - `0x535`(1333) → `0x4d24(…, 1, 0x28, 3, 1)`；`0x640`(1600) → `0x4d24(…, 1, 0x30, 3, 1)`
  - `0x42a`(1066) → `0x4ed8(…, 1, 0x2a, 0x8f5c28, 4, 1)`
  - `0x74a`(1866) → `0x4ed8(…, 1, 0x4a, 0x8f5c28, 4, 1)`
  - `0x855`(2133) → `0x4ed8(…, 1, 0x2a, 0xa3d70a, 2, 1)`
  - 未知 mode 直接失败；写 PLL 后调 `0x81a4(mode, flags)`，返回 `!= −1` 即成功；失败时共尝试 2 轮（`w22=1,2`），全败返回 −1。
- **DDR3 入口（`0x936c(width)`）**：`r = 0x91c8(0x9bc4[9], width)` → 成功时打印 `DDR3 %dbit %d Mbps` / `DDR3 size …` → **无论成败都调 `0x92ec`（DDR3 复位）** → 返回 r。
- **DDR4 频率分派（`0x7ac4`，表值 `0x9ba0[8]`）**：`0x640` → `w2=0x30,w3=3,w4=1`；`0xc80` → `w2=0x40,w3=2,w4=1`；`0x74a` → `w2=0x4a,w3=0x8f5c28,w4=4,w5=1`；`0x855` → `w2=0x2a,w3=0xa3d70a,w4=2,w5=1`；`0x960` → 同类路径。
- **寄存器化配置表**（SPL 文件尾 `0x9b90–0x9c0a`）：DDR3 表 `@0x9bc4` = `{0x46,0x1f,0x1f,1,1,1,0x17,0x17,6,0x640}`（`[9]=0x640`=1600Mbps/`[8]=6`）；DDR4 表 `@0x9ba0` = `{0x46,0x1f,0x1f,1,1,0x15,0x18,0x11,0x640}`（`[8]=0x640`）。
- **`0x7c60`（DDR PHY 配置入口）**：写 `0x09002004` 的 `[21:8]=0x9bc4[0]=0x46`；`0x09002258`/`0x09002358` 的 `[30:24]=0x9bc4[1]=0x1f`、`[30:24]=0x9bc4[2]=0x1f`；清 `0x090022b0` bit0；`0x09002004 = (…&0xffffff3f)|0x80`；按 `0x9bc4[3]`（0/1/2/3）往 `0x09002004` 高 16 位写 `0x4000/0x4004/0x4040/…`。后续训练序列在 artifact `0x7c60–…`（已反汇编）。
- **备注**：`0x9c0c–0x9c6a` 还有一组 `{ptr,0,0x403,0}` 结构（指针指向 `0x2017xx/0x209cxx/0x20abxx`），是 SPL 内 initcall/命令描述项，不属 DDR 配置。

### 5.10 实机只读核对（原厂 `=> ` 控制台，本轮）

上电后用串口持续发 CR 打断 autoboot（`autoboot: 1 → 0`）进入原厂 `=> `，仅执行 `md`/`bdinfo`/`version`/`printenv`，未写任何寄存器/NAND、未 `saveenv`。

- **启动模式 strap**：`0x10e10170 = 0x00010013` → `& 3 = 3` → 对应 §5.7 的 `3 → 0x2aec + 0x1f54`（正常加载第二阶段），既非 `0`（调试/XMODEM）也非 `1/2`。
- **secure 判定**：`0x14f1101c = 0` → bit0 = 0 → 非安全分支，与启动日志「`non secure boot`、无 `secure uboot`/`verify OK!`」一致；确认本机不跑验签分支。
- **PLL 寄存器（§5.8/§5.9 预测与实际一致）**：`0x10e10080 = 0x60105021`（encode: `w1=1, w2=0x50, w3=2, w4=1` → 1000 MHz）；`0x10e10084 = 0`；`0x10e10090 = 0x60105051`（`w2=0x50, w3=5`）；`0x10e100a0 = 0x40103774`、`0xa4 = 0x040cdc87`；`0x10e100b0 = 0x60103031`（`w1=1, w2=0x30, w3=3, w4=1` → DDR3-1600 档，对应 §5.9 `0x640` case）；`0x10e100c0 = 0x40202054`、`0xc4 = 0x042673e2`。
- **CRPM/PLL 控制**：`0x10e10000 = 0x3`、`0x04 = 0x77`、`0x08 = 0x3711`、`0x0c = 0x07713277`（与 §5.8 `0x24a8` 写的 `|=3`、`|=0x70|0x7` 等吻合）。
- **DDR3 控制**：`0x09008110 = 0xc0000001`（`0x92ec` 写 `0xc0000000` 后 bit0 变 1）、`0x09008108 = 0xffffffff`、`0x09008128 = 0x00000fff`、`0x09008148 = 0x00000fff`、`0x09008008 = 0x00010001`、`0x09008104 = 0xffffffff` → 验证 §5.8 的 `0x92ec` 重置序列实际生效。
- **SRAM**：`0x00210000`/`0x00211a80–0x00211a9f` 全 0（PSCI blob 只在 `bootm` 前由 `0x88000c40` 拷到 `0x210000`，`=> ` 提示符时还没拷，见 §5.11）；`0x00204000–0x0020400f = 0`，`0x00204010` 起为 ARM64 指令字（`91002e80 aa1403f3 927df014 b9800261 …`），与 `mtd1-boot.bin` 文件偏移 `0x4010` 逐字节一致 → **BootROM 把首级整幅加载在 SRAM `0x200000`**（文件偏移 0 ↔ `0x200000`，SPL 入口 `0x200800`）。
- **其它**：`0x14f11000..0x14f11047` = `39111026 4d584233 60000b54 6b000082 36661fd7 31303133 8000002d 0 0 0 0 0 0 0 220a212f`（含义未解，读只读）；`bdinfo`：DRAM `0x80000000/0x20000000`、`relocaddr=0x9ff3c000`、保留区 `0x91000000/0x2000000`（= 红线禁读区）、`fdt_blob=0x9f6efd40`、`ethaddr=00:29:47:00:00:32`、`IP=192.168.1.1`；`version`：`U-Boot 2021.01-svn308776 (Dec 06 2024 - 14:34:44 +0800)`，gcc 5.3.1；`bootdelay=1`（NAND env）。
- **结论**：§5.7/§5.8/§5.9 的静态推断与实测值全量一致；`0x00211A8C` 跳板与 `SLAVECPU` 打印者已离线还原（§5.11）；仍未决只剩 BootROM 首级头校验规则与 DDR PHY 训练序列。

### 5.11 `0x00211A8C` 跳板还原（PSCI/EL3 blob；关闭 §5.7 未决项 2/5）

**结论**：`0x00211A8C` 不是运行时写进 SRAM 的跳板，而是原厂内嵌 **PSCI/EL3 固件 blob** 的偏移 `0x1a8c`（stage2 `0x8806bbfc`）处的代码——CPU1 的热启动入口；整个 blob 由第二阶段 U-Boot 在 `bootm` 进入内核前一次性从 rodata 拷到 SRAM `0x210000`。

**blob 位置与拷贝（第二阶段 U-Boot）**
- 复制函数 `0x88000c40`（由 `0x88001d90` 调用，末尾 `0x88000cb8` 打印 `init psci ok!!`）：
  - `memcpy(dst=0x210000, src=0x8806a170, len=0x8806d110-0x8806a170=0x2fa0)`（`bl 0x88065458`），之后 `0x88001370`/`0x8800157c`。
  - 调 blob 内两个函数：`0x210f84`（blob+`0xf84` = `0x8806b0f4`：`VBAR_EL3 = 0x8806a970`）与 `0x211f74`（blob+`0x1f74` = `0x8806c0e4`：blob 侧 PSCI 初始化）；返回后打印 `init psci ok!!`。
- 时序：`=> ` 提示符下实读 `0x210000`/`0x211a80` 全 0 合理——blob 只在 `bootm` 启动内核前才拷贝（`Full_TTL_Log.txt` 与 P0-C 日志中 `CPU0: Set slave cpu addr = 0x00211A8C` / `SLAVECPU: …` / `init psci ok!!` 紧跟 `Starting kernel ...`）。
- 副产品（BootROM 加载地址）：`=> ` 下实读 SRAM `0x204010` 的 4 字（`91002e80 aa1403f3 927df014 b9800261`）与 `mtd1-boot.bin` 偏移 `0x4010` 逐字节一致 → **BootROM 把首级镜像整幅加载到 SRAM `0x200000`**（文件偏移 0 ↔ `0x200000`，SPL 入口 `0x200800`）。§5.6 的“地址等于文件偏移”应理解为 SRAM `0x200000 + 文件偏移`。

**`0x211A8C` = blob+`0x1a8c` = `0x8806bbfc`（CPU1 热启动，EL3 起始）**
1. `mrs x0,scr_el3; orr #0xf; msr scr_el3; msr cptr_el3,xzr`。
2. `cntfrq_el0 = 0x017d7840`（25 MHz，取自 `0x8806bc60`）；`x0 = 0x00580000`（`0x8806bc68`）→ `bl 0x8806bb20`（按 mpidr 匹配表项、清 `[x9,#0x14]` 某位，per-chip 处理）。
3. `mrs x0,s3_1_c15_c2_1; orr #0x40; msr`（Cortex-A53 ACTLR.SMP）。
4. `bl 0x8806a5cc`（mpidr → cpu 索引）、`bl 0x8806bbe8`（`adr x9,0x8806e170; lsl x0,x0,#10; sub x0,x9,x0` = per-cpu 栈顶）。
5. `spsel=1; sp=x0`；`bl 0x8806b0f4`（`VBAR_EL3=0x8806a970`）。
6. `adr x4,0x8806bc50; bl 0x8806ba70` → 设 EL2 状态后 `eret`：`SCR_EL3=0x531`、`CPTR_EL3=0`、`CPTR_EL2=0x33ff`、`CNTVOFF_EL2=0`、`SCTLR_EL2=0x30c50830`、`SP_EL2=sp`、`VBAR_EL2=0x8806a970`、`SPSR_EL3=0x3c9`、`ELR_EL3=0x8806bc50`。
7. `0x8806bc50`: `adr x4,0x8806bc58; bl 0x8806bab4` → 设 EL1 状态后 `eret`：`CNTHCTL_EL2|=3`、`CNTVOFF_EL2=0`、`VPIDR_EL2=MIDR_EL1`、`VMPIDR_EL2=MPIDR_EL1`、`CPTR_EL2=0x33ff`、`HSTR_EL2=0`、`CPACR_EL1=0x300000`、`HCR_EL2=0xa0000000`、`SCTLR_EL1=0x30d00800`、`SP_EL1=sp`、`VBAR_EL1=VBAR_EL2`、`SPSR_EL2=0x3c5`、`ELR_EL2=0x8806bc58`。
8. `0x8806bc58: b 0x8806c034` → 自旋 `ldr x19,[0x204000+8*cpu]`（初值 −1，`cmn x19,#1`），CPU0 写入 entry 后转状态 2→1 并 `br x0` 跳 entry（本机 = Linux `0x8072A1E0`）。

**CPU0 侧（blob 内）**：`0x8806bf34`（blob+`0x1dc4` = SRAM `0x211dc4`）即 PSCI CPU_ON：读芯片位（`0x8806b138` 查 `0x10e00280`/`0x14f1104c`，命中 `0x0425b` 路径）后 `str x21,[0x204000+8*cpu]; sev`，其余芯片走 `0x8806b9cc` 路径。

**字符串池（blob 内，之前“无直接引用”的原因：位于 SRAM 版 blob 的 rodata，由 blob 自己引用）**：`SLAVECPU: Cpu = `（`0x8806c618` = blob+`0x24a8`）、` online successfully in psci!`（`0x8806c67c`）、`CPU0: Set slave cpu addr = 0x`（`0x8806c1d8`）、`CPU1: Jump to linux kernel entry = 0x`（`0x8806c3f8`）。

**blob 布局**：`0x8806a170`（SRAM `0x210000`）起：桩函数（`mov w0,#-1; ret`）→ `0x8806a970` EL3 向量表 → 工具函数 → `0x8806b0f4`（设 VBAR_EL3）→ `0x8806bbfc`（CPU1 热入口 = `0x211a8c`）→ `0x8806c034`（CPU1 等待/跳转）→ `0x8806c0e4`（PSCI init = `0x211f74`）→ `0x8806c1d8` 起字符串池；至 `0x8806d110`。

**对 P3 的含义**
- 原厂首级非安全分支不碰这段 blob；CPU1 完全由第二阶段 U-Boot（EL3）内嵌 blob 负责。自研首级若仍以原厂 U-Boot 作第二级，CPU1 释放可直接沿用。
- 若自研 EL3/PSCI：上面第 1–8 步即最小 CPU1 热启动序列（SCR_EL3 `0xf`、CNTFRQ 25 MHz、SMP 位、per-cpu 栈、EL3→EL2→EL1、mailbox `0x204000+8*cpu`、`sev`/`br`）。

### 5.12 NAND 读取路径与逻辑→物理映射（SPL `0x1e98` 等，离线）

**结论**：本机 strap `0x10e10170 = 0x00010013`（`bits[5:4]=1`）→ **2048 B 页（shift 11）/ 64 页块（128 KiB）**；SPL 按裸页顺序读，**跳过坏块**（页 0/页 1 的 spare 首字节 ≠ `0xff` 即坏，命中则 `page += 0x40` 跳整块，不消耗读取计数——逻辑数据按好块连续排列）；SPL 不检查 ECC 状态寄存器（只访问 SFC `0x10d0f000` 的 `+0x04..+0x38`）。备份 `mtd0-whole.bin`（256 MiB = 2048 × 128 KiB，纯数据无 OOB）前 2 MiB 与 `mtd1-boot.bin` 逐字节一致 → 本机无坏块样本。

**SFC 驱动（SPL `0x18c8–0x1e98`）**
- SFC 寄存器 `0x10d0f000`：`+0x04` bit0 触发、`+0x0c |= 0x1c000`、`+0x10` 时序、`+0x14` 命令配置、`+0x18` 长度−1、`+0x1c` 地址/列、`+0x20` opcode、`+0x24` 状态位（`0x1bc8` 清后置 bit16）、`+0x2c` bit0 完成、`+0x30 = 0x3f` 触发、`+0x34` FIFO 状态、`+0x38` FIFO 数据；时钟 `0x1e64`：`0x10e2000c = (old & 0xffffff) | 0x55000000`、`0x10e20010 = (old & ~0xf) | 0x5`。
- 命令表 `0x9b80`（6 字节/项，`0x1a8c(op, buf, addr, nbytes)` 按 `op*6` 查表）：op0 = `03 01 01 01 01 01`（read from cache，`addr`=列/页内偏移）、op1 = `13 01 02 00 00 00`（page read，`addr`=页号）、op2 = `0f 01 00 01 00 00`（读状态）、op3 = `ff 00 00 00 00 00`（复位）。
- 页读 `0x1c20(ctx, page, buf)`：op1(page) → `0x1b6c` 轮询状态（op2 读 1 字节、bit0=ready、10 ms 步进、超时 `0x186a1`）→ op0 读 `page_size` 字节到 buf。`ctx[0]`（strap bit12）非 0 时会按 `block/2` 把列偏移置 `0x1000`（本机 bit12=0，列偏移恒 0）。
- 坏块检查 `0x1d44(ctx, page, &byte)` → `0x1cac`：op1(page) → op0 **读列 `page_size`（本机 `0x800`）1 字节** = spare 首字节；为 `0xff` 再查 `page+1` 同位置；任一 ≠ `0xff` → 坏。
- 顺序读 `0x1dac(ctx, page, len, buf)`：`count = len / page_size`（`0x19cc` 除法）；循环 `count` 次：`0x1d44` 判坏 → 好页 `0x1c20` 读入、`buf += page_size`、`page++`；坏块 `page += 0x40`。
- 入口 `0x1e98(byte_offset, buf, len)`：`ctx` 在栈上（`ctx[0]=strap bit12`、`ctx[4]=0x40` 页/块、`ctx[8]=shift`、`ctx[12]=page_size`）；`strap bits[5:4]` = 0/1/2/3 → 512/2048/4096/8192 B 页（shift 9/11/12/13）；`len` 向上对齐到页；`page = offset >> shift`；先 `0x1bc8` 初始化 SFC 再 `0x1dac`。
- 调用点：`0x1f54`（strap 3）与 `0x242c`（strap 1）→ `0x1e98(0x20000, 0x88000000 / 安全时 0x88800000, 0x180000)`；本机 strap=3 走 `0x1f54`。
- 另一路 `0x21a8`（仅 strap 1 的 `0x242c` 调用）：另一套存储/读取实现（寄存器 `0x1000000`/`0x1000410`/`0x1000180`，`0x2050`/`0x20c0`，FIFO 轮询）——本机不走。
- 额外发现：`0x2aec`（strap 1/3 在 `0x2aec` → `0x1f54`/`0x242c` 前调用）读 NAND `0x4780000` 12 字节到 `0x81000000`，前 8 字节须为 `ZXICVID`（字符串 `0x98f4`），返回后 4 字节（`!= 0xffffffff` 时）；两条路径都未使用返回值（副作用仅是 SFC 时钟配置 + 该次读）。
- 对自研首级的含义：读第二阶段需按“裸页读 + 坏块跳过（spare 首字节）”实现（逻辑偏移 `0x20000` 起 1.5 MiB）；ECC 由 SFC/硬件处理，SPL 不轮询 ECC 状态。

### 5.13 DDR PHY 训练序列（`0x7c60`）与配置表（离线）

**调用链**：`0x936c(width)` → `0x91c8(mode, width)` → 按 mode 选 PLL 频率写 `0x10e100b0`（`0x4d24`/`0x4ed8`）→ `0x81a4(mode, flags)`（DDR 训练主函数）→ 内部（`0x9174`，`mov w0,w20`）调 **`0x7c60(flags)`**（DDR PHY 配置+训练）；`0x7c60` 返回 −1 时 `0x9174` 把表项 `[0x9bc4] += 0x20` 重试（直到 `> 0xbf`）；`0x91c8` 每个 mode 最多 2 轮（`w22=1,2`）；全败返回 −1。`0x936c` 成功或失败都调 `0x92ec`（复位）。

**配置表 `0x9bc4`（SPL rodata）**：`[0]=0x46`（→ `0x09002004[14:8]`）、`[1]=0x1f`（→ `0x09002258[31:24]`）、`[2]=0x1f`（→ `0x09002358[31:24]`）、`[3]=1`（`0x09002004` 高位档：0→`0x40000000`、1→`0x40040000`、2→`0x40400000`、3→`0x40440000`、4→`0x42000000`、5→`0x42040000`）、`[4..8]=1,1,0x17,0x17,6`、`[9]=0x640`（1600，Mbps 打印源 `[0x9be8]`，`0x939c`）、`[15..]=0x00201788,0,0x0403,0` + 4 组 SRAM 表项（`0x00209c70/0x00201790/0x0020ab20/0x002017a0/0x00209740/0x002017c0`）。

**`0x7c60(flags)` 五阶段**（寄存器 `0x0900xxxx`；每个 wait 超时 `50000 × bl 0x18c8(1)`，超时或判据不符返回 −1）
1. **配置装载**：`09002004 = (old&0xff8000ff)|(tab0<<8)`；`09002258`/`09002358` `[31:24]=tab1/2`（`old&0x80ffffff`）；`090020b0 &= ~1`；`09002004` 清 `[7:6]`、置 bit7、`tab3∈0..5` 时写 `(old & 0xffff) | {0x40000000,0x40040000,0x40400000,0x40440000,0x42000000,0x42040000}[tab3]`；`09002004 |= 0x10`；**等 `09002174[24:16]`（`ubfx #16,#9`）==（flags bit3 ? 1 : 3）**。
2. **PHY 复位/启动**：清 `09002004` bit4、清 `[7:6]`；`090020b8 |= 1`；`09002004` `[3:2]=2`、置 bit0；**等 `09002174` bit10==1**；再等 `09002174` 低 8 位（flags bit3 ? `==1` : `==3`）；要求 `09002174` bit9==0（否则 −1）。
3. **训练参数**：清 `09002004` bit0、清 `090020b8` bit0；`090020a4[9:8]=2`；`090020b8 |= 1`；`09002258[31:24]=0x1f`（flags bit4 时另设 `09002358[31:24]=0x1f`）；`090020a4 |= 1`；**等 `09002158` bit0==1**；查 `090021c4 & 0x7fc0000 == 0`。
4. **训练启动**：`090020a4` 清 bit0/bit6/bit8/bit9（`~0x341`）；`090020b8 &= ~1`；`090020b0 |= 0x100`、`[7:6]=2`；**`090020b8 |= 1`**；`090020b0` 清 bit4、`|=1`、`|=0x2000000`、`|=2`；**等 `09002158` bit6==1**；**等 bit7==1 且 bit3/2/1 必须全 0**。
5. **收尾**：`090020b0` 清 bit1、清 bit4、清 `[7:6]`；`090020b8 &= ~1`；返回 0。

**`0x81a4(mode, flags)` DDR 训练主函数**（指令级转写进 `p3spl/spl.c:ddr_train`）：
- 开头：`0x10e10060 &= ~1` → `delay_ms(5)` → `|= 1`；`0x09004000 |= 1`。
- 384 B 栈帧（`cfg[off/4]`，`off=0..380`）默认值：`[104]=(flags&8)?0x41041401:0x81040401`、`[108]=0x10`、`[120]=0x400010`、`[124]=3`、`[128]=0x210000`、`[204]=0x07000000`、`[208]=0x80400003`、`[216]=0x80000000`；`[224..244]`：flags&8 时 `0x00070707,0,0x1f000000,0x1f1f,0x06060606,0x06060606`，否则 `0x00080808,0,0,0x1f1f,0x07070707,0x07070707`；`[264]=0x0f000001`、`[268]=[272]=0x0f00007f`、`[292]=1`、`[296..304]=0x00f01020×3`、`[308..316]=0x1020×3`、`[320..328]=1×3`。
- 6 个 mode（`0x855/0x74a/0x640/0x535/0x42a/0x320`）各写 `[88..200]` 与 `[248..260]` 一组参数（完整常量见 `spl.c` 的 `switch (mode)`）；未知 mode 保留默认值。
- 公共尾：`[332..340]=0x01100f03`、`[344..352]=0x3ff`、`[356..364]=0x01100f03`、`[368..376]=0x3ff`；用 `0x9bc4` 表：`[148] |= {0,4,0x40,0x44,0x200,0x204}[tab4]`（`tab4≤5`，stock 另或上 BSS `0xa310<<1`，该 BSS 为 0）、`[152] |= tab5<<25`；`090020c8` 4 个 5-bit 域（bits 28:24/20:16/12:8/4:0）全写 `tab6`；`09002204` 写 `tab7`（28:24、20:16）与 `tab8`（12:8、4:0）；`!(flags&8)` 时再对 `09002304` 做同样 4 域写入；`0900201c` 4 个 5-bit 域（bits 30:27/22:19/14:11/6:3）写 `[88]`；`09002084` 置 bit16、bit4；`0900208c` 清 bit5、bit18；`09002000` 保 `0xfffe00ff` 后写 `(flags&8)?0x100:0x300`；`09002020 |= 0x04000000`；`09002010/0c/08` 的 `[31:24]` 分别写 `[92]/[96]/[100]`；`090020b8` 置 `[15:8]=0xbd`、清 `[23:16]`，再按 mode 写高位（`0x855→0x3e7c0000`、`0x74a→0x36a80000`、`0x640→0x2ee00000`、`0x535→0x270c0000`、`0x42a→0x1f380000`、`0x320→0x17700000`，保留低 18 位）；`09002000 = (old&0xffffff8f)|0x20`；`09004000 |= 2`；`09002210 &= ~0x800000`（`!(flags&8)` 时另清 `09002310` bit23）；`090001b0 |= 0x20`。
- 等 `09004004` bit24==1（50 s 超时）；按固定映射把栈帧 69 个字写入 `0x0900xxxx`（`regmap` 见 `spl.c`）；`delay_ms(20)`；`09000180 |= 0x80000000`；`09004000 |= 4|0x38`；`09000320=0`；`090001b0=1`；等 `09000004 & 7 == 1`。
- 重试循环：`tab[0]=0x46`；`while (tab[0] <= 0xbf) { if (ddr_phy_init(flags)==0) break; tab[0] += 0x20; }`；收尾 `tab[0]=0x46`、`09000180 &= ~0x80000000`、`09000030=0`；返回 0 或 −1。

**含义**：DDR PHY 校准/训练由该寄存器序列触发（控制器内部状态机）；自研首级照抄 `0x9bc4` 表、五阶段与 `0x81a4` 帧/寄存器映射（涉及寄存器：`09002004/20a4/20b0/20b8/2158/2174/21c4/2258/2358` 与 `0x81a4` 的 `09002000/08/0c/10/1c/20/84/8c/20b8/20c8/2210/2304/2310` 及 69 个控制器寄存器）。

### 5.14 `0x2d4` 摘要算法与覆盖范围（已确认）

**结论**：`head[0x2d4..0x2f4]` = **SHA-256(文件 `0x800` 起、长度 `head[0xb0]`=`0x9480` B 的载荷)**，摘要 8 个字以**小端 u32** 存放（即标准 SHA-256 摘要每 4 B 反转）。头 `0x100..0x2d4` 全 0（无签名数据；`0xa0` 仅是字符串 `RSA2048`，`0xac=4`）。

**离线复算**：`bswap32_per_word(sha256(d[0x800:0x800+0x9480]).digest()) == d[0x2d4:0x2f4]` → 一致。

**第二阶段检查代码（`0x880446c0`，"detection code hash"）**：
- 长度：`head[0x2f4]` 非 0 时 `<<10`，否则 `head[0xb0]`（本机 `0x2f4=0` → `0x9480`）；被哈希区 = `头 + 0x800`。
- 哈希：`0x88043eec(src, out32, len)` = 硬件哈希引擎（`0x8f00000`：`+0x04=4`、`+0x304=0x31` 算法选择、`+0x328=len*8`、`+0x308=1` 启动并轮询 bit0、`+0x310` 灌入数据字、结果 8 字 `+0x350..+0x370`）；SPL 内同一引擎封装 `0x41fc`。
- 比较：`0x88044014(hash, head+0x2d4, 8 words)`；不等 → `Failed to detect code hash !!`（`0x88084558`）返回 −1；相等 → `Successful detection code hash !!`（`0x88084578`），并将 `head[0x2d4..0x2f4]` 清零后返回 0。
- 因此该检查仅**镜像自洽校验**，不含密钥/签名。

**对 P3 的影响**：若 BootROM 用同一规则，自研首级只需按 `SHA-256(payload 小端字)` 填 `0x2d4` 且 `0xb0=len`；BootROM 是否另有字段约束仍不可见（见 §5.4 风险 2 / §6）。

### 5.15 自研首级骨架 `p3spl/`（离线，CI `p3spl` job）

- **目录** `uboot-zx279133/p3spl/`：`start.S`（入口 `_start` 链接 `0x200800`，栈 `0x20f000`，EL3 向量表 2 KiB，清 BSS，调 `spl_main`）、`spl.c`、`spl.lds`、`build.py`、`README.md`。
- **流程**：读 strap `0x10e10170 & 3`（本机 3）→ PLL `0x9428`（`0x4d24(0x10e10080,1,0x50,2,1)` + 清 bit28/等 bit30 + `0x24a8` CRPM）→ `0x936c(8)`：`0x91c8(0x640, 8)`（`0x4d24(0x10e100b0,1,0x30,3,1)` → `0x81a4(0x640, 8)`：DDR 控制器参数帧 + `0x7c60` 五阶段 + 重试）→ `0x92ec` DDR3 复位 → SFC 时钟 `0x1e64` → NAND 顺序读 `0x20000/0x180000` 到 `0x88000000`（页 2048、块 64 页、坏块 spare 首字节 `≠0xff`、奇数块列偏移 `0x1000`、坏块跳过不耗计数）→ `br 0x88000000` 交棒原厂第二阶段（blob/EL3/PSCI 仍由原厂第二阶段负责，呼应 §5.11）。宽度取 8：本机原厂日志为 `DDR3 8bit 1600 Mbps`（stock `0x17cc` 会先试 16 再试 8，这里直接走成功的 8-bit 档）。
- **镜像包装**（`build.py`）：`0x800` 头逐字节复刻原厂（`0x14000200`、`133s`、`0xa000`、`0001ZXIC`、`BOOTROM`、`RSA2048`、`ac=4`、`b0=0x9480`），`0x2d4 = bswap32_per_word(SHA-256(载荷))`，总长 `0x9c80 ≤ 0xa000`。
- **静态校验**：`_start==0x200800`、`__image_end/__bss_end ≤ 0x20f000`、摘要自洽、头与原厂除 `0x2d4..0x2f4` 外逐字节一致、原厂 `mtd1-boot.bin` 摘要规则复算一致。
- **保真度**：SFC/NAND、PLL `0x4d24`/`0x4ed8`/`0x24a8`/`0x9428`、DDR3 复位 `0x92ec`、DDR3 分派 `0x91c8`（6 档全实现 + 2 轮重试）、DDR PHY `0x7c60` 五阶段、DDR 训练 `0x81a4`（栈帧默认值/6 档参数/69 个寄存器写入/重试循环）与入口 `0x936c` 均为指令级转写；唯一有意简化：`0x81a4` 中 stock 读取的 BSS 全局 `0xa310` 恒为 0，`(bss << 1)` 项按 0 处理，且 `spl_main` 直接以 8-bit 调用 `0x936c`。
- **CI**：`.github/workflows/build.yml` 的 `p3spl` job（`gcc-aarch64-linux-gnu`）→ `python3 p3spl/build.py --out out/p3spl` → artifact `sk-d840n-p3spl`（`p3spl.bin`、`report.txt`、`spl.elf`）。**不入库、不刷写**。
- **CI 验证**（run `52525311928`，commit `95d59e33`，`P3 first-stage skeleton (offline)` success）：`p3spl.bin` 40064 B（`0x9c80`）× 载荷 11544 B 补零到 `0x9480`，`_start=0x200800`，`__image_end=__bss_end=0x203518`（< `0x20f000`），image sha256 `0bc4097d…f466`，载荷摘要 `147dab1d…aea2`，头与原厂除 `0x2d4..0x2f4` 外 `diff=[]`，11 项静态校验全 PASS。（上一轮 run `52061237745`，commit `acd5ca0c` 为骨架初版：载荷 7144 B，`__image_end=0x2023e8`。）
- **踩坑**：`ld -n` 会报 `PHDR segment not covered by LOAD segment`，改为 `-z max-page-size=0x1000`；脚本失败时已打印 gcc/ld 输出。
- **剩余 TODO（均需另行批准）**：BootROM 附加校验（长度/字段）实测（需写 `boot`）、独立恢复路径实测、`p3spl.bin` 上板/刷写实测。

---

## 6. 下一轮交接

**当前板子状态**：已装 ZWRT 7.3.8（`kernel1` + 共享 UBI），串口最后已知输出是 ZWRT Linux 提示符
（`~#`）；原厂 `=>` 需重启打断 autoboot 才能进。PC 侧串口桥 `tools/serial_bridge.py`
（COM3 / 115200 / HTTP 8910）本轮已重启。

**下一轮 artifact**（CI run `52045315011`，commit `6824fba9`，`Build ZX279133 U-Boot`，success）：

| 用途 | 文件 | 字节数 | hex | CRC32 |
| --- | --- | --- | --- | --- |
| P0-C 十轮 / 上板调试 | `zx279133-sk-d840n-debug/u-boot-sk-d840n-ram.itb` | 595568 | `0x91670` | `0xfcd10649` |
| 正式配置对照 | `zx279133-sk-d840n/u-boot-sk-d840n-ram.itb` | 593480 | `0x90e48` | `0x475e2237` |

本地副本：`.tmp/art-latest/`。FIT 配置名 `conf@133`。
下载地址固定 `0x84000000`；`crc32 0x84000000 0x91670` 必须等于 `0xfcd10649`。

**下一轮判据**（P0-C 十轮）：10/10 冷启动进入 `SK-D840N> `；每轮记录
`ZX279133: started at EL1` 与 `PSCI v1.0 above us`；无自动重启、无丢字符。

**P3 只读取证（已完成）**：离线反汇编结论见 §5.7–§5.14。后续选项（均需另开一轮/另批）：
1. ~~只读 `0x10e10170 & 3` 核对 strap~~ → 已做（§5.10，`=0x00010013`，`&3=3`）。
2. ~~整理 PLL/DDR3 寄存器表~~ → 已做（§5.8/§5.9）。
3. ~~定位 `0x00211A8C` 跳板~~ → 已离线还原（§5.11：PSCI/EL3 blob +`0x1a8c`，CPU1 热启动入口）。
4. ~~NAND 读取路径与坏块映射~~ → 已做（§5.12：2048 B 页 / 64 页块、spare 首字节判坏、跳块；命令表 `0x9b80`）。
5. ~~DDR PHY 训练序列与 `0x2d4` 摘要算法~~ → 已做（§5.13：`0x7c60` 五阶段 + `0x9bc4` 表；§5.14：SHA-256 小端字）。
6. BootROM 附加校验（长度/字段）与 `BTL#`/XMODEM 实测——涉及写 `boot` 或改 strap，**暂缓，另行批准**。
7. EL3/PSCI 方案定案（§5.11：可沿用原厂第二阶段内嵌 blob）与写自研 SPL 骨架（离线代码）→ **已做（§5.15，`p3spl/` 骨架 + CI 离线编译校验）**；`0x7c60–0x81a4` / `0x91c8` 全档 / `0x92ec` 已指令级转写并 CI 通过（run `52525311928`）；剩余 BootROM 校验与独立恢复实测需另行批准刷写。

**红线**（不变）：不 `saveenv`、不 `mtd erase/write`、不写 `boot`；
`zx_debug 1` 下 `ping` 失败后不读 `0x1928xxxx` IDM 寄存器；不读 `0x91000000` 起区域。

---

## 7. 参考

- [PSCI 策略](sk-d840n-psci-strategy.md)
- [P0-A 取证](sk-d840n-p0a-capture.md)、[P0-C 手册](sk-d840n-p0c-bringup.md)
- [P2-A/P0-D 结果](sk-d840n-p2a-p0d-results.md)、[P2-B 结果](sk-d840n-p2b-results.md)
- 原始日志：`docs/SK-D840N/Full_TTL_Log.txt`
- 二进制取证中间产物（本地，未入库）：`.tmp/spl_xrefs.txt`、`.tmp/p3_analysis.txt`
- 离线反汇编：`scripts/boot-forensics.py`，CI artifact `sk-d840n-boot-forensics`
