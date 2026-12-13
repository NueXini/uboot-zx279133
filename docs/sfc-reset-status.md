# NAND 访问后复位挂死：当前判断与候选修复

当前阻塞是新 U-Boot 经 SFC 访问 NAND 后，WDT0 复位进入原厂启动链，打印
`pll init, cpu freq=880 MHz`，停在 `crpm init ok` 后。正常对照打印
`1000 MHz`，继续输出 DDR 初始化结果并进入原厂 U-Boot。

工作区已加入“片选路由不变时不写共享寄存器”的最小候选修复。
**尚未编译或上板，不能据此宣布复位故障已解决。**

## 已确认的证据

| 对照 | 结果 | 证据 |
| --- | --- | --- |
| 驱动 `zx nand readid 2`，延时全零 | ID 正确，复位 880 MHz 并挂住 | [H5_0](logs/H5_0.txt) |
| 驱动，PIO 延后 100 ms | ID 正确，复位仍挂住 | [H5_1](logs/H5_1.txt) |
| 驱动，STOP 延后 100 ms | ID 正确，复位仍挂住 | [H5_2](logs/H5_2.txt) |
| probe 后手工发相同 READID 描述符、读满 5 字节、执行收尾 | 复位 1000 MHz，DDR 初始化完成 | [H4a](logs/H4a.txt) |

因此，单独推迟 PIO 或 STOP 均不足以解决问题。尚未测的组合及其他访问差异不能一并
宣告排除；H4a 也不是逐次 MMIO 访问完全一致的驱动重放。

## 本次改动及依据

DTS 的 `zte,spi-chipselect = <&lsp0_syscon 0x2c 0x20000000>` 把 CS0 路由放在
`0x10d0002c` 的 bit29。该寄存器同时包含 SFC 时钟、分频和复位控制。

本树 `drivers/core/regmap.c` 的 `regmap_update_bits()` 无条件调用
`regmap_write()`，即使更新前后值相同。旧的 `zx_sfc_exec_op()` 每次事务都会写一次
这个共享寄存器。H4a 的手工事务没有这次写，故它是值得优先验证的差异；日志尚未证明
该写就是挂死根因，也未证明 880 MHz 一定表示 BL1 读错配置。

`drivers/spi/zx279133_sfc.c` 现在先读取路由：

- bit29 已清零：不写寄存器，直接继续事务。
- bit29 为 1：只清除片选 mask，其余位保留读取时的值。
- 读写失败：沿原路径返回错误并标记控制器不可继续使用，不启动事务。

这是局部修改，未改变全局 regmap 行为。若片选初始不是 CS0，首次事务仍需一次真实
路由写入；这条路径的硬件时序同样需要验证。已有四个实验开关暂时保留，便于后续定位。

## 上板验收

沿用 CI 构建入口 `.github/workflows/build.yml`，构建 debug 目标
`zx279133_sk-d840n_debug_defconfig` 的 RAM FIT。使用这次产物及对应
`build-report.txt` 中的新长度、CRC32 核对镜像身份，旧日志的 `0x70be0` /
`80d57c35` 不能用来识别新镜像。继续使用原厂 `loady` / `bootm` RAM 加载流程。

先冷启动加载新镜像、不访问 NAND 直接 `reset`，确认正常回到原厂控制台。随后从新的
冷启动重新加载同一镜像，执行：

```text
setenv zx_pre_pio_ms 0
setenv zx_pre_stop_ms 0
setenv zx_skip_cs_map 0
setenv zx_pre_desc_ms 0
printenv zx_pre_pio_ms zx_pre_stop_ms zx_skip_cs_map zx_pre_desc_ms
zx nand raw on
zx nand readid 2
reset
```

通过条件必须同时满足：

1. READID 返回 `c8 92 c8 92 c8`，SFC idle 且无错误。
2. **本次 `reset` 后**打印 `pll init, cpu freq=1000 MHz`。
3. 继续完成 DDR 初始化并回到原厂 U-Boot；不能只取日志最开头的冷启动 1000 MHz。
4. 用独立冷启动重复上述事务/复位对照，确认可重复。

最小场景通过后，再分别验证连续 READID、NAND probe、跨 FIFO 的 page/OOB 读取及其后
复位。若仍是 880 MHz，候选修复未解决主故障，需继续核对驱动与手工路径的访问差异。
原版 `ae868818` 的 rung 4/5 可用来隔离无条件写的影响；本补丁已改变默认路径，不能将
补丁上 `zx_pre_desc_ms=100` 的结果当成旧版“无条件写后延时”的对照。

## 两项纠正与后续工作

- `zx nand readid 0` 返回首字节 `ff`，不足以证明控制器存在固定流水延迟。
  `include/linux/mtd/spinand.h` 明确区分 opcode、opcode+address、opcode+dummy 三种
  READID 协议，`spinand_id_detect()` 会依次尝试。当前 `gigadevice.c` 的 `0x92`
  条目使用 dummy 协议。不要给所有“无地址、无 dummy 的 data-in”强加 dummy；这会
  改变请求协议，并可能错误识别采用其他协议的器件。
- NAND 的 OOB 几何仍有原厂 64 B 与当前识别 128 B 的差异，需要参数页等进一步证据。
  本补丁不解决这一问题。

完成的验证是变更范围、掩码与错误路径静态审查，以及 checkpatch / diff 空白检查。
当前没有可用的本地构建工具链，也未建立可由 agent 执行的目标板反馈闭环；没有运行
编译、目标板回归或真实硬件故障的自动化测试。仅凭寄存器模拟测试无法验证此故障，
因此未添加会把模拟通过误当成硬件修复证据的测试。候选修复待 CI 和上板验收；未提交。
