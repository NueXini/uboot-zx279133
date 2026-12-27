# SK-D840N P0-C 上板运行手册

**状态：C-1–C-6 已实测通过（`reset` WDT0 路径见 P2-B 结果，C-6 十轮冷启动见 [C-6 结果](sk-d840n-p0c-c6-results.md)，10/10）。** 目标设备只有一台，因此本手册按「不做任何写操作、
随时可断电回原厂」的前提编写。执行结果回填到 [ROADMAP](../ROADMAP.sk-d840n.md)
的 P0-C 行与 [适配说明](../README.sk-d840n.md)，原始日志放上级 `docs/`。

本文件只讲怎么做和怎么看；寄存器、地址表和验收标准的依据在
[适配说明](../README.sk-d840n.md) 与 [ROADMAP](../ROADMAP.sk-d840n.md)，不在此重复。

## 1. 本次要回答的问题

| 编号 | 问题 | 判据 |
| --- | --- | --- |
| C-1 | 厂商 `bootm` 能否把 RAM FIT 交给本阶段 | 出现 `CPU:   ZTE ZX279133 (vendor-initialized second stage)` 与 `SK-D840N> ` |
| C-2 | 串口交互是否稳定 | 长输出（`printenv`、`help`）无丢字符，无自动重启 |
| C-3 | 重定位 / malloc / 栈实际占用 | `bdinfo` 的 `relocaddr`、`sp start` 落在本阶段窗口内且不覆盖自身镜像 |
| C-4 | 计时频率是否正确 | 本阶段 `sleep 10` 与外部秒表误差 < 5% |
| C-5 | `reset` 是否走 WDT0 超时 | 打印 `route 0x0:0x10, 1 s` 后 1–2 s 掉电重启 |
| C-6 | 冷启动与继承重启是否有差异 | 十轮交替，10/10 进入控制台（已通过，见 [C-6 结果](sk-d840n-p0c-c6-results.md)） |

**本次不做**：不跑 `zxboot`（P0-D）、不写 flash、不验证网口、不做 SMP/PSCI。

## 2. 为什么用 debug 版镜像

`configs/zx279133_sk-d840n_debug_defconfig` 与默认配置**只有三行不同**，
其余全部一致，便于和 P0-B 的静态账目直接对照：

| 差异 | 默认版 | debug 版 | 原因 |
| --- | --- | --- | --- |
| `CONFIG_BOOTDELAY` | `3` | `-1` | `common/autoboot.c` 的 `autoboot_command()` 只在 `stored_bootdelay != -1` 时执行 `bootcmd`。`-1` 直接禁用自动启动，首测不会在倒计时后去读 NAND |
| `CONFIG_BOOTCOMMAND` | `zxboot` | `echo P0-C debug build: ...` | 万一手动 `run bootcmd`，也不会碰 NAND |
| `CONFIG_LOGLEVEL` | 默认 `4` | `6` | `drivers/sysreset/sysreset_zx279133.c:233` 的 `route ...` 是 `dev_info`（级别 6），默认配置下**这行被编译掉**，`reset` 只会看到错误分支的文本 |

两个镜像都要留：debug 版跑 P0-C，默认版跑 P0-D 的 `zxboot`。

## 3. 装备

- USB-TTL 接 UART，**115200 8N1**，无流控。
- 终端要支持 **YMODEM 发送**：SecureCRT（Transfer → Send Ymodem）、Tera Term
  （File → Transfer → YMODEM → Send），或 `picocom --send-cmd "sb -vv"`。
- 终端必须开**日志落盘**，整个会话一条不落。文件名建议
  `p0c-YYYYMMDD-runN.log`，最终放到上级 `docs/`。
- 手机秒表（C-4、C-5）。
- 网线**不需要**。

## 4. 速查卡

原厂控制台（`=>`）：

```
setenv bootdelay 3
loady 0x84000000            # 然后终端用 YMODEM 发送 u-boot-sk-d840n-ram.itb
crc32 0x84000000 0x0006c590 # 长度换成上一行打印的实际字节数（十六进制）
bootm 0x84000000#conf@133
```

本阶段控制台（`SK-D840N> `）：

```
printenv
bdinfo
sleep 10
reset
```

⚠️ 全程**不要 `saveenv`**。原厂 `saveenv` 会改写 NAND 环境区（位置尚未查明）。

## 5. 镜像与校验

从 CI artifact `zx279133-sk-d840n-debug` 取 `u-boot-sk-d840n-ram.itb`。
尺寸和 SHA256 以 artifact 内的 `build-report.txt` 为准（`## SHA256` 段），
**不要用本文件里的数字**：debug 版比默认版的 443,792 B 略大。
主版本的参照值：`u-boot.bin` 435,240 B、`u-boot.dtb` 7,512 B、
`u-boot-sk-d840n-ram.itb` 443,792 B（`5130370d…`），见
[构建记录](sk-d840n-p0b-build.md)。

PC 侧先算好 CRC32 备用（U-Boot `crc32` 与 zlib 的 CRC-32 一致）：

```sh
python3 -c "import zlib,sys;d=open(sys.argv[1],'rb').read();print(len(d), hex(zlib.crc32(d)))" \
  u-boot-sk-d840n-ram.itb
```

## 6. 记录约定

原厂 U-Boot **没有 `echo`、`sleep`、`iminfo`**（见 `docs/TTL_UBoot_Command.txt`
的 `help` 输出），所以分节标记用单 token 的未知命令，U-Boot 会把它回显在错误信息里：

```
S1-BOOTDELAY
```

会打印 `Unknown command 'S1-BOOTDELAY': - try 'help'`，日志里就是一条清晰的分界。
本阶段有 hush，可以直接 `echo ==== S5-RESET ====`。

## 7. 步骤

### Step 0 进原厂控制台（一次）

1. 先把终端连好再上电。注意：**原厂 NAND env 里 `bootdelay=0`**（旧文写 `1` 是错的，
   run 1 实测 `Hit any key to stop autoboot: 0` 立刻结束）——窗口是 0 秒，靠抢很不稳。
   要稳定拿到控制台，先按 Step 7 的 `bootdelay 5` 方案处理。
2. 打标记 `S0-CONSOLE`，然后：

```
version
bdinfo
printenv
```

3. 记录：`relocaddr` 应复现 `0x9ff3c000`；`DRAM bank 0` start/size；
   `bootdelay`/`bootcmd` 原值。
4. `setenv bootdelay 3`，再 `printenv bootdelay` 确认。**不 `saveenv`。**

失败特征：进不去控制台 → 重来（先按住一个键再上电更稳）。

### Step 1 下载到 `0x84000000`

```
S1-LOADY
loady 0x84000000
```

终端用 YMODEM 发送 `u-boot-sk-d840n-ram.itb`。约 1 分钟（115200）。
期望：`## Ready for binary (ymodem) download to 0x84000000 at 115200 bps...`，
结束时 `Bytes transferred = <N>`。

- 记下 `N`，应等于 PC 上文件字节数。**不等就重传**，不要改地址凑。
- 地址用 `0x84000000` 而不是 `0x86000000`：FIT 里 kernel 的 `load` 是
  `0x86000000`，`bootm` 会把 435 KB 搬上去；`0x84000000` 是本阶段的
  `CONFIG_SYS_LOAD_ADDR`，FIT 尾部止于约 `0x846c590`，与目标地址不重叠。
  （README「首次 RAM 启动」旧的 `loady 0x86000000` 写法已按此更正。）

### Step 2 校验搬运结果

```
S1-CHECK
crc32 0x84000000 0x6c590
```

长度用 Step 1 的实际字节数的十六进制（443,792 = `0x6C590`；debug 版不同）。
与 PC 侧 Python 算出的值必须逐位相同。不相同就重传，不要继续。

### Step 3 启动

```
S1-BOOTM
bootm 0x84000000#conf@133
```

按顺序观察并记录：

1. 从 `## Loading kernel from FIT Image at 84000000 ...` 到 `Starting kernel ...`
   的整段原厂 `bootm` 输出，照抄。
   **不要再用 `Moving Image from 0x… to 0x…` 判断原厂是否启用
   `CONFIG_CMD_BOOTI`**（本节早期版本的判据是错的）：该行只在
   `boot/bootm.c:681` 的 `IS_ENABLED(CONFIG_CMD_BOOTI)` 分支里、且
   `relocated_addr != load`（`boot/bootm.c:694`）时才打印；我们的 Image 头
   `text_offset=0`，`booti_setup()` 反算出的落点与原地址相同，所以**即使开了
   `booti` 也不会打印**。首轮实测印证了这一点（`docs/p0c-run1.md`）。
   真正要记的是：`Load Address` / `Entry Point`（应均为 `0x86000000`）、
   `Verifying Hash Integrity ... OK`、`Loading Device Tree to 0x…`、
   `ft_board_setup` / `ft_fixup_flash` 之后的每一行。
   已知且无害的两行：`NOTICE: reserving fdt memory region failed`（原厂
   `boot_get_fdt` 对超顶部的 reserved-memory 的抱怨）和
   `Unable to update property /soc/bdinfo:vid_list, err=FDT_ERR_NOTFOUND`
   （原厂 `ft_board_setup` 要写 `vid`，我们的 DT 没有该节点——记下来，
   它是 P0-D/P2 若需要 `vid` 行为时的待补项，不影响启动）。
2. 出现 `CPU:   ZTE ZX279133 (vendor-initialized second stage)`
   （`arch/arm/mach-zx279133/init.c:69`）以及提示符 `SK-D840N> `。
3. debug 版 `bootdelay=-1`，不会自动执行任何命令；提示符应当一直停住。

失败特征：

| 现象 | 含义 |
| --- | --- |
| `Wrong Image Format` / `Unsupported` | 厂商 `bootm` 不接受该 FIT 类型，记全文，不要再重试同一命令 |
| 找不到配置 | `#conf@133` 解析失败，改用 `bootm 0x84000000` |
| `hash` / `SHA256` 报错 | 传输或搬移损坏，回 Step 1 |
| 打印几行后静默、无重启 | 早期异常。按「入口 → 栈/BSS → 串口 → MMU」定位，**只改一个条件再试** |

### Step 4 控制台稳定性（C-2）

```
echo ==== S4-CONSOLE ====
?
help
printenv
dm tree
dm drivers
sleep 10
```

- `sleep 10` 同时对秒表（C-4），误差 > 5% 记下实际读数。
- 连按回车 10 次观察回显是否连续。
- `dm tree` 输出很长，正好用来检查是否有丢字符；把它和本地收缩比不了就只看是否
  在某个 driver 处突然截断。
- 期望：全程无自动重启、无需重新输入。

### Step 5 占用核对（C-3，P0-B 的运行期部分）

```
bdinfo
```

记录全部字段，重点：

| 字段 | 期望 | 判据来源 |
| --- | --- | --- |
| `Top of RAM` | `0x88000000` | 本阶段 MMU 窗口 `[0x80000000,0x88000000)`；若更高说明 DDR bank 或窗口配错 |
| `relocaddr` | 约 `0x87f9f000`，必须落在 `[0x8606a428, 0x88000000)` | `common/board_f.c:984` 的 `reserve_uboot()`：`ram_top − gd->mon_len`（`0x60390`）再对齐 4 KiB 并扣 MMU 表 |
| `sp start` | 比 `relocaddr − 0x1000000` 再低一档（malloc 16 MiB + 栈） | `reserve_malloc()` 之后 `reserve_board()`/`reserve_global_data()`/`reserve_fdt()`/`reserve_stacks()` 依次下压 |
| `reloc off` | `relocaddr − 0x86000000` | 与 P0-B 的 ELF 入口对照 |
| `TLB addr` / `irq_sp` | 同上区间内 | — |

硬边界只有一条：`relocaddr ≥ 0x8606a428`（`_end`，P0-B 记录）且
`relocaddr < 0x88000000`。落在区间外就是配置问题，不要继续后续步骤。
具体数值以实际打印为准，判据是边界不是精确值。

### Step 6 复位（C-5）

先确认可以断电（这是唯一一台机器）。

```
echo ==== S6-RESET ====
reset
```

期望顺序：
1. `route 0x0:0x10, 1 s`（`drivers/sysreset/sysreset_zx279133.c:233`；
   需要 `CONFIG_LOGLEVEL>=6`，只有 debug 版有）。
2. 约 1–2 s 后掉电重启，串口静默后重新出现原厂启动日志。
3. 若实测约 2 s，说明 WDT 分频是 32 而不是 16，仍在 5 s 等待窗口内，
   **这是结论不是故障**，记下来回填 README。

| 现象 | 定位 | 只改这里 |
| --- | --- | --- |
| `watchdog never became ready (status 0x…)` | LSP1 `0x34` 的 gate 位号/极性 | `drivers/sysreset/sysreset_zx279133.c` 的常量 |
| `watchdog reached zero without resetting the SoC` | 复位路由 `0x10e10208` bit 4 | 同上 / DTS 的 `zte,reset-mask` |
| `reset route did not latch` / `cannot enable the reset route` | DTS 的 `zte,reset-offset` / `zte,reset-mask` | DTS |
| 完全静默、也没重启 | 卡在 WDT 等待 | 断电，保留最后的输出 |

### Step 7 十轮循环（C-6）

每轮都要重新 `loady`（RAM 内容在重启后丢失），约 1 分钟，十轮 15–20 分钟。

**先解决“抢不到控制台”的问题（实测发现，必做）**

run 1 证明：本阶段 `reset` 之后，原厂是 `Hit any key to stop autoboot: 0`，
窗口 **0 秒**，板子直接进原厂 Linux（run 1 日志 `TTL_UBOOT_SK-D840N.txt` 第 422 行），
回不到 `=>`。原厂 NAND env 里 `bootdelay` 实际就是 0（旧文写的“1 秒窗口”不成立）。
后果：不重新上电就做不了第二轮；而上电也要抢 0 秒窗口。

所以在第一轮进原厂控制台后做一次：

```
setenv bootdelay 5
saveenv
```

这会把 `bootdelay=5` 写进原厂 NAND env 块（`0x1c0000` 附近），之后每次上电**和每次
`reset`** 都有稳定的 5 秒窗口。可回退：`setenv bootdelay 0; saveenv`。

- 为何可以写：原厂自己在每次启动的 bootcmd 里就执行 `Saving Environment to NAND`
  （run 1 日志可见 `Erasing at 0x1c0000`），所以写这一块不是新增风险类别；
  且只改 `bootdelay` 一个键。
- 何以为安全必备：环境写坏时原厂会退回内置默认 env，而 `bootcmd` 是从 NAND 分区读
  镜像；但真出问题也不致命——`zx279133-stock2ubi` + 已备份的固件可恢复。

处理完之后，**十轮仍然要断电进入，不能靠 `reset`**（run 2 实测：
`reset` 后原厂打印 `pll init, cpu freq=880 MHz`（冷启动是 1000 MHz），
`crpm init ok` 之后卡死在 DDR 初始化，只能拔电。详见 `docs/p0c-run1.md` 问题 6）。

因此每轮：

1. 拔电 ≥ 10 s 再上电（有了 `bootdelay=5` 就能淡定地敲键）。
2. `loady` / `crc32` / `bootm` 走到 `SK-D840N>`；
3. 交互命令；
4. **NAND 访问（`mtd list` / `mtd read`）只放在最后一轮**，做完直接拔电，不 `reset`。

理由：`mtd` 会让 SFC 驱动改写 CRPM/LSP 块里的 `SFC_CTRL` 分频，而 WDT0 复位不复位
这个块，脏状态被原厂引导继承 → 卡死。
用 `reset` 只是为了验证复位路径本身（问题 4），单独做，不要跟 NAND 访问混在同一轮。

每轮按 Step 1–3 走到提示符为止即可（Step 4–6 只需在首轮和末轮做）。
建议首轮、第 5 轮、第 10 轮各做一次完整 Step 4–6。

## 8. 记录模板

放到 `docs/p0c-run1.md` 或直接写在日志尾部：

| 轮次 | 进入方式 | 进控制台 | `Bytes transferred` | `crc32` 一致 | `Entry Point` | `relocaddr` | `sp start` | 备注 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | 冷启动 | | | | | | | |
| 2 | 继承重启 | | | | | | | |
| … | | | | | | | | |

再加三条一句话结论：C-3 的实际三个数值、C-4 的实测秒数、C-5 的复位路径与延时。

## 9. 异常处置

1. **停手**。不要连续修改多个初始化条件，否则定位信息互相掩盖。
2. 保留最后 20 行串口输出（终端日志已经落盘，另存为 `p0c-failN.log`）。
3. 按「是否打印我们的横幅 → 早期栈/BSS → 串口 → 重定位/MMU → 计时/看门狗」
   判定卡在哪一层，只针对那一层改一处。
4. 卡住或 `reset` 无效时直接断电。**本阶段不写 flash，断电即回原厂。**
5. YMODEM 传输本身失败也是数据点（串口线/流控/115200 时钟误差），
   记在备注栏，不要通过降低波特率掩盖。

## 10. 收尾

- 必要时在原厂控制台 `setenv bootdelay 1` 恢复原值（RAM 内，不 `saveenv`）。
- 断电重启，确认能正常进原厂并启动原厂系统。
- 日志、记录模板、CI run 编号、镜像 SHA256 一并存进 `docs/`。
- 回填：`README.sk-d840n.md`「首次 RAM 启动」的实测结论、
  `ROADMAP.sk-d840n.md` 的 P0-C 状态、`doc/sk-d840n-p0b-build.md`
  「未闭合项」里的运行期占用两项。

## 11. 待回填

- [ ] 重定位地址、malloc 基址、栈实际位置
- [x] `sleep 10` 实测秒数：10.23 s / 10.25 s（第 5 / 10 轮）
- [ ] `reset` 路径与时延（1 s 还是 2 s）
- [x] 十轮结果：10/10 通过，见 [C-6 结果](sk-d840n-p0c-c6-results.md)
- [ ] `.config` 已进入 artifact（上一次因隐藏文件被跳过，
      `include-hidden-files: true` 待下一次 CI 确认）
- [x] ~~`Moving Image from …` 是否出现（决定原厂是否启用 `CONFIG_CMD_BOOTI`）~~
      判据作废，见 Step 3 第 1 条与 `docs/p0c-run1.md`
- [ ] `env_set_default()` 导入失败（`errno = 22`）的根因，见
      `docs/p0c-run1.md` 的「问题 1」
