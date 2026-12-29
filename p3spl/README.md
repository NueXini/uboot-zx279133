# p3spl — P3 自研首级（SPL 最小实现骨架）

**离线骨架，禁止刷写。** BootROM 对首级头的附加校验规则（长度 `0xa000`、其它字段）
仍未知；本目录只用于编译 + 静态校验 + 产出镜像 artifact，不接触板子/NAND。

## 组成

| 文件 | 作用 |
| --- | --- |
| `start.S` | 入口 `_start`（链接 `0x200800`）：设栈 `0x20f000`、EL3 时装 2 KiB 向量表、清 BSS、调 `spl_main` |
| `spl.c` | 最小首级流程：strap 分派 → PLL（1000 MHz）→ `0x936c(8)`：DDR3 PLL（`0x91c8`，6 档全实现）→ DDR 训练 `0x81a4`（384 B 参数帧 + `0x7c60` 五阶段 PHY 训练 + `0x9bc4[0]` 重试）→ DDR3 复位 `0x92ec` → SFC 时钟 → NAND 顺序读 `0x20000` 起 `0x180000` B 到 `0x88000000`（跳过坏块）→ `br 0x88000000` 交棒原厂第二阶段 |
| `spl.lds` | 链接脚本：`0x200800` 起，`.text.entry` 在最前 |
| `build.py` | 交叉编译、包 0x800 头、`0x2d4 = SHA-256(payload) 小端字`、静态校验、写报告 |
| `README.md` | 本文件 |

## 构建（CI `p3spl` job 同命令）

```sh
python3 p3spl/build.py --out out/p3spl
```

需要 `aarch64-linux-gnu-gcc` / `objcopy` / `nm`（CI 装 `gcc-aarch64-linux-gnu`）。
输出（`out/` 已被 `.gitignore` 忽略，不入库）：

- `p3spl.bin`：`0x800` 头 + `0x9480` 载荷 = `0x9c80` B（≤ `0xa000`）
- `spl.elf`、`report.txt`

## 静态校验（build.py 内）

- `_start == 0x200800`、`__image_end`/`__bss_end` ≤ `0x20f000`（栈顶，低于 EL3 blob `0x210000`）
- `0x2d4` 字段 == `bswap32_per_word(SHA-256(payload))`
- 头部 0x800 B 与 `docs/SK-D840N/stock-backup/mtd1-boot.bin` 头**除 `0x2d4..0x2f4` 外逐字节一致**
- 用同一规则复算原厂 `mtd1-boot.bin` 的头摘要，验证规则本身
- 总长 ≤ `head[0x14] = 0xa000`

## 证据来源（见 `docs/SK-D840N/sk-d840n-p3-admission.md`）

- §5.12：SFC 命令表 `0x9b80`、`0x10d0f000` 寄存器协议、页 `0x800`、块 64 页、坏块 spare 首字节判据、奇数块列偏移 `0x1000`（`ctx[0]` 在 2 KiB 页强制为 1）——`spl.c` 中 SFC/NAND 路径为指令级转写
- §5.8/§5.9：`0x4d24`/`0x4ed8` 字段写、`0x24a8` CRPM 控制、`0x9428` PLL、`0x91c8` 6 个 DDR3 频率档（含 2 轮重试）——指令级转写
- §5.8/§5.9：`0x92ec` DDR3 复位完整序列、`0x936c` 入口顺序（`0x91c8` 后无条件 `0x92ec`）——指令级转写
- §5.13：`0x7c60` 五阶段 + 配置表 `0x9bc4`、`0x81a4` DDR 训练主函数（栈帧默认值/6 档参数/69 个寄存器写入/重试循环）——指令级转写（唯一简化：stock BSS `0xa310` 恒为 0，`spl_main` 直接以 8-bit 调用 `0x936c`）
- §5.14：头摘要规则；§5.11：交棒仍用原厂第二阶段（blob/EL3/PSCI 由第二阶段负责）

## TODO（均需另行批准）

1. BootROM 附加校验实测（需写 `boot`）、独立恢复路径实测（见 §5.4/§5.5）
2. `p3spl.bin` 上板/刷写实测
3. 可选：`mode 0`（`BTL#`/XMODEM）与 `mode 2` 打印路径
