# SK-D840N：在原厂 U-Boot 下刷入 ZWRT 固件

**状态：流程依据 ZWRT 侧单台实测（`fxfall/ZWRT` #41，profile
`skyworth_sk-d840n`），本文补充原厂 U-Boot 侧的操作细节、地址、红线与回退边界。
本树自研 U-Boot 不参与此流程，`boot` 分区全程不动。**

本文件只讲怎么刷和怎么验；分区模型的来源在
[适配说明](../README.sk-d840n.md) 的「flash 布局和启动格式」一节，刷机红线与
各机型通用注意事项在 ZWRT 仓库
[`docs/ttl-flash-sk-d840n.md`](../../ZWRT/docs/ttl-flash-sk-d840n.md)。

## 1. 适用范围与结论

适用：原厂 `zxboot`（`U-Boot 2021.01-svn308776`）+ 256 MiB SPI-NAND 的
SK-D840N，目标是装 ZWRT 正式系统。SK-D840N 在 ZWRT 里走 `zxboot-ubi` 方案，
**不手工修改原厂环境变量、不换 U-Boot、不手工写 `boot` 分区**（原厂 U-Boot 自身启动流程会 saveenv 重写 env 扇区，见 §6.5）。

结论：原厂 U-Boot 里**不能**把 ZWRT 包直接 `nand write` 进 flash，必须两步：

1. `tftpboot` + `bootm` 把 `*-initramfs.itb` 引导到 RAM；
2. 在内存版 Linux 里 `sysupgrade -n` 把正式包写进 `kernel1` + 共享 UBI。

原厂 U-Boot 的命令集只有 `bootm`、`tftpboot`、`nand`、`mtd`、`loady` 一类，
**没有** `booti`、`go`、`fatload`、`usb`，网络是唯一入口。

## 2. 为什么不能在 U-Boot 里直接写

| 产物 | 内容 | 落点 |
| --- | --- | --- |
| `*-initramfs.itb` | 纯 FIT（含 initrd） | RAM `0x88000000`，不写 flash |
| `*-squashfs-sysupgrade.bin` | tar：`kernel`（`0x1e0` 字节 ZTE 头 + FIT）+ `root`（squashfs） | `kernel` 原样写 `kernel1`；`root` 解进 `ubi0:rootfs` |

- 仓库不产出 factory/整片 UBI 镜像，正式系统的 rootfs 不在 `kernel1` 里，而在
  `mtd-concat` 拼出来的 **196 MiB `ubi`**（`ubiconcat0` 32 MiB @ `0x00200000`
  + `ubiconcat1` 164 MiB @ `0x05c00000`，合计 `0x0c400000`），卷是
  `ubi0:rootfs` + `ubi0:rootfs_data`。这套卷只能由 Linux 侧
  `nand_do_upgrade` 建立，U-Boot 里没有对应产物。
- `sysupgrade` 会拒绝 initramfs：把 `.itb` 交给它会得到
  `ZTE ONU image has no rootfs (initramfs images cannot be flashed to kernel1)`。
- 因此 U-Boot 侧唯一职责是「把内存版拉起来」，写 flash 由内存版完成。

## 3. 目标布局

原厂 14 个分区里 ZWRT 只接管三段，其余 6 段（`boot`、`others`、
`parameter tags`、`usercfg`、`middleware`、`wlan`）保持原偏移：

| 区间 | 偏移 | 大小 | ZWRT 用途 |
| --- | --- | --- | --- |
| 原厂 `kernel0` | `0x00200000` | 32 MiB | `ubiconcat0`（UBI 前段） |
| 原厂 `kernel1` | `0x02200000` | 32 MiB | ZWRT `kernel1` 纯 FIT 槽 |
| 原厂 `phoneapp0`…`awifi` | `0x05c00000` | 164 MiB | `ubiconcat1`（UBI 后段） |
| `ubiconcat0` + `ubiconcat1` | — | 196 MiB | `mtd-concat` 虚拟设备 `ubi` |

`kernel1` 槽内是 `0x1e0` 字节 ZTE 头 + FIT，包上限 `0x01f80000`（32256 KiB），
32 MiB 槽预留 4 个 128 KiB 坏块。FIT 配置节点名就是 `DEVICE_DTS_CONFIG`，
本板为 `conf@133`（`ZWRT/include/image-commands.mk:453` 的
`mkimage -c` 直接用它命名），所以 `bootm` 必须带 `#conf@133`。

## 4. 红线

| 分区 | 偏移 | 大小 | 内容 |
| --- | --- | --- | --- |
| `boot` | `0x00000000` | 2 MiB | 原厂 U-Boot，**写坏即失去唯一救援入口** |
| `others` | `0x04200000` | 6 MiB | 原厂扩展区（`ZXICVID` @ +0x580000） |
| `parameter tags` | `0x04800000` | 4 MiB | MAC / SN / 出厂参数 |
| `usercfg` | `0x04c00000` | 8 MiB | 原厂配置与 BOSA 校准备份 |
| `middleware` | `0x05400000` | 4 MiB | 原厂中间件区 |
| `wlan` | `0x05800000` | 4 MiB | BOSA 校准 LUT（`GN28L95/96/97`、`UX336x.ini`） |

以上六个分区在 ZWRT 设备树里标 `read-only`，但**只读标记不是硬件写保护**，
手工 `nand erase` 或整片写仍能破坏它。多批次颗粒（`GD5F2GM7UExxG` / `Unim` /
`Winbond`）的校准数据只此一份，刷机前必须留存。

`sysupgrade` 会覆盖原厂 `kernel0` 和 `phoneapp0`…`awifi`，也就是原厂系统本体；
原厂 U-Boot 还在，但原厂系统回不去，除非按第 8 节写回备份。

## 5. 准备

- 3.3V USB-TTL，`115200 8N1`，无流控，只接 `TX`/`RX`/`GND`，**严禁接 `VCC`**。
- 电脑静态 IP `192.168.1.100/24`，TFTP 服务端根目录放
  `immortalwrt-zte-zx279133-skyworth_sk-d840n-initramfs.itb`，放行 UDP 69。
- 网线接光猫 **2.5G 口**；U-Boot 下若无响应，依次换其它 LAN 口。
- 串口终端开日志落盘，文件名建议 `zwrt-flash-YYYYMMDD-runN.log`，最终放
  `docs/logs/`。

## 6. 步骤

### 6.1 打断原厂 autoboot

原厂 `bootdelay=1`，`Hit any key to stop autoboot` 只有约 1 秒，上电后连按
回车/空格。进 `=>` 后先 `printenv` 核对，**不要改 `mtdparts` / `bootcmd`**。

窗口实在抢不到时，可只把 `bootdelay` 放大一次：
`setenv bootdelay 5; saveenv`。这会让原厂 `saveenv` 写一次 NAND 环境区（原厂
自己每次启动也在写这块），仅限这一项；`mtdparts`、`bootcmd` 一律不动。P0-C
手册里「全程不要 `saveenv`」约束的是 RAM 第二阶段实验，不是本流程。

### 6.2 TFTP 引导内存版

```text
setenv ipaddr 192.168.1.1
setenv serverip 192.168.1.100
tftpboot 0x88000000 immortalwrt-zte-zx279133-skyworth_sk-d840n-initramfs.itb
bootm 0x88000000#conf@133
```

- 下载地址用 `0x88000000`：本板 FIT 的 kernel `load`/`entry` 是 `0x80200000`
  （`ZWRT/target/linux/zte/image/Makefile:9`），initramfs 载荷会落到那里；
  `0x88000000` 是 ZWRT 教程与实测用的空闲下载区，512 MiB DDR 足够放下整个 itb。
- 若报找不到配置，退一步试 `bootm 0x88000000`（配置节点名不符时的兜底）。
- 不需要 `saveenv`；`ipaddr`/`serverip` 留在 RAM 里即可。

### 6.3 内存版里先核对再备份

`http://192.168.1.1`，`root` 无密码。先核对分区表：

```bash
cat /proc/mtd
```

预期 10 项：`boot`、`ubiconcat0`、`kernel1`、`others`、`parameter tags`、
`usercfg`、`middleware`、`wlan`、`ubiconcat1`，以及 196 MiB 的 `ubi`。
**看不到 `ubi` 就先别刷**——它是 `mtd-concat` 虚拟设备，只在 boot-ctrl 槽位
字段与 `zte,boot-mode-match` 匹配时注册，缺了它 `sysupgrade` 会报
`ubi MTD partition not found`。

按 `/proc/mtd` 的实际编号导出六个只读分区（标签含空格，按编号最稳）：

```bash
mkdir -p /tmp/bak
# mtdX 换成 cat /proc/mtd 里的实际编号
dd if=/dev/mtdX of=/tmp/bak/boot.bin         # boot
dd if=/dev/mtdX of=/tmp/bak/others.bin       # others
dd if=/dev/mtdX of=/tmp/bak/param_tags.bin   # parameter tags
dd if=/dev/mtdX of=/tmp/bak/usercfg.bin      # usercfg
dd if=/dev/mtdX of=/tmp/bak/middleware.bin   # middleware
dd if=/dev/mtdX of=/tmp/bak/wlan.bin         # wlan
```

用 `dd` 而不是 `nanddump` 默认参数：`nanddump` 默认会把 OOB 一起写进输出，
这种文件不能直接交给 U-Boot `nand write` 回写；`dd` 只取数据区，与
`stock-backup/` 里的镜像格式一致（确需 `nanddump` 时加 `--nooob`）。

导出后立刻取回电脑（`scp`、LuCI 或 TFTP put），不要只留在 `/tmp`。
工作区里已有原厂全片备份 `../../stock-backup/mtd0-whole.bin`（256 MiB）及 14 个
分区镜像，可作恢复源，但**仍建议本次再核一遍** `/proc/mtd` 与备份大小是否一致。

### 6.4 写入正式包

把 `immortalwrt-zte-zx279133-skyworth_sk-d840n-squashfs-sysupgrade.bin` 传到
内存版 `/tmp`（LuCI 上传、`scp` 或电脑起 HTTP 服务后 `wget -O /tmp/fw.bin`），
然后：

```bash
sysupgrade -n /tmp/immortalwrt-zte-zx279133-skyworth_sk-d840n-squashfs-sysupgrade.bin
```

`-n` 表示不保留配置。脚本按 `ZWRT/target/linux/zte/base-files/lib/upgrade/platform.sh`
的 `zte_zxboot_ubi_do_upgrade()` 执行：校验 tar 完整性 → 取出 `kernel` 并验证
`0x99999999` 魔数 / `fit_ofs=480` / `d00dfeed` → 擦 `kernel1` → `nandwrite -p`
→ `CI_UBIPART=ubi` 交给 `nand_do_upgrade` 建卷写 rootfs。

失败会带 `flash untouched` 字样（如
`kernel1 pure-FIT verification failed; flash untouched`），此时 flash 未被改动，
可直接重试，不要手工 `nand erase` 补救。

### 6.5 重启后的启动选择

原厂 `zxboot` 的逻辑是：`kernel0` 头部是 `0x99999999` 就校验并启动它；遇到
UBI（`UBI#`）就跳过，转而 `bootm 0x880001e0#conf@133` 启动
`kernel1`。刷完后 `kernel0` 区间已是 UBI，于是自动落到 ZWRT。

实测补充：原厂 U-Boot 在该流程中会执行 `set bootargs ... regioncode=0x133` 并
调用自身 `saveenv`，启动日志出现 `Saving Environment to NAND...`，重写 `boot`
分区内的 env 区（`0x180000–0x1e0000`，3 个 128 KiB 擦除块）。这是原厂 U-Boot
自身行为，正常启动流程没有手工修改环境变量；引导本体（`0x0–0x180000`）与
尾部（`0x1e0000–0x200000`）哈希保持不变。写前请备份整个 `boot` 分区。

## 7. 手动引导已刷的 kernel1

U-Boot 停在 `=>` 时，想不依赖自动流程直接起已刷入的系统：

```text
nand read 0x88000000 kernel1 0x1f80000
bootm 0x880001e0#conf@133
```

`0x1e0` 是 ZTE 头长度，`0x1f80000` 是 32 MiB 槽减去 4 个坏块余量后的可读长度。
这条命令只读 flash，可在怀疑槽选择异常时用来区分「写坏了」和「选槽逻辑没走到」。

## 8. 回退与救砖

- **原厂 U-Boot 始终在**：`boot` 引导本体未写（仅原厂自身 saveenv 重写 env 区），
  任何情况下都能回到 `=>`，所以
  「进不去 U-Boot」不属于本流程的失败模式。
- **回原厂系统**：必需的是 `mtd3-kernel0.bin` → `0x00200000`（原厂实际引导的
  槽），以及被 UBI 覆盖的六段原厂应用分区：`mtd9-phoneapp0.bin` →
  `0x05c00000`，`mtd13-phoneapp1.bin` → `0x05e00000`，`mtd10-osgi0.bin` →
  `0x06000000`，`mtd12-osgi1.bin` → `0x07e00000`，`mtd11-plugin_data.bin` →
  `0x09c00000`，`mtd14-awifi.bin` → `0x0fc00000`。`mtd6-kernel1.bin` →
  `0x02200000` 可选（回原厂后 zxboot 走 `kernel0`，不写也能启）。
  `boot`/`others`/`parameter tags`/`usercfg`/`middleware`/`wlan` 六段本流程
  从未写过，**不要顺手回写**，尤其 `mtd1-boot.bin` 只在确认引导已损坏时才写。
- 写回在 U-Boot 里做最直接（能覆盖只读标记与 `mtd-concat` 虚拟设备），以
  `kernel0` 为例：

  ```text
  tftpboot 0x88000000 mtd3-kernel0.bin
  crc32 0x88000000 0x2000000
  nand erase 0x00200000 0x02000000
  nand write 0x88000000 0x00200000 0x02000000
  nand read 0x88000000 0x00200000 0x02000000
  crc32 0x88000000 0x2000000
  ```

  U-Boot 的 `nand write` 按 `doc/README.nand` 的语义跳过坏块，与 Linux
  `nandwrite -p` 一致，所以同一颗芯片的数据区备份可以直接回写；两次 `crc32`
  必须相等。换板或换颗粒后坏块位置可能不同，不能套用别台的备份。
- **本条回写路径尚未在本树实测**，属恢复预案。首次执行时先完成 `kernel0`
  与六段应用分区的全部写回、逐段 `crc32` 复核后再重启；不要只写 `kernel0` 就
  试——原厂应用区仍是被 UBI 覆盖的状态，单独写回 `kernel0` 只能证明引导头
  恢复，不能证明原厂系统可启。

## 9. 验收与记录

刷完至少核对：

- [ ] 串口完整日志（`tftpboot`/`bootm`/`sysupgrade` 全段），存 `docs/logs/`
- [ ] 内存版 `/proc/mtd` 10 项，`ubi` 为 196 MiB
- [ ] 六个只读分区已导出并取回，大小与偏移一致
- [ ] `sysupgrade` 输出无 `flash untouched`、无 `verification failed`
- [ ] 重启后进入 ZWRT，`cat /proc/mtd` 与刷前一致，`dmesg | grep -i ubi` 有
      `ubi0:rootfs` 挂载
- [ ] 记录设备批次、颗粒型号（`dmesg | grep -i nand`）、备份 SHA256

## 10. 参考

- `ZWRT/docs/ttl-flash-sk-d840n.md`：ZWRT 侧刷机教程（实测 #41）
- `ZWRT/docs/README.md`：全机型红线与「内存版刷完再改 env」原则
- `ZWRT/target/linux/zte/files/arch/arm64/boot/dts/zte/zx279133-skyworth-sk-d840n.dts:174`：
  `ubi-concat` 定义
- `ZWRT/target/linux/zte/base-files/lib/upgrade/platform.sh:324`：
  `zte_zxboot_ubi_do_upgrade()`
- `ZWRT/target/linux/zte/image/pon-onus.mk:60-64`：
  `Device/zte-xgpon-onu-zxboot-ubi`（`KERNEL_SIZE := 32256k`）
- 本树 [适配说明](../README.sk-d840n.md)、[ROADMAP](../ROADMAP.sk-d840n.md) P2
