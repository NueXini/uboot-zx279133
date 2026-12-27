# SK-D840N P0-C C-6：十轮冷启动结果

**状态：C-6 通过（10/10）。** 十轮「断电 ≥ 10 s → 上电 → 进原厂控制台 → 加载 RAM 镜像 →
进二级 `SK-D840N> `」全部成功，全程零 NAND 写操作。

## 1. 结论

- **10/10** 冷启动都能打断原厂 autoboot 进 `=> `，`np_init 1` → TFTP 到 `0x84000000` →
  `crc32` 核对 → `bootm 0x84000000#conf@133` → 二级 `SK-D840N> ` 提示符。
- 板子每轮收到的字节数与 CRC32 与 CI 产物完全一致：**595568 B / `fcd10649`**（10/10 相同）。
- 关键地址每轮完全一致（第 1 / 5 / 10 轮 `bdinfo`）：`relocaddr=0x87ef4000`、
  `reloc off=0x1ef4000`、`TLB addr=0x87ff0000`、`sp start=0x86ed2900`、
  DRAM `0x80000000`/512 MiB、reserved `[0x85ed2900, 0x9fffffff]`。冷启动之间无漂移。
- 控制台稳定：`echo` 标记回显、`printenv`（59 行输出）、`dm tree`（`root_driver`、
  `serial@10d0d000` 已 probe）正常；`sleep 10` 实测 **10.23 s / 10.25 s**，无卡死、无乱码。
- **不需要 `saveenv` 改 `bootdelay`**：手册 §7 里「先 `setenv bootdelay 5; saveenv`」的
  方案本轮**未采用**。原厂 env 的 `bootdelay` 实际为 0（窗口 0 秒），但驱动从**上电前**
  就每 0.3 s 打一次 CR，`abortboot()` 检查时串口 FIFO 里已有键，10/10 命中。
  因此十轮全程只读，没碰 NAND。
- 本轮未做：`reset`（WDT0）重复样本、`mtd` 访问、SMP/PSCI（属其它阶段）。

## 2. 方法

- 镜像：`Build ZX279133 U-Boot` artifact `zx279133-sk-d840n-debug` →
  `u-boot-sk-d840n-ram.itb`，595568 B，crc32 `fcd10649`。
- 驱动：`tools/p0c_loop.py`（复用 `tools/board_run.py` 的串口/TFTP 流程），串口桥
  `tools/serial_bridge.py` COM3@115200，内置 TFTP UDP/69，根目录 = itb 所在目录。
- 每轮人工只做两件事：断电 ≥ 10 s、上电；其余全自动。
- 传输：TFTP（PC 以太网 `192.168.88.100/24`，板子 `ipaddr=192.168.88.10`）；网线断开时
  脚本自动回退 YMODEM（`loady`）。
- 命令：
  `python tools/p0c_loop.py --rounds 10 --itb <itb> --bytes 595568 --crc32 fcd10649`
- 红线：不 `saveenv`、不 `mtd erase/write`、不 `reset`、不读 `0x91000000` 区、不读
  `0x1928xxxx`。

## 3. 十轮记录

| 轮次 | 传输 | 进原厂 `=> ` | 进二级 `SK-D840N> ` | Bytes transferred | crc32 | 观察项 | 结论 |
| --- | --- | --- | --- | --- | --- | --- | --- |
| 1 | TFTP | OK | OK | 595568 | fcd10649 | `bdinfo`/`printenv` 有（命令粘连，`dm tree`+`sleep` 未采到） | PASS |
| 2 | TFTP | OK | OK | 595568 | fcd10649 | — | PASS |
| 3 | TFTP | OK | OK | 595568 | fcd10649 | — | PASS |
| 4 | TFTP | OK | OK | 595568 | fcd10649 | — | PASS |
| 5 | TFTP | OK | OK | 595568 | fcd10649 | 完整（见 §4） | PASS |
| 6 | TFTP | OK | OK | 595568 | fcd10649 | — | PASS |
| 7 | TFTP | OK | OK | 595568 | fcd10649 | — | PASS |
| 8 | TFTP | OK | OK | 595568 | fcd10649 | — | PASS |
| 9 | TFTP | OK | OK | 595568 | fcd10649 | — | PASS |
| 10 | TFTP | OK | OK | 595568 | fcd10649 | 完整（见 §4） | PASS |

## 4. 观察项（第 1 / 5 / 10 轮）

| 项 | 第 1 轮 | 第 5 轮 | 第 10 轮 |
| --- | --- | --- | --- |
| `echo ==== S4-CONSOLE ====` 回显 | ✅ | ✅ | ✅ |
| `bdinfo` relocaddr | `0x87ef4000` | `0x87ef4000` | `0x87ef4000` |
| `reloc off` | `0x1ef4000` | `0x1ef4000` | `0x1ef4000` |
| `TLB addr` | `0x87ff0000` | `0x87ff0000` | `0x87ff0000` |
| `sp start` | `0x86ed2900` | `0x86ed2900` | `0x86ed2900` |
| `printenv` | 有（44 行） | 有（59 行） | 有（59 行） |
| `dm tree` | 未采到（粘连） | 正常 | 正常 |
| `sleep 10` 实测 | 未测（粘连） | 10.23 s | 10.25 s |

第 5 / 10 轮 `printenv` 关键值：`bootdelay=-1`（二级默认 env）、`loadaddr=0x84000000`、
`fdtcontroladdr=86ed2910`、`verify=yes`、Environment size 701/126972 bytes。

## 5. 复现要点与坑

- 观察命令之间必须等提示符回来再发下一条。第 1 轮驱动发得太快，`dm tree` 与 `sleep 10`
  粘成 `dm treleep 10`，U-Boot 只回了 `dm` 用法错误；已修（等新段出现 `SK-D840N> ` 再发），
  第 5 / 10 轮数据完整。
- 0 秒 autoboot 窗口靠「上电前就开始打 CR」命中，不要指望上电后再抢。
- 上电后若没抢到会直接进原厂 Linux（串口出现 `Starting kernel` / `Linux version`），
  驱动会判本轮失败并等下一次上电。

## 6. 原始日志

- 每轮：`tools/logs/p0c-round01..10-*.log`
- 汇总：`tools/logs/p0c-summary.md`、`tools/logs/p0c-rounds.jsonl`
- 驱动输出：`tools/logs/p0c-driver.out`
