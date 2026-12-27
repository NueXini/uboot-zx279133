# P1-A 异常传播与注入测试记录

**状态：完成。** 自研 U-Boot 的坏块读取错误传播修复与 `zxboot` 槽头/FIT 解析已由 sandbox 单元与注入测试覆盖，并接入 GitHub Actions 持续验证。

## 代码改动

- 从 `board/zte/sk-d840n/zxboot.c` 拆出真实解析实现：
  - `board/zte/sk-d840n/zxboot.h`
  - `board/zte/sk-d840n/zxboot_parse.c`
  - 接口：`zx_read_slot()`、`zx_check_header()`、`zx_check_payload()`、`zx_check_fit()`
  - `zxboot.c` 保留板级命令包装（读 `kernel1`、校验后 `bootm`）
- 共享 NAND 异常传播修复（`spinand_isbad()`、`nanddev_isbad_checked()`、`nanddev_erase()`/`nanddev_markbad()`、`mtdpart.c` 注册扫描、`cmd/mtd.c` 六个调用点）保持既有实现。
- 测试文件：`test/lib/zx279133.c`（13 个用例），`test/lib/zx279133_parse.c` 在沙箱构建时直接编译生产 `zxboot_parse.c`；`test/lib/zx279133.c` 通过 `git add -f` 纳入版本管理，绕过 `/Test*` 忽略规则。
- 配置与注册：
  - `test/Kconfig` 新增 `CONFIG_UT_LU445182`，sandbox 默认启用
  - `test/lib/Makefile` 编入 `zx279133.o` 与 `zx279133_parse.o`
  - `test/cmd_ut.c` 注册 `zx279133` 套件

## CI

`.github/workflows/build.yml` 新增 `sandbox P1-A tests` job：

```sh
make O=sandbox-out sandbox_defconfig
./scripts/config --file sandbox-out/.config \
  --disable EFI_CAPSULE_AUTHENTICATE --disable EFI_TCG2_PROTOCOL
make O=sandbox-out olddefconfig
make O=sandbox-out -j4
./sandbox-out/u-boot -T -c "ut zx279133"
```

测试配置关闭 `EFI_CAPSULE_AUTHENTICATE` 与 `EFI_TCG2_PROTOCOL`，因为原 U-Boot v2026.07 导入时缺少被 `.gitignore` 忽略的生成文件（`lib/efi_loader/efi_capsule_key.S`、`lib/efi_selftest/efi_miniapp_tcg2_*.h`）；只影响 sandbox 测试配置，不影响两个 ARM defconfig 构建。

## 覆盖范围

`ut zx279133` 共 13 个用例：

- `header_valid` / `header_limits` / `header_reject`：槽头 magic、CRC、截断、上限与对齐、字段一致性
- `payload_crc`：载荷 CRC 失败拒绝
- `fit_hash` / `fit_reject` / `fit_embedded`：内嵌/外部 FIT、截断与损坏哈希
- `read_slot_skip_bad` / `read_slot_errors`：首块坏、连续坏块、空间不足、短读
- `nand_isbad_error` / `nand_markbad_erase`：NAND 坏块标记读取错误传播与标记/擦除失败语义
- `mtdpart_scan` / `cmd_mtd_error`：分区扫描与 `mtd` 命令负错误码处理

## 验证结果

- 提交：`0d4509b0`（测试接入）、`9a4c47ff`、`fe7e3b59`、`afcad26e`、`a6bc154d`（CI 依赖与配置修正）
- CI run `51964154973`（`a6bc154d`）：
  - `sandbox P1-A tests`：success（`Running 13 zx279133 tests` 全部通过）
  - `build zx279133_sk-d840n_defconfig`：success
  - `build zx279133_sk-d840n_debug_defconfig`：success

## 边界

- 本项为 sandbox 单元/注入测试，不涉及上板与 NAND 写入；控制器 FIFO/中断超时等硬件路径仍未做注入模拟，后续扩展可继续在沙箱中补充。
- 本地不进行编译，测试全部由 GitHub Actions 执行。
