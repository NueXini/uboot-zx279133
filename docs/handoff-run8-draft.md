# Run 8 交接：rung D 得到 880 MHz，三个窗口里只有 1 个寄存器变过

当前镜像 `main` = `0c9f41da`（itb `0x70b78`，crc32 `e548a466`，banner
`U-Boot 2026.07-g0c9f41da4970`）。已跑完 rung A、D、E：

- **rung A（`a447b78d`）：1000 MHz** —— 只做两个时钟门写 + 线时钟分频，`lsp0+0x2c`
  `0x1b` → `0x5b`，复位回来 1000 MHz → 时钟门/分频**无罪**。
- **rung D（`0c9f41da`）：880 MHz** —— `zx sfc save` 打印 `snapshot saved, 448 dwords`，
  `mtd list` 之后 `zx sfc diff` 只有 **1 of 448** 个 dword 不同，`zx sfc restore`
  把它写回（`lsp0+0x2c: 0000005b -> 0000001b`，read back `0x1b`），`reset` 仍是
  **880 MHz** → 这三个窗口里的状态**不是**元凶，(b) 基本排除。
- **rung E：880 MHz**，对照组成立。

下一次上板只需 **B → C**（见第五节）。

日志：`docs/logs/TTL_Run6_1.txt`（rung A）、`docs/logs/TTL_Run8_D.txt`（rung D）。
旧镜像：`a447b78d` = itb `0x70aa8` / crc32 `23a4b47e`。

---

## 一、run 6 / run 7 实测结果

run 6 镜像 `9120a48145cd`（itb `0x6e9b7`，crc32 `d136bb71`），
run 7 镜像 `4c56831207a5`（itb `0x6ed70`，crc32 `33ed941f`）。
日志：`docs/logs/TTL_Rest_wdt.txt`、
`docs/logs/TTL_Rest_nand.txt`、`docs/logs/TTL_Rest_psci.txt`。

| run | 分支 | 关键证据 | 复位后 |
| --- | --- | --- | --- |
| 6 | `wdt` | `reset route 0x0:0x10, 1 s` → `reset through WDT0 (wdt)` | `pll init, cpu freq=880 MHz` → `crpm init ok` 挂死 |
| 6 | `nand` | `SPI-NAND soft reset sent` → `regs after 0xff: lock 0x00 cfg 0x00 status 0x00` | 880 MHz，挂死 |
| 6 | `psci` | 5 个 `-8`：我们自己的 bug，**没有发出任何 SMC**（日志已被 run 7 覆盖，结论来自当时的会话记录） | 不算实测 |
| 7 | `psci` | `reset through PSCI (sysreset type 1)` → 4 个探测 → `calling PS` → ROM banner（`SPI NAND / start read bootloader / non secure boot / Jump`） | 880 MHz，挂死 |
| 8 | `clk on` | `SFC gates open, wire clock 50000000 Hz` → `lsp0+0x2c = 0x00005b` | **1000 MHz**，时钟无罪 |
| 8 | 快照失败后 `reset`（等效 rung E） | `zx sfc save` 静默失败，直接 `mtd list` → `reset` | 880 MHz，挂死 |
| 8 | rung D（`0c9f41da`） | `snapshot saved, 448 dwords` → `mtd list` → `diff`：**1 of 448** → `restore` 写回 `lsp0+0x2c` | 880 MHz，挂死 |

run 7 的 `zx psci`（`mtd list` **前后各一次，输出逐字节相同**）：

```
ZX279133: SMCCC_VERSION returned 0x00000000ffffffff (4294967295, unknown)
ZX279133: PSCI_VERSION returned 0x0000000000010000 (65536, unknown)
ZX279133: PSCI_FEATURES(SYSTEM_RESET) returned 0x0000000000000000 (0, SUCCESS)
ZX279133: PSCI_FEATURES(SYSTEM_RESET2) returned 0x00000000ffffffff (4294967295, unknown)
```

`zx nandfeat show`（`mtd list` 之后）= `lock 0x00 cfg 0x00 status 0x00`，
与 run 6 里 `mtd list` **之前**的值一致。

## 二、这轮排除了什么

1. **复位类型不是原因**：WDT0、0xff 芯片软复位 + WDT0、PSCI `SYSTEM_RESET`
   三条路全是 880 MHz；冷启动、不跑 `mtd list` 的 reset 都是 1000 MHz。
   脏状态能活过一次**固件级**复位，所以它不是「WDT0 漏复位的那些寄存器」。
2. **monitor 活着，`mtd list` 不会弄死它**：`zx psci` 前后完全一致，
   且 `PSCI_FEATURES(SYSTEM_RESET)` = 0（SUCCESS）说明它实现了标准复位。
3. **die 的易失特性寄存器没被我们改动**：`0xa0/0xb0/0xc0` 在 probe 前、
   probe 后、0xff 之后都是 `0x00/0x00/0x00`。
4. **run 6 的 5 个 `-8` 是我们自己的 bug**：`invoke_psci_fn()` 依赖全局
   `psci_method`，本 build 没有 `arm,psci` 节点 → `psci_method` 停在 0 而
   `PSCI_METHOD_SMC` 是 2，每次直接返回 `PSCI_RET_DISABLED`。
   已改为 `zx_smc_call()` 直发 SMC（`board/zte/sk-d840n/smc.S`），
   run 7 证明复位真的发生了。
5. **rung D 排除 (b)**：整窗快照 → 完整 probe → `diff` 只有 **1 of 448** 个 dword 变化，
   就是 `lsp0+0x2c`（`0x1b` → `0x5b`，bit6 = SFC 时钟门）。`topcrm` 的 128 dword 与
   SFC 窗口的 256 dword **一个都没变**。把这一个写回（`read back 0x1b`）后 `reset`
   仍是 880 MHz → 这三个窗口里没有任何脏状态能解释 880。
6. **rung A2（`zx sfc bus`）已被上面一条预测掉，不用跑**：`zx_sfc_probe()` 剩下的动作
   只有 `zx_sfc_stop()` 的 `IRQ_ENABLE=0` / `TRIGGER=0` / 写 STATUS 确认中断，
   而 `diff` 证明 SFC 窗口前后完全一致 —— 说明这三个寄存器本来就是 0，写它们等于空操作。
   所以 A2 的状态与 rung A 相同，必然是 1000 MHz。

## 三、剩下的候选

rung A（1000 MHz）与 rung D（880 MHz）现在只差一件事：**die 流量**。三个寄存器窗口的
状态在 D 里已经被完整还原，所以脏状态要么在 die 里，要么在三个窗口之外。

| | 候选 | 现有证据 | 怎么验 |
| --- | --- | --- | --- |
| (a) | die 内部状态（cache / continuous read / ECC 引擎） | 0xff 只清了特性寄存器；页读从未单独测过；**当前头号嫌疑** | rung B / C |
| (b) | always-on 域寄存器 | **已排除**：448 dword 整窗还原后仍 880（见第二节 5） | — |
| (c) | BL1 读 NAND 的路径被我们改了 | 我们 `OOB size: 128 bytes`，原厂 `OOB size: 64`；`spinand_match_and_init()` 只比 `id[1]=0x92` | rung C 先排除「die 流量」本身，再谈几何 |

## 四、run 8 新增命令（`a447b78d`，只改 `drivers/sysreset/sysreset_zx279133.c`）

| 命令 | 作用 |
| --- | --- |
| `zx sfc clk on` | 只做两个时钟门写（TOPCRM `0x38` BIT(16) + LSP0 `0x2c` BIT(id)\|BIT(4)）+ 线时钟分频，并打印 `lsp0+0x2c`；**完全不碰 die** |
| `zx sfc bus` | `zx_sfc_probe()` 的全部动作（软复位/时钟/片选/CTRL），仍不碰 die |
| `zx sfc dump` | 打印 Session D 那三个窗口（lsp0 `0x10D00000`–`0x10D000FF`、sfc `0x10D0F000`–`0x10D0F3FF`、topcrm `0x10E10000`–`0x10E1001FF`，共 448 dword） |
| `zx sfc save` | 会话初快照（**必须在任何 SFC 访问之前跑**） |
| `zx sfc diff` | 打印与快照不同的寄存器 |
| `zx sfc restore` | 把快照写回 **lsp0 与 topcrm**；SFC 窗口只读，永不写 |
| `zx nand raw on\|off` | 裸 die 访问开关，**默认 off**，标志在 `.data`，reset 后自动回 off |
| `zx nand readid [0..2]` | `0x9f`，三种 (naddr, ndummy) 与 `spinand_id_detect()` 完全一致 |
| `zx nand feat [reg]` | `0x0f`，默认 `0xa0`/`0xb0`/`0xc0` |
| `zx nand setfeat reg val` | `0x1f` |
| `zx nand reset` | `0xff` + 轮询 status |
| `zx nand page n [len]` | `0x13`（行地址 = page）+ `0x03`（列地址 0），默认 2048 B，打印前 32 字节 |

要点：

- 裸 die 命令**不经过 spinand probe、不注册 MTD**，只借 spifc 子设备的
  chip select 与 `max_hz`，所以 OOB 几何完全不参与 —— 这正是把 (a) 与 (c) 分开的手段。
- 每个 `zx nand` 操作前都会探测 SFC 总线（等于把 rung A + A2 一起带上），
  结束时打印 SFC `CTRL`/`STATUS`。
- 寄存器访问范围限定在 Session D 已验证安全的三个窗口；**不读 `0x11000000`**
  （`TTL_SessionE1.txt`：同步 abort）。

## 五、上板 ladder（每个 rung 一次完整 reload）

公共前置（板子在原厂 `=>`）：

```
=> loady 0x84000000                 # 发新的 u-boot-sk-d840n-ram.itb
=> crc32 0x84000000 <新长度>        # 与新产物核对，不对就停手
=> bootm 0x84000000#conf@133
```

| rung | 命令 | 判读 | 状态 |
| --- | --- | --- | --- |
| **A** | `zx sfc clk on` → `reset` | 1000 MHz → 时钟门/分频**无罪**（`lsp0+0x2c` 应显示 `0x1b` → `0x5b`） | ✅ 1000 MHz |
| **D** | `zx sfc save` → `mtd list` → `zx sfc diff` → `zx sfc restore` → `reset` | 1000 MHz → 就是 always-on 域寄存器；880 MHz → 排除 (b) | ✅ 880 MHz，diff 1/448，**排除 (b)** |
| **B** | `zx nand raw on` → `zx nand readid` → `reset` | 1000 MHz → 连 `0x9f` 都会毒化 BL1；880 MHz → 读 ID 之外的步骤 | **下一个跑这个** |
| **C** | `zx nand raw on` → `zx nand page 0` → `reset` | 880 MHz → (a) 坐实（cache / ECC / 连续读）；1000 MHz → 嫌疑转向我们的 OOB 128 几何 (c) | 待做 |
| **E** | `mtd list` → `reset` | 对照，必须仍是 880 MHz | ✅ 880 MHz |

建议顺序 **B → C**。A、D、E 已有结论；原定的 A2（`zx sfc bus`）已被 D 的 diff
预测掉，不用再跑（见第二节 6）。

省时间的一条：WDT0 复位后 DDR 内容仍在 —— run 8 在 1000 MHz 那一轮从原厂 `=>`
直接 `bootm 0x84000000#conf@133`，FIT 的 sha256 校验通过，**不需要重新 `loady`**。
原厂 `=>` 里没有 `zx` 命令（会报 `Unknown command 'zx'`），属正常。

补充（B 与 C 可以同一次 reload 跑完，中间不需要重发镜像）：

```
SK-D840N> zx nand raw on
SK-D840N> zx nand readid          # rung B，三种 mode 都应该打印 c8 92 c8
SK-D840N> reset                   # → 看 pll init 是 1000 还是 880

# 1000 MHz 回来就按任意键拿 =>，直接 bootm 0x84000000#conf@133（DDR 内容还在）
SK-D840N> zx nand raw on
SK-D840N> zx nand page 0          # rung C，一次 0x13 + 一次 0x03
SK-D840N> reset                   # → 880 就是 die 流量坐实
```

如果 C 也是 1000 MHz，先补一条证据再改代码：`zx sfc dump`（在任何 SFC 访问之前）
必须显示 SFC 窗口不是全 0 —— D 里 SFC 那 256 个 dword 一个都没变，这只有在
`IRQ_ENABLE`/`TRIGGER`/`STATUS` 本来就是 0 时才成立，得亲眼确认一次。

## 六、每一步必须留的证据

| 看什么 | 判定 |
| --- | --- |
| `ZX279133: SFC gates open, wire clock ... Hz` + `lsp0+0x2c = ...` | rung A 真的只做了门控/分频 |
| `ZX279133: SFC bus probed, raw access at ... Hz` | 裸 die 通道建立成功 |
| `ZX279133: 0x9f mode 0: c8 92 c8 ...` | 读 ID 与原厂一致（`c8-92-c8`） |
| `ZX279133: page 0, 2048 bytes: ...` | 页读成功，前 32 字节内容 |
| `ZX279133: SFC CTRL ... STATUS ...` | 每笔操作后控制器回到 idle |
| `zx sfc diff` 的输出 | 与 Session D 的「只有 bit6 变了」对照 |
| `pll init, cpu freq=1000 MHz` / `880 MHz` | 问题 6 是否复现 |
| `Hit any key to stop autoboot:  0` | 复位回 1000 MHz 时必须狂按键盘拿回 `=>` |

## 七、风险与禁止事项

- **不读 `0x11000000`**（MMU 窗口外，同步 abort）。
- `zx sfc restore` 会写 lsp0 与 topcrm（可能影响时钟/复位相关位），只在 rung D 用，
  且用完立刻 reset，不要接着跑别的实验。
- `zx nand raw` 默认 off；忘开会被拒绝并提示，不会误发 die 流量。
- `SK-D840N>` 提示符与环境变量都不跨 reset（env 是 `nowhere`），
  但 **DDR 内容跨 WDT0 复位存活**：run 8 在 1000 MHz 那一轮直接从原厂 `=>`
  `bootm 0x84000000#conf@133`，FIT sha256 校验通过，不用重新 `loady`。
  换了新镜像就必须重发一次。
- 复位回 1000 MHz 会自动进原厂 Linux，必须在 `Hit any key to stop autoboot:  0`
  那一行按键；880 MHz 挂死只能拔电冷启动（冷启动 100% 是 1000 MHz，
  flash 未被写）。

## 八、未决事项

1. **参数页 dump 仍未做**：`esmt.c` 里没有 `0x92` 条目（只有 `0x24`、
   `0x01,0x7f`、`0x11,0x7f`、`0x51,0x7f`），我们落到的
   `GD5F2GM7UExxG`（`gigadevice.c:470-472`，OOB 128）与原厂 OOB 64 不一致，
   几何来源未定案 —— 不要凭记忆改驱动。
2. **BL1 在 DDR init 之前读的低地址状态**仍未定位。rung D 已把三个窗口
   （lsp0 / sfc / topcrm，448 dword）整窗还原过，仍 880 MHz，所以下一版若
   还要继续找寄存器，候选只能是**窗口外**的块：OCM、安全域共享内存、更宽的
   CRPM、DDR 控制器/PHY。但要先评估 abort 风险，逐窗口小步试。
3. 连续读（`spinand_cont_read_enable()`，`core.c:226`）只在
   `spinand_mtd_continuous_page_read()`（`core.c:783`）里用，probe 不碰；
   rung C 若 880 MHz，可再加 `zx nand page` 的连续读变体。
4. `nand` 分支（0xff + WDT0）目前只是实验路径，**不要**写进正式复位流程。
5. **880 MHz 与挂死是两件事，别混**：BL1 自己打 `pll init, cpu freq=880 MHz`
   说明它在 DDR init 之前就选了错的 PLL，挂死在 `crpm init ok` 之后（1000 MHz
   的日志下一行是 `DDR3 8bit 1600 Mbps`）。所以 880 是「BL1 读了错的配置」的
   指纹，而不是 DDR 本身的问题 —— 也正因此嫌疑指向 BL1 读 NAND 拿到的内容。

## 九、run 8 的 `zx sfc save` bug（已修，`0c9f41da` 上板验证）

现象（`a447b78d`）：`SK-D840N> zx sfc save` **一行输出都没有**，接着
`zx sfc diff` / `restore` 都报 ``nothing saved, run `zx sfc save` first``。

根因（两层）：

1. `arch/arm/dts/zx279133-skyworth-sk-d840n.dts` 里 `topcrm: syscon@10e10000`
   的 `reg` 只有 `0x60`（24 dword），而 `drivers/sysreset/sysreset_zx279133.c`
   的 `ZX_TOPCRM_DWORDS` 是 128（`0x200`）。syscon 的 regmap 对 DT range 之外的
   offset 直接返回 `-ERANGE`（`drivers/core/regmap.c` 的 `regmap_raw_read_range()`：
   `offset + val_len > range->size`），所以快照在读了 64 + 256 + 24 = 344 个 dword
   之后就在 topcrm+0x60 处失败。
2. `zx_windows_save()` 把 `ret` 原样返回、**不打印**；`do_zx_sfc()` 也只把失败
   变成 `CMD_RET_FAILURE`。两者都不说话，于是表现为“静默成功”。

修法：

- DT 把 `topcrm` 扩到 `0x200`，与 Session D 实测可读的窗口
  （`0x10E10000`–`0x10E1001FF`）对齐；`topcrm_wdt`（`0x10e10208`）不重叠。
- `zx_windows_setup()` 新增运行时夹紧：用 `map->ranges[0].size / 4` 与实际
  `dwords` 比较，DT 不够宽就打印
  `ZX279133: <name> window is N dwords in the DT, expected M` 并按 DT 夹紧，
  不再让 save 死在半路。
- `zx_window_read()` 自己打印
  `ZX279133: <name>+<off> unreadable (<ret>)`，`dump` 里重复的那行删掉；
  `zx_windows_save()` 失败时额外打印 `snapshot aborted after N dwords`。

`0c9f41da` 上板后这条判据已满足：`zx sfc save` 打印
`ZX279133: snapshot saved, 448 dwords`，`diff` 给出 `1 of 448`，`restore` 能写回并
读回。**看不到 `448 dwords` 就不要 `mtd list`。**
