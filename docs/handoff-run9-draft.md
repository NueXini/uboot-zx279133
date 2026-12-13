# Run 10 交接（历史）：H5 rung 0/1/2 未解决复位挂死

> **最新状态见 [NAND 复位阻塞与候选修复](sfc-reset-status.md)。** 工作区已加入片选路由
> 未变化时不写共享寄存器的候选补丁，尚未编译或上板。本文保留当时的实验推理；
> “所有时序都排除”“唯一剩余差异”“880 必然是配置读错”等表述并未被日志充分证明。
> 第六节强加 dummy 的补丁建议已撤回：三种 READID 协议是 NAND core 正常探测流程，
> mode 0 的首字节 `ff` 本身不能证明 SFC 有固定流水延迟。

> 文件名沿用 `handoff-run9-draft.md`：run 9 的 issue 交接就指向这个路径，内容已更新到
> run 10。

## 零、一句话结论

run 9 把毒化夹到了「同样的事务，手工 1000、驱动 880」，当时的解释是**时间尺度**。
run 10 的 H5 rung 0/1/2 把这个解释打掉了：

> **`CTRL=1` 之后的时间尺度与毒化无关。** 把 `zx_sfc_pio()` 推迟 100 ms（rung 1）、
> 把 `zx_sfc_stop()` 推迟 100 ms（rung 2），各跑一次，**两次都是 880**；
> 驱动原样（rung 0）也是 880。

于是剩下的差异不再是「多久」，而是「**事务之前多了一次写**」：

> `zx_sfc_exec_op()` 在写描述符之前对 `0x10d0002c`（SFC 时钟门/分频寄存器）做一次
> `regmap_update_bits()`（`zx279133_sfc.c:254-259`，来自 DT
> `zte,spi-chipselect = <&lsp0_syscon 0x2c 0x20000000>`）。
> **H4a 根本没写这个寄存器**（`zx sfc bus` 把它留在 `0x5b` 就开事务）；**H2d 写了，
> 但离 `TRIGGER=1` 有 100 ms 以上**。这两个维度从未被分开测过。

下一个实验（rung 4/5）：`zx_skip_cs_map=1` 跳过这次 RMW、`zx_pre_desc_ms=100` 把
RMW 与 `TRIGGER=1` 拉开。旋钮已提交、待重编。

## 零之一、H5 三个 rung 的硬数据

| rung | 旋钮 | 复刻的节奏 | 复位 | 日志 |
| --- | --- | --- | --- | --- |
| 0 | `pio=0 stop=0` | pio 飞行中 + stop 立刻（驱动原样） | **880** | `docs/logs/H5_0.txt` |
| 1 | `pio=100 stop=0` | pio 推迟 100 ms + stop 立刻 | **880** | `docs/logs/H5_1.txt` |
| 2 | `pio=0 stop=100` | pio 飞行中 + stop 推迟 100 ms | **880** | `docs/logs/H5_2.txt` |

三个 rung 的镜像身份都是 `## Total Size = 0x00070be0` / `crc32 ... ==> 80d57c35`，
`zx nand readid 2` 都是 `c8 92 c8 92 c8`。rung 0 同时证明「多了两个 `env_get_ulong()`
的镜像（默认 0）行为与 run 8 完全一致」。

run 9 的两条证据仍然成立，但解读要改：

- **H3**：驱动 mode 2（1 填充字节，`MODE=0x06`/`FORMAT=0x1000`，与干净的 H2d 逐位相同）
  → **880**，ID 却**完全正确**（`c8 92 c8 92 c8`）⇒ 填充字节理论死亡；毒化不是数据错误。
- **H4a**：手工复刻驱动的全部**非时序**行为（5 字节读满、完整 `zx_sfc_stop()` ack
  序列、`ADDRESS` 也写）→ **1000**。当时读成「只剩时序」；rung 1/2 证明时序无罪后，
  正确的读法是：**H4a 少了一次写（`0x10d0002c`）**，而那次写恰好是唯一的差别。

---

## 一、当前状态

| | |
| --- | --- |
| 分支/镜像 | `main` = run 10 交接提交；上板用的是 run 9 的 `a7c35afe` |
| itb 长度 | `0x70be0`（`## Total Size = 0x00070be0 = 461792 Bytes`） |
| crc32 | `80d57c35` |
| banner | `U-Boot 2026.07-ga7c35afecb66 (Dec 06 2026 - 07:42:13 +0000)` |
| 上一版镜像 | `0c9f41da` = itb `0x70b78` / crc32 `e548a466`（run 8） |
| 复位方式 | `reset` → `reset route 0x0:0x10, 1 s` → `reset through WDT0 (wdt)`（`drivers/sysreset/sysreset_zx279133.c`） |
| 判据 | `pll init, cpu freq=1000 MHz` → 干净；`880 MHz` → 毒化，随后 `crpm init ok` 之后挂死 |
| 工作区 | 干净（`zx_skip_cs_map` / `zx_pre_desc_ms` 两个新旋钮已提交，等重编） |

冷启动（拔电 ≥10 s）**100% 是 1000 MHz**，flash 全程未被写。
`5ae69392` 之后 `docs/handoff-run8-draft.md` 有一版未提交的重写，它已在本轮被改写并
重命名为 `docs/handoff-run9-draft.md`（即本文件）。

> 全文的行号以 `0c9f41da` 为准。工作区里那版 H5 旋钮补丁会让
> `drivers/spi/zx279133_sfc.c` 的行号整体后移约 15 行，引用前先 `git stash` 或
> 用 `git show 0c9f41da:<path>` 核对。

---

## 二、run 8 ladder（18 rung，历史）

| rung | 命令要点 | 复位后 | 结论 |
| --- | --- | --- | --- |
| A | `zx sfc clk on`（只写两个时钟门 + 分频，`lsp0+0x2c` `0x1b`→`0x5b`） | **1000** | 时钟门/分频无罪 |
| A2 | `zx sfc bus`（`zx_sfc_probe()` 全流程，含 `zx_sfc_stop()`，不碰 die） | **1000** | 控制器 probe 无罪 |
| B | `zx nand raw on` → `zx nand readid`（mode 0/1/2 全跑） | **880** | 真实事务就够毒化 |
| B2 | `save` → `dump` → `diff`(`0 of 448`) → `readid` → `diff`(`1 of 448`) | 未复位 | SFC 窗口读回没有判别力（第八节） |
| C | `zx nand page 0`（一次 `0x13` + 一次 `0x03`） | **880** | 与命令字无关 |
| D | `save` → `mtd list` → `diff`(`1 of 448`) → `restore`（写回 `lsp0+0x2c`） | **880** | 三个窗口里的状态不是元凶 |
| E | `mtd list` 对照 | **880** | 对照成立 |
| F | **原厂 `=>`**：`nand read 0x84000000 0x4200000 0x20000` → `reset` | **1000** | 平台无罪，**(e) 排除** |
| G | `zx sfc bus` → `mw.l 0x10d0002c 1b`→`5b` → `zx nand page 0` → `mw.l ... 1b` → `reset` | **880** 挂死 | 复位边沿不是原因，**(f) 排除** |
| H1 | `zx sfc bus` → 写 `IRQ_ENABLE`/`CFG`/`MODE`/`FORMAT`/`LENGTH`/`COMMAND`，**漏了 `TRIGGER=1`** | **1000** | ⚠️ **无效 rung**：没写 `TRIGGER=1`，所有描述符写入被硬件丢弃（第八节 8.2），等于什么都没做 |
| H1b | 同 H1；复位后在**原厂 `=>`** 上 `mw.l 0x10d0f008 1` → `mw.l 0x10d0f028 0x37` → 读回 **`0x37`** | 1000 | 反证 `TRIGGER=1` 才会打开描述符窗口 |
| H1c | `zx sfc bus` → `IRQ_ENABLE=0` → `TRIGGER=1` → `COMMAND=0x9f` → `CFG=0x1c440` → `MODE=6` → `FORMAT=0x1000` → `LENGTH=4` → `IRQ_STATUS=0xff` → `IRQ_ENABLE=0x37` → `CTRL=1` → 读 FIFO | **1000**，ID = `c8 92 c8 92 c8` | 手工全事务干净 |
| H1e | H1c + 收尾 `TRIGGER=0`（整块归零） | **1000** | 收尾方式无关 |
| H2 | `zx nand readid`（mode 0 → `ff c8 92 c8 92`，mode 1/2 → `c8 92 c8 92 c8`）→ `reset` | **880** | 0 填充字节的读法错位一字节 |
| H2b | `zx sfc save` → `zx nand readid 0` → `diff`(`1 of 448`) | **880** | 毒化时寄存器窗口与干净时一致 |
| H2c | `zx sfc bus` → `mw.l 0x10d0002c 0x1b`（分频 2→1，回到 100 MHz）→ `zx nand readid 0` → `ff c8 92 c8 92` | **880** | **频率不是变量** |
| H2d | `zx sfc bus` → `mw.l 0x10d0002c 0x1b` → **手工**全事务（`MODE=6`/`FORMAT=0x1000`） | **1000** | **probe + 时钟写 + 手工事务 = 干净** |
| H2e | 不 probe，直接手工全事务（与 H2d 同参数） | **1000** | 复现 H2d |

日志：`docs/logs/TTL_Run8_{A2,B,B2,C,D,F,G,H1,H1b,H1c,H1e,H2,H2b,H2c,H2d,H2e}.txt`。

---

## 三、run 9：H3 与 H4a，把「填充字节」和「寄存器内容」一起排除

### 3.1 H3 —— 驱动的 1 填充字节事务（决定性反证）

日志 `docs/logs/TTL_Run8_H3.txt`。

```
=> loady 0x84000000          → ## Total Size = 0x00070b78 = 461688 Bytes
=> crc32 0x84000000 0x70b78  → e548a466
=> bootm 0x84000000#conf@133 → 1000 MHz 冷启动 → SK-D840N>

SK-D840N> zx nand raw on
ZX279133: raw NAND access on
SK-D840N> zx nand readid 2
ZX279133: SFC bus probed, raw access at 50000000 Hz
ZX279133: 0x9f mode 2: c8 92 c8 92 c8
ZX279133: SFC CTRL 0x000000 (idle), status 0x000000
SK-D840N> reset
ZX279133: reset through WDT0 (wdt)

pll init, cpu freq=880 MHz
crpm init ok
（挂死）
```

三个要点：

1. **ID 完全正确**（`c8 92 c8 92 c8`）。die 与控制器握手正常，没有「慢一个字节」。
   ⇒ 原第四节那套「控制器提前拉高 CS、die 停在中间态」的**机制解释作废**。
2. **`MODE=0x06` / `FORMAT=0x1000` 与干净的 H2d 逐位相同**，却 880。
   ⇒「唯一差别是填充字节」这句话不能再写。
3. 收尾 `SFC CTRL 0x000000 (idle)`、`status 0x000000`，与 H4a 一致。
   ⇒ 毒化留下的不是可读的寄存器状态（这也解释 rung D 为什么还原 448 dword 没用）。

confound 记一笔：H3 跑在 **50 MHz**（`zx sfc bus` 把 `lsp0+0x2c` 留成 `0x5b`），
H2d 手工写回了 `0x1b`/100 MHz。但 H2c 已经在 100 MHz 下用驱动毒化过，频率不是变量。

### 3.2 H4a —— 手工复刻驱动的全部非时序行为

日志 `docs/logs/H4a.txt`。目标：把 D3（FIFO 只读到 5 字节就停）和 D4
（`zx_sfc_stop()` 的完整 ack 序列）也搬到手工侧。

```
SK-D840N> zx sfc bus                     # 不写 0x2c，停在 50 MHz，与 H3 对齐
ZX279133: SFC bus probed, no die traffic
SK-D840N> mw.l 0x10d0f028 0x00000000     # IRQ_ENABLE=0
SK-D840N> mw.l 0x10d0f008 0x00000001     # TRIGGER=1
SK-D840N> mw.l 0x10d0f020 0x0000009f     # COMMAND
SK-D840N> mw.l 0x10d0f00c 0x0001c440     # CFG
SK-D840N> mw.l 0x10d0f010 0x00000006     # MODE   = DATA_IN|DUMMY
SK-D840N> mw.l 0x10d0f014 0x00001000     # FORMAT = 1 字节 dummy
SK-D840N> mw.l 0x10d0f01c 0x00000000     # ADDRESS（驱动会写，H2d/H1e 没写）
SK-D840N> mw.l 0x10d0f018 0x00000004     # LENGTH=4
SK-D840N> mw.l 0x10d0f030 0x000000ff     # IRQ_STATUS=0xff
SK-D840N> mw.l 0x10d0f028 0x00000037     # IRQ_ENABLE=0x37
SK-D840N> mw.l 0x10d0f004 0x00000001     # CTRL=1
SK-D840N> md.l 0x10d0f038 1              # 10d0f038: 92c892c8
SK-D840N> md.l 0x10d0f038 1              # 10d0f038: 000000c8   ← 第 5 字节
SK-D840N> md.l 0x10d0f030 1              # 10d0f030: 00000001
SK-D840N> md.l 0x10d0f000 0xe            # 0x00–0x34，避开 0x38 的 FIFO
10d0f000: 01040000 00000000 00000003 00010440
10d0f010: 00000006 00001000 00000004 00000000
10d0f020: 0000009f 00000889 00000037 00000081
10d0f030: 00000001 00100020
SK-D840N> mw.l 0x10d0f028 0x00000000     # ── 以下复刻 zx_sfc_stop()
SK-D840N> md.l 0x10d0f02c 1              # 10d0f02c: 00000081
SK-D840N> mw.l 0x10d0f030 0x00000001     # ack 读到的 IRQ_STATUS
SK-D840N> mw.l 0x10d0f008 0x00000000     # TRIGGER=0
SK-D840N> md.l 0x10d0f02c 1              # 10d0f02c: 00000000
SK-D840N> md.l 0x10d0f030 1              # 10d0f030: 00000000
SK-D840N> mw.l 0x10d0f030 0x00000000     # ack
SK-D840N> md.l 0x10d0f004 1              # 10d0f004: 00000000  (wait_idle)
SK-D840N> md.l 0x10d0f02c 1              # 10d0f02c: 00000000
SK-D840N> reset

pll init, cpu freq=1000 MHz              ← 干净
```

读法：

- **5 字节读满**（`92c892c8` + `000000c8`）→ 第 5 字节本来就在 FIFO 里，驱动只读 4 个
  也不会丢数据。**D3 排除**。
- **完整 ack 序列**照 `zx_sfc_stop()` 逐条复刻 → **D4 排除**。
- 回读与 H2d 逐字一致：`CTRL=0`、`TRIGGER=3`（写 1 读回 3）、`CFG=0x00010440`
  （写 `0x1c440` 读回，bit14/15 被丢弃）、`MODE=6`、`FORMAT=0x1000`、`LENGTH=4`、
  `COMMAND=0x9f`、`IRQ_ENABLE=0x37`、`STATUS=0x81`、`IRQ_STATUS=1`、
  `FIFO_STATUS=0x00100020`。

⇒ **H3 与 H4a 是同一个 op、同一组寄存器、同一串写，一个 880 一个 1000。**
差的只有时间。

---

## 四、驱动比手工多做的事，逐条排除

| # | 差异 | 位置 | 结论 |
| --- | --- | --- | --- |
| D1 | `lsp0+0x2c` 的 regmap RMW 清 BIT(29) | `drivers/spi/zx279133_sfc.c:254-259`、`arch/arm/dts/zx279133-skyworth-sk-d840n.dts:145` | **改为头号嫌疑（原「排除」作废，见 §5.4）**：原判据只比了「写入值相同」，漏了「热路径上多了一次对时钟寄存器的写」；H4a 根本没写这个寄存器，H2d 写了但它离 `TRIGGER=1` 有 100 ms 以上 |
| D2 | `zx_sfc_wait_idle()` 起手轮询 CTRL | `:244` | **排除**：只读，且 `zx_sfc_stop()` 里本来就有；A2 干净 |
| D3 | FIFO 只读到恰好 `data.nbytes` | `zx_sfc_pio()` `:114-166` | **排除（H4a）**：手工读满 5 字节仍 1000 |
| D4 | `zx_sfc_stop()` 的完整 ack 序列 | `:94-116` | **排除（H4a）**：手工逐条复刻仍 1000 |
| D5 | **时间尺度**：`CTRL=1` 后 µs 级轮询 `FIFO_STATUS`、飞行中读 `FIFO`、最后一个时钟后 ~1 µs 写 `TRIGGER=0` | `zx_sfc_pio()` `:119-171`、`zx_sfc_exec_op()` `:301-310` | **排除（H5 rung 1/2）**：pio 推迟 100 ms、stop 推迟 100 ms 各跑一次，都是 880 |

顺带确认：`spi_claim_bus` → `dm_spi_claim_bus` → `spi_set_speed_mode` 只在
`speed != spi->speed` 时调用一次，而 `zx_sfc_set_speed()`（`:321`）与
`zx_sfc_set_mode()`（`:329`）**都是纯检查，不写任何寄存器**。所以 DM 层也不是变量。

> 行号以当前 HEAD 为准（比 run 9 的 `a7c35afe` 多 8 行、比 `0c9f41da` 多 23 行）：
> `zx_sfc_stop()` `:95`、`zx_sfc_pio()` `:134`、`zx_sfc_set_speed()` `:321`、
> `zx_sfc_set_mode()` `:329`。

---

## 五、下一步：H5，2×2 矩阵（**不需要重编**）

### 5.0 旋钮已经在 run 9 的镜像里

`399e789f` 的两个旋钮已经编进 run 9 的 CI artifact（`a7c35afe`，
`bytes 461792, hex 0x70be0, crc32 0x80d57c35`，比 run 8 的 `0x70b78` 多 104 字节）。
`zx nand readid 2` 的路径是 `zx_nand_op_readid()` → `spi_mem_exec_op()`
（`drivers/spi/spi-mem.c:291`）→ `zx_sfc_mem_ops.exec_op`
（`drivers/spi/zx279133_sfc.c:410`）→ `zx_sfc_exec_op()`，两个旋钮正好落在
`zx279133_sfc.c:295`（`CTRL=1` 之后）与 `:304`（`zx_sfc_stop()` 之前）。
env 是 RAM 环境，`setenv` 当场生效，所以 H5 **不用重建**：一次 `loady` 就能跑完
四个 rung。

### 5.1 补丁（已提交 `399e789f`）

`drivers/spi/zx279133_sfc.c`：

```c
#include <env.h>			/* 放在 <dm/read.h> 之后 */

/*
 * Experiment only, defaults to zero: the manual register rungs are hundreds of
 * milliseconds apart because a human types them, while exec_op polls the FIFO
 * and releases the chip select within microseconds of the last clock.  These
 * two knobs reproduce that pacing without a rebuild per rung.
 */
static void zx_sfc_exp_delay(const char *name)
{
	ulong ms = env_get_ulong(name, 10, 0);

	if (ms)
		mdelay(ms);
}
```

两个插点：

- `:279` 之后（`zx_sfc_write(sfc, ZX_SFC_CTRL, ZX_SFC_CTRL_START);` 下一行）：
  `zx_sfc_exp_delay("zx_pre_pio_ms");`
- `:288` 之前（`stop_ret = zx_sfc_stop(sfc);` 上一行）：
  `zx_sfc_exp_delay("zx_pre_stop_ms");`

默认 0，行为与 `0c9f41da` 完全一致；env 是 RAM 环境，`setenv` 当场生效，`reset` 后
失效，不会污染下一次。

`mdelay` 由 `<linux/iopoll.h>` 间接带入的 `<linux/delay.h>` 提供。

**这两个旋钮是临时的**：H5 定案后，真正的修复提交里必须把它们连同
`zx_sfc_exp_delay()` 一起删掉，不要留在正式驱动里。

### 5.2 上板矩阵（每 rung 一次 `reset`）

第一次：冷启动 → `loady 0x84000000` → `crc32 0x84000000 0x70be0`（应为 `80d57c35`）
→ `bootm 0x84000000#conf@133`。之后每个 rung 都从 1000 MHz 的 U-Boot 起
（DDR 活着，**不必重新 `loady`**），打完 `reset` 看下一次 banner。

```
# rung 0：驱动原样（应 880）
SK-D840N> setenv zx_pre_pio_ms 0 ; setenv zx_pre_stop_ms 0
SK-D840N> printenv zx_pre_pio_ms zx_pre_stop_ms
SK-D840N> zx nand raw on
SK-D840N> zx nand readid 2
SK-D840N> reset

# rung 1：P=100 S=0
SK-D840N> setenv zx_pre_pio_ms 100 ; setenv zx_pre_stop_ms 0
SK-D840N> zx nand raw on
SK-D840N> zx nand readid 2
SK-D840N> reset

# rung 2：P=0 S=100
SK-D840N> setenv zx_pre_pio_ms 0 ; setenv zx_pre_stop_ms 100
SK-D840N> zx nand raw on
SK-D840N> zx nand readid 2
SK-D840N> reset

# rung 3：P=100 S=100（应 1000，交叉验证 H4a）
SK-D840N> setenv zx_pre_pio_ms 100 ; setenv zx_pre_stop_ms 100
SK-D840N> zx nand raw on
SK-D840N> zx nand readid 2
SK-D840N> reset
```

`printenv` 在 rung 0 里做一次就够：它只证明 `setenv` 生效，**不能**证明旋钮编进了镜像
（没编进去时 `setenv` 同样成功）。旋钮是否生效由 rung 3 = 1000 来证明。

| # | P | S | 复刻的是 | 若 **1000** 说明 |
| --- | --- | --- | --- | --- |
| 0 | 0 | 0 | 驱动原样 | 基线，应 **880**（先确认新 build 仍复现） |
| 1 | 100 | 0 | 等传输彻底结束后才碰 FIFO，但 `TRIGGER=0` 仍然快 | **「飞行中读 FIFO / `FIFO_STATUS`」是元凶** |
| 2 | 0 | 100 | FIFO 仍然飞行中读，但晚 100 ms 才拉 CS | **「最后一个时钟后太快写 `TRIGGER=0`」是元凶** |
| 3 | 100 | 100 | 完全等同手工节奏 | 应 **1000**（交叉验证 H4a） |

### 5.3 判读

- **#1 = 1000、#2 = 880** → 修 `zx_sfc_pio()` 的位置：改成先 `readl_poll` 到
  `IRQ_STATUS & ZX_SFC_IRQ_ALL`，再进 `zx_sfc_pio()`。这是唯一与 Linux 可能存在的
  顺序偏差。
- **#1 = 880、#2 = 1000** → 修收尾：`TRIGGER=0` 必须晚于「die 结束最后一个时钟」，
  要找可轮询的完成位，不能用 `mdelay` 硬顶。
- **#1 和 #2 都 1000** → 两者各自都能消除毒化，取「先等完成再读 FIFO」这条更常规的
  修法。
- **#1 和 #2 都 880、#3 = 1000** → 需要两个条件同时满足，回到 H4a 逐项减
  （H4a 少的是 `FIFO_STATUS` 轮询本身）。
- **#3 也 880** → 手工复刻不忠实，先别改驱动，回头查 `zx_nand_slave()`
  （`sysreset_zx279133.c:793`）与 `zx sfc bus` 的差异。

> **rung 1 = 880 之后的分支表修订**（`H5_1.txt`）：上表前两条已作废。rung 1 里
> `CTRL=1` 之后等了 100 ms 才进 pio，`TRIGGER=0` 距最后一个时钟也 ≥100 ms，仍然 880
> ⇒「飞行中读 FIFO / 轮询 `FIFO_STATUS`」和「`TRIGGER=0` 太早于最后一个时钟」
> **单独都不成立**。
>
> **rung 2 = 880 之后再次修订**（`H5_2.txt`）：P=0 保留飞行中读、S=100 把 `TRIGGER=0`
> 推后 100 ms，仍然 880 ⇒「读完 FIFO 后 µs 级就写 `TRIGGER=0`」也**不成立**。
>
> 结论：`CTRL=1` 之后的**任何**节奏假设全灭——pio 早、pio 晚、stop 早、stop 晚、
> 两者都晚，四种组合里已测三种（0/0、100/0、0/100）全部 880。毒化不在「事务里做了什么、
> 间隔多久」，而在「事务**之前**还有一次 H4a 从未复现的写」。

### 5.4 rung 2 之后：`lsp0+0x2c` 的 per-op RMW 是唯一剩下的动作

`zx_sfc_exec_op()` 在写描述符**之前**还做了一件事（`zx279133_sfc.c:254-259`）：

```c
if (sfc->chipselect_map) {
	ret = regmap_update_bits(sfc->chipselect_map, sfc->chipselect_offset,
				 sfc->chipselect_mask, 0);
```

`chipselect_offset` / `chipselect_mask` 来自 DT
`arch/arm/dts/zx279133-skyworth-sk-d840n.dts:145` 的
`zte,spi-chipselect = <&lsp0_syscon 0x2c 0x20000000>` ⇒ **每次 `exec_op` 都会对
`0x10d0002c`（SFC 时钟门/分频寄存器）做一次 read-modify-write**，而这次写就在
`IRQ_ENABLE=0`/`TRIGGER=1` 前几个 µs。

原第四节 D1 行的排除是**错的**：它比的是「写入值相同（`0x1b`/`0x5b`，bit29 本就是 0）」，
而没算「**在热路径上多了一次对时钟寄存器的写**」。H4a 根本没写 `0x10d0002c`
（`zx sfc bus` 把它留在 `0x5b` 就走了）；H2d 写了，但是人手节奏、离 `TRIGGER=1` 有
100 ms 以上。所以「写这个寄存器」与「写完隔多久再开事务」这两件事从未被分开测过。

工作区已加两个旋钮（**未提交**，默认 0、行为与 `a7c35afe` 一致）：

| 旋钮 | 位置 | 作用 |
| --- | --- | --- |
| `zx_skip_cs_map` | `zx279133_sfc.c:254` | `1` = 跳过这次 RMW（寄存器本来就是 bit29=0，跳过安全） |
| `zx_pre_desc_ms` | `zx279133_sfc.c:260` | RMW 之后、`IRQ_ENABLE=0` 之前等 N ms |

一次重编后的判读（每个 rung 一条冷启动 + `loady`，旧三个旋钮保持 0）：

| rung | 旋钮 | 若 **1000** 说明 |
| --- | --- | --- |
| 4 | `zx_skip_cs_map=1` | 毒化就是这次**写**本身 |
| 5 | `zx_pre_desc_ms=100` | 写本身无罪，是「写完 µs 级就开事务」 |
| 6 | `zx_skip_cs_map=1` + `zx_pre_desc_ms=100` | 交叉验证 |

- rung 4 = 1000、rung 5 = 880 → 修法：`chipselect` 只在 probe 里写一次，不要每次 op 都写。
- rung 4 = 880、rung 5 = 1000 → 修法：写完时钟寄存器要等一拍（可轮询的稳定位优先）。
- rung 4 和 5 都 880 → 回到 H4a 逐项减（下一步就是 `zx_nand_slave()` 与 `zx sfc bus`
  的差异，即 `sysreset_zx279133.c:793`）。

### 5.5 结果记录

| rung | P | S | 镜像 | `zx nand readid 2` | 复位后 | 日志 |
| --- | --- | --- | --- | --- | --- | --- |
| 0 | 0 | 0 | `0x70be0` / `80d57c35` | `c8 92 c8 92 c8` | **880** | `docs/logs/H5_0.txt` |
| 1 | 100 | 0 | `0x70be0` / `80d57c35` | `c8 92 c8 92 c8` | **880** | `docs/logs/H5_1.txt` |
| 2 | 0 | 100 | `0x70be0` / `80d57c35` | `c8 92 c8 92 c8` | **880** | `docs/logs/H5_2.txt` |
| 3 | 100 | 100 | | | | |

rung 0（`H5_0.txt`）把三件事同时固定住了：镜像身份 `## Total Size = 0x00070be0` /
`crc32 ... ==> 80d57c35`；`printenv` 读到 `zx_pre_pio_ms=0` / `zx_pre_stop_ms=0`；
`readid 2` 仍是 `c8 92 c8 92 c8`，`reset` 后仍是 `pll init, cpu freq=880 MHz`
⇒ 加了两个旋钮的新镜像（默认 0）**行为与 run 8 完全一致**，基线成立。

### 5.6 验收

改完 `zx_sfc_pio()` / 收尾顺序后，用**同两条命令**验收：

1. `zx nand readid 2` 的 ID 仍是 `c8 92 c8 92 c8`；
2. `reset` 后是 `pll init, cpu freq=1000 MHz`。

---

## 六、独立真 bug：`0x9f` 的 mode 0 少一个填充字节（**不是**毒化原因）

这条仍然要修，但它**与 880 MHz 无关**——H3 已经证明 ID 正确也照样毒化。

`zx_nand_op_readid()`（`drivers/sysreset/sysreset_zx279133.c:896-948`，三条 op 在
`:915`/`:920`/`:925`）的三种 mode 实测（`TTL_Run8_H2.txt`）：

| mode | `(naddr, ndummy)` | 填充字节总数 | `MODE`/`FORMAT` | 读回 ID |
| --- | --- | --- | --- | --- |
| 0 | `(0, 0)` | **0** | `0x02` / `0x0000` | **`ff c8 92 c8 92`** ✗ |
| 1 | `(1, 0)` | 1 | `0x12` / `0x0000` | `c8 92 c8 92 c8` ✓ |
| 2 | `(0, 1)` | 1 | `0x06` / `0x1000` | `c8 92 c8 92 c8` ✓ |

判据：填充字节总数为 1 就正确，为 0 就整体错后一字节；地址字节和 dummy 字节等价
⇒ 控制器/器件有**固定 1 字节流水延迟**。

`SPINAND_READID_1S_1S_1S_OP(0, 0, ...)` 正是「0 填充字节」那一种。修法（在
`zx_sfc_exec_op()` 的 `MODE`/`FORMAT` 计算里补）：

```c
if (op->data.nbytes && op->data.dir == SPI_MEM_DATA_IN &&
    !op->addr.nbytes && !op->dummy.nbytes) {
	mode |= ZX_SFC_MODE_DUMMY;
	format |= 1 << 12;		/* 1 个整字节 dummy，同 whole << 12 */
}
```

约束：

- 只改编码，不改时序、不改 `zx_sfc_pio`、不改时钟。
- 注释必须写明「ZX279133 的 SFC 有固定 1 字节流水延迟，这是与 Linux 的已知偏差」，
  否则下一个人会把它当 bug 改回去。
- 条件写的是「data-in 且无地址无 dummy」，目前只有 `0x9f` 命中；加新 op 时要重新审视。
- 验收：`zx nand readid 0` 的 ID 从 `ff c8 92 c8 92` 变成 `c8 92 c8 92 c8`。
- **必须在 H5 定案之后单独提交**，不要和时序修复混在一个 commit 里。

另注：`:250` 的 `whole = op->dummy.nbytes / width` 在 `dummy.buswidth == 0` 时会除零。
现有 op 都填了 buswidth，暂未触发，改上面那段时顺手加个保护。

---

## 七、run 8 顺带解决的两个老问题

### 7.1 `zx sfc dump` 对 SFC 窗口没有判别力（定案）

**SFC 描述符寄存器是活的，写入确实生效，但 `TRIGGER=0`（`zx_sfc_stop()` 的最后一个
写）会把整块归零回上电默认值。** 而 `zx sfc dump` / `diff` 永远在一次操作**之后**
跑，看到的要么是归零后的全 0（H1e：`10d0f020: 00000000 00000889 00000000 00000000`），
要么是上电默认描述符（`CFG=0x00010000`、`MODE=0x12`、`FORMAT=0x1040`，即一条 `0x0b`
快读的形状 —— rung H1/H1b 与 rung F 原厂 dump 逐字相同正是因为这个）。

反过来，**在 `TRIGGER=0` 之前 dump 就能看到真值**（H4a，见 3.2）。结论：以后要看
事务残留，必须在 `TRIGGER=0` 之前 dump；`zx sfc diff` 对 SFC 窗口天然盲（工具限制，
不是硬件只读）。硬件另有两条恒定掩码：`CFG` 的 bit14/15 写入被丢弃（写 `0x0001c440`
读回 `0x00010440`），`TRIGGER` 读回会带上硬件位（写 1 读回 3）。

SFC 窗口的物理布局（rung B2）：块只有 `0x40` 字节，在 `0x80` 字节处镜像，所以 256
dword 里有 224 个是重复的，看 `diff` 只需看前 16 个 dword。

### 7.2 `TRIGGER=1` 之前写的描述符会被静默丢弃

rung H1 写 `IRQ_ENABLE=0x37` 后立刻读回 **`0`**，写 `CFG/MODE/FORMAT/LENGTH/COMMAND`
后读回全是上电默认值 —— 因为 H1 **漏了 `mw.l 0x10d0f008 0x00000001`**。
rung H1b 在原厂 `=>` 上补了这一句，紧接着的 `mw.l 0x10d0f028 0x37` 就读回 **`0x37`**。

⇒ **必须先写 `TRIGGER=1` 再写描述符**。我们的驱动顺序是对的
（`zx279133_sfc.c:270` 在 `:271-277` 之前），但手敲实验必须遵守，
否则 rung 等于空跑 —— **H1 的「1000 MHz」判读作废，不要引用它当证据。**

---

## 八、已排除清单（不要再验）

| 候选 | 结论 | 证据 |
| --- | --- | --- |
| 复位类型（WDT0 / `0xff` 芯片软复位 / PSCI `SYSTEM_RESET`） | 排除 | run 6/7：三条路全 880，冷启动全 1000 |
| monitor 被 `mtd list` 弄死 | 排除 | run 7 `zx psci` 前后逐字节相同 |
| die 的易失特性寄存器 `0xa0/0xb0/0xc0` | 排除 | probe 前/后/`0xff` 后全是 `0x00` |
| run 6 的 5 个 `-8` | 排除 | `invoke_psci_fn()` 依赖全局 `psci_method`，本 build 没有 `arm,psci` 节点 → 一直是 `PSCI_RET_DISABLED`；已改用 `zx_smc_call()`（`board/zte/sk-d840n/smc.S`） |
| (b) always-on 域寄存器 | 排除 | rung D：`diff` `1 of 448`，`restore` 写回后仍 880 |
| (c) BL1 读 NAND 的几何被我们改了 | 排除 | rung B 没跑 `mtd list`，spinand 从未 probe，仍 880 |
| (e) 平台级限制 | 排除 | rung F：原厂 `nand read` 后 `reset` → 1000 |
| (f) SPIFC 控制器从未被硬件复位 | 排除 | rung G：手工补 `reset_control_reset()` 边沿，仍 880 |
| (g) SFC 引脚 / boot strap 复用 | 降级不验 | DT 整份无 `pinctrl` 属性（`grep -c pinctrl` = 0），且 rung F 原厂同样事务仍 1000 |
| (i) 只写描述符就会毒化 | 排除 | H1c/H1e/H2d/H2e 都写了全套描述符，全 1000 |
| 时钟门 / 分频 / `clk_set_rate` | 排除 | rung A 1000；H2c 把分频写回 `0x1b` 仍 880；H2d 走完 probe 仍 1000 |
| `zx_sfc_probe()` 全流程 | 排除 | rung A2 1000；H2d 1000 |
| 收尾方式（是否写 `TRIGGER=0`） | 排除 | H1c 不写、H1e/H2d/H2e 写，全 1000 |
| 连续读 / cache / ECC / OOB 几何 | 排除 | 毒化与命令字无关（rung C） |
| **填充字节 / `MODE`·`FORMAT` 编码** | **排除** | **H3：`MODE=0x06`/`FORMAT=0x1000`，与干净的 H2d 逐位相同，仍 880，且 ID 正确** |
| **FIFO 只读 4 字节就收工** | **排除** | **H4a：手工读满 5 字节，仍 1000** |
| **`zx_sfc_stop()` 的 ack 序列** | **排除** | **H4a：手工逐条复刻，仍 1000** |
| **`ADDRESS` 写 0 / `wait_idle` / DM claim 路径** | **排除** | **H4a 写了 `ADDRESS`；`set_speed`/`set_mode` 是纯检查；A2 干净** |

---

## 九、可用命令（`0c9f41da`）

| 命令 | 作用 |
| --- | --- |
| `zx sfc clk on` | 只做两个时钟门写 + 分频，打印 `lsp0+0x2c`；完全不碰 die |
| `zx sfc bus` | `zx_sfc_probe()` 全流程；不碰 die。**会把 `lsp0+0x2c` 留在 `0x5b`（50 MHz）** |
| `zx sfc dump` | 打印三个窗口（lsp0 `0x10D00000`–`0x10D000FF`、sfc `0x10D0F000`–`0x10D0F3FF`、topcrm `0x10E10000`–`0x10E1001FF`，共 448 dword） |
| `zx sfc save` / `diff` / `restore` | 会话初快照 / 差异 / 写回（只写 lsp0 与 topcrm，SFC 窗口永不写） |
| `zx nand raw on\|off` | 裸 die 访问开关，默认 off，标志在 `.data`，reset 后自动回 off |
| `zx nand readid [0..2]` | `0x9f`，`(0,0)` / `(1,0)` / `(0,1)`；不带参数跑全部三种 |
| `zx nand feat [reg]` | `0x0f`，默认 `0xa0`/`0xb0`/`0xc0` |
| `zx nand setfeat reg val` | `0x1f` |
| `zx nand reset` | `0xff` + 轮询 status |
| `zx nand page n [len]` | `0x13`（行地址 = page）+ `0x03`（列地址 0），默认 2048 B |

要点：每个 `zx nand` 操作前都会 `zx_nand_slave()` 探测 SFC 总线（等于把 A2 一起带上），
结束时打印 SFC `CTRL`/`STATUS`。`zx nand raw on` 只是置一个 bool
（`sysreset_zx279133.c:791`），没有 `spi_claim_bus`/`set_speed`/`set_mode`。

H5 之后多三个 env 旋钮：`zx_pre_pio_ms`、`zx_pre_stop_ms`（`399e789f`，已在 run 9 镜像里）、
`zx_skip_cs_map`、`zx_pre_desc_ms`（工作区未提交，需重编）。默认均 0。

---

## 十、风险与禁止事项

- **不读 `0x11000000`**（MMU 窗口外，`TTL_SessionE1.txt` 实测同步 abort）。
  `0x10e10200` / `0x10d0f400` 在 device 映射内但从未验过，若 `md.l` 打
  `Synchronous Abort` 就记下地址跳过，不要重试同一地址。
- `zx sfc restore` 会写 lsp0 与 topcrm，用完立刻 reset，不要接着跑别的实验。
- **手工实验必须先写 `mw.l 0x10d0f008 0x00000001`**（第七节 7.2）。
- 手工 dump 描述符时用 `md.l 0x10d0f000 0xe`，**不要**用 `0x10`——`0x38` 是 FIFO，
  多读一次就多一次手工侧独有的 FIFO 读。
- `zx nand raw` 默认 off，忘开会被拒绝并提示，不会误发 die 流量。
- **DDR 内容跨 WDT0 复位存活**：1000 MHz 回来时按任意键拿 `=>`，直接
  `bootm 0x84000000#conf@133`（FIT sha256 校验通过）即可，不必重新 `loady`；
  换了镜像才需要重发。
- 880 MHz 挂死只能拔电冷启动（冷启动 100% 1000 MHz，flash 未被写）。
- **rung 4/5 判读出来之前不要改 `drivers/spi/zx279133_sfc.c` 的正式逻辑、不要加
  `pinctrl`、不要动 OOB 几何。** 第六节那个填充字节补丁也要等时序/毒化定案之后单独提交。
- 旋钮是临时的：正式修复提交里必须把 `zx_sfc_exp_delay()` 和全部四个 env 旋钮删掉。
- `nand` 分支（`0xff` + WDT0）只是实验路径，**不要**写进正式复位流程。
- 禁止自动提交（项目约定）。

---

## 十一、未决事项

1. **H5 进行中**（第五节）。run 9 镜像（不重编）的 rung 0/1/2 全是 **880**：pacing 假说全灭；
   头号嫌疑改成 `lsp0+0x2c` 的 per-op RMW。两个新旋钮（`zx_skip_cs_map` /
   `zx_pre_desc_ms`）已提交，**等重编**后跑 rung 4/5；rung 3（P=100 S=100）可以在新镜像
   上顺手补做，不必单独烧一次。
2. **参数页 dump 仍未做**：`esmt.c` 里没有 `0x92` 条目（只有 `0x24`、`0x01,0x7f`、
   `0x11,0x7f`、`0x51,0x7f`），我们落到的 `GD5F2GM7UExxG`
   （`gigadevice.c:470-472`，OOB 128）与原厂 OOB 64 不一致，几何来源未定案 ——
   **不要凭记忆改驱动**。原厂自己打的是 `OOB size: 64`。
3. **880 与挂死是两件事，别混**：BL1 在 DDR init 之前就打 `pll init, cpu freq=880 MHz`，
   挂死发生在 `crpm init ok` 之后（1000 MHz 的下一行是 `DDR3 8bit 1600 Mbps`）。
   880 是「BL1 读到了错的配置」的指纹，不是 DDR 本身的问题。
4. 连续读（`spinand_cont_read_enable()`，`mtd/nand/spi/core.c:226`）只在
   `spinand_mtd_continuous_page_read()`（`core.c:783`）里用，probe 不碰，暂不涉及。
5. 原厂读完 NAND 后 `lsp0+0x2c = 0x0000001b`（SFC 门是关的），
   我们的 `zx_sfc_probe()` 会开成 `0x5b` 并留着。rung A 证明这不影响复位，
   但**正式驱动是否应该在 probe 后把分频写回 1** 还没定 —— 等毒化定案后一起看。
6. 第六节的填充字节补丁要**单独**一个 commit，验收命令是 `zx nand readid 0`。
7. 四个 env 旋钮（`zx_pre_pio_ms`、`zx_pre_stop_ms`、`zx_skip_cs_map`、
   `zx_pre_desc_ms`）全部是临时调试设施，定案后必须从正式驱动里删除。
6. 第六节的填充字节补丁要**单独**一个 commit，验收命令是 `zx nand readid 0`。

---

## 十二、日志索引

| 文件 | 内容 |
| --- | --- |
| `docs/logs/TTL_Run8_A2.txt` | probe 无罪（1000） |
| `docs/logs/TTL_Run8_B.txt` / `_B2.txt` | 三条 `0x9f` 毒化；SFC 窗口首次完整 dump |
| `docs/logs/TTL_Run8_C.txt` | `0x13`+`0x03` 毒化；880/1000 两段 ROM banner 逐行相同 |
| `docs/logs/TTL_Run8_D.txt` | 448 dword 快照/diff/restore 后仍 880 |
| `docs/logs/TTL_Run8_F.txt` | 原厂对照组（1000）；SFC 窗口与 B2 逐字相同 |
| `docs/logs/TTL_Run8_G.txt` | 补复位边沿后仍 880 |
| `docs/logs/TTL_Run8_H1.txt` / `_H1b.txt` | ⚠️ 无效 rung（漏 `TRIGGER=1`），但反证了 arming 规则 |
| `docs/logs/TTL_Run8_H1c.txt` / `_H1e.txt` | 手工全事务干净（1000），ID 正确 |
| `docs/logs/TTL_Run8_H2.txt` | 三种 mode 的 ID 对照（`ff` vs `c8`），880 |
| `docs/logs/TTL_Run8_H2b.txt` | 毒化时 diff 仍 `1 of 448` |
| `docs/logs/TTL_Run8_H2c.txt` | probe + 分频写回 + 驱动事务 → 880（频率无罪） |
| `docs/logs/TTL_Run8_H2d.txt` | probe + 分频写回 + 手工事务 → 1000（**关键一刀**） |
| `docs/logs/TTL_Run8_H2e.txt` | H2d 复现，1000 |
| `docs/logs/TTL_Run8_H3.txt` | **run 9**：驱动 mode 2 → ID 正确但 880（填充字节理论死亡） |
| `docs/logs/H4a.txt` | **run 9**：手工复刻驱动全部非时序行为 → 1000（只剩时序） |
| `docs/logs/H5_0.txt` | **H5 rung 0**：run 9 镜像（`0x70be0`/`80d57c35`）+ 旋钮全 0 → ID 正确、复位 880（基线成立） |
| `docs/logs/H5_1.txt` | **H5 rung 1**：P=100 S=0（pio 延后 100 ms）→ 仍 880（飞行中读 FIFO 无罪） |
| `docs/logs/H5_2.txt` | **H5 rung 2**：P=0 S=100（stop 推后 100 ms）→ 仍 880（早收尾无罪） |
