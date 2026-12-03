# SK-D840N U-Boot 会话交接

## 目标与当前状态

用户希望以 `uboot-an758x` 为 fork，在 `uboot-zx279133` 为 ZWRT 最近支持的 SK-D840N 接入 U-Boot。工作目录为 `C:/Project/SK-D840N`。本轮源码交付已向用户说明完成；用户随后仅要求生成交接文档，没有授权新的扩展目标。

交付位于 `C:/Project/SK-D840N/uboot-zx279133`，基线为 `339ff442`，来源 https://github.com/pbs05/uboot-an758x 。当前实现是实验性的 RAM 第二阶段移植，尚不是可直接刷入 boot 分区的原厂引导程序替代品。此范围及原因已在适配说明中详细记录。

## 必须保留的用户约束

- 不准备本地编译环境，不安装或下载工具链，不运行编译。本轮后续仅进行了源码及静态验证。不要因交接而自动恢复曾取消的环境准备任务。
- 接入完成后不提交，保留本地。不得自行暂存、commit、push、发布或刷写。
- 下次若继续工作，先确认用户的新任务；不要把本文件列出的后续方向当成新增授权。

## 先读这些已有材料

无需重建本会话的规格或逐条复述实现，以下文件是已有事实的主要入口：

1. `C:/Project/SK-D840N/uboot-zx279133/README.sk-d840n.md`：实现范围、构建入口、RAM/EL3 边界、原厂交接约定、首次验证步骤、分区和镜像格式、风险与尚未支持的能力。
2. `C:/Project/SK-D840N/uboot-zx279133/configs/zx279133_skyworth_sk-d840n_defconfig`：实际板级配置。
3. `C:/Project/SK-D840N/uboot-zx279133/board/zte/sk-d840n/`：板级入口、环境、`zxboot` 与 RAM FIT 描述。
4. `C:/Project/SK-D840N/uboot-zx279133/arch/arm/mach-zx279133/`：平台初始化、MMU/内存窗口与 Kconfig。
5. `C:/Project/SK-D840N/uboot-zx279133/doc/device-tree-bindings/` 中相关 ZTE GPIO、UART、SFC 文档：寄存器依据、驱动约定及硬件验证边界。
6. `C:/Project/SK-D840N/ZWRT/target/linux/zte/`：硬件和打包格式证据；具体 DTS、补丁和 mkfw 路径已列在适配说明末尾。

实际修改以该仓库的工作区和未跟踪文件为准。检查时同时使用 `git diff` 与 `git ls-files --others --exclude-standard`；仅看 diff 会漏掉本轮新增实现。不要运行构建脚本来了解它的行为，直接阅读源码。

## 工作区与验证记录

交接前再次确认 HEAD 仍为 `339ff442`。所有修改均未提交；最后一次交付检查确认暂存区为空。共有 22 个新增文件，另有现有集成文件修改。基线目录 `C:/Project/SK-D840N/uboot-an758x` 在末轮检查时无工作区修改。

已完成的验证：

- 现有 diff 和全部新增文件的空白、文件末尾换行检查通过。
- `build-zx279133.sh` 的 `bash -n` 语法检查通过，脚本未执行。
- 对工作区完整补丁运行本树 checkpatch：2144 行，0 errors、2 warnings、0 checks。剩余类型仅 `FILE_PATH_CHANGES` 与 `CMD_TEST`，分别为 MAINTAINERS 和新增命令测试提醒；不是编译证据。
- 多个独立源码审查已结束。复位符号提供者、LMB 高地址分配、FIT 外部载荷越界引用、SFC 继承状态和异常后复用等发现已完成修正与受影响路径复核。
- NAND 型号补充已独立与 ZWRT 补丁核对。

没有编译产物、成功链接结论或上板验证结论。不要把源码审查结论写成“已验证能启动”。本轮没有仍需等待的验收子任务。

## 后续判断时容易遗漏的边界

- RAM 第二阶段是资料可支持的当前交付范围；直接替换首级、网络恢复和持久化刷写仍有缺口。详细原因见适配说明，不要复用 AN758x 的 DDR/TF-A 或 Web 升级路径来填空。
- 分区的只读属性不代表整个 NAND master 被写保护。保留现有 NAND core，没有引入严格只读或 program_once 框架。不要对用户宣称全设备不可写。
- NAND core 对坏块标记读取错误的继承限制未在共享 core 中修复；SFC 错误后的处理及建议已经记入适配说明。后续若处理此问题，须先评估共享修改的影响。
- 原厂 CLI 能否接受标准 RAM FIT、实际空闲地址、入口 EL/cache 状态及真实时序尚无硬件证据。不要据设计地址给出“可直接刷写/执行”的承诺。

若用户要求继续验证，优先采用适配说明中的取证与 RAM 首测流程，并遵守其不在本地准备编译环境的现有约束。若用户要求新增网络等能力，再建立相应的新范围。

## Suggested skills

下一位 agent 应按实际新任务调用 Skill 工具加载相应技能；若环境未提供 Skill 工具，则读取所列 SKILL.md。不要一次性加载所有技能。

- `code-review`：用户要求复审当前工作区或相对基线的变更时使用。路径：`C:/Users/Administrator/.agents/skills/code-review/SKILL.md`。
- `diagnosing-bugs`：收到真实启动失败、串口异常、SFC 超时等可复现问题时使用。路径：`C:/Users/Administrator/.agents/skills/diagnosing-bugs/SKILL.md`。
- `codebase-design`：用户授权后续网络/恢复模块设计或接口重构时使用。路径：`C:/Users/Administrator/.agents/skills/codebase-design/SKILL.md`。
- `handoff`：需要继续交接时使用。路径：`C:/Users/Administrator/.agents/skills/handoff/SKILL.md`。

本文件不包含凭据、私人联系方式或设备认证信息。
