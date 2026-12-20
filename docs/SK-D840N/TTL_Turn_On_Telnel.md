# 开启步骤

在 uboot 下操作：
第一步：读取配置分区到内存
nand read 0x84000000 0x4200000 0x20000

第二步：修改区域码
我们要把 012c 改成 0000。
输入以下命令（注意字母是小写 l）：
mw 0x8400008c 0x30303030 1

第三步：验证修改是否成功（关键！）
输入：
md 0x84000080 0x8
如果原本的 ncode=0x0000012c 变成了 ncode=0x00000000，说明修改成功！

第四步：擦除并写回闪存
nand erase 0x4200000 0x20000
nand write 0x84000000 0x4200000 0x20000

第五步：重启光猫
reset
(或者输入 zxboot，或者拔插电源)

启动后就可以 telnet 192.168.1.1 了，用户名 root 密码 Pon521

回滚方法
方法 A：在 Telnet 里直接切回（推荐）
sismac 1 1003 0x12c
然后输入 reboot 重启光猫。

方法 B：在 U-Boot 里切回（兜底方案）
可以再次进入 U-Boot 串口 => 界面，把 0000 改回 012c：
nand read 0x84000000 0x4200000 0x20000
mw 0x8400008c 0x63323130 1
nand erase 0x4200000 0x20000nand write 0x84000000 0x4200000 0x20000
reset


# TTL 开 Telnet 输入历史

```bash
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


U-Boot 2021.01-svn308776 (Apr 17 2025 - 16:09:35 +0800)

CPU  : ZX279133@A53x2,1000MHZ
Model: ZTE 133
DRAM:  512 MiB
Relocation Offset is: 17f3c000, fdt_blob: 0x9f6efd40
clk_register: failed to get sd_wclk_mux device (parent of sd_wclk_div), idx = 0
clk_register: failed to get nand_xclk device (parent of nand_wclk), idx = 1
clk_register: failed to get clk1376m_div device (parent of pon_core_clk_mux), id                                              x = 2
clk_register: failed to get clk40m device (parent of pcie_25m_mux), idx = 3
clk_register: failed to get pon_tm_aclk device (parent of tzc400_pon_aclk), idx                                               = 4
vid is [5]
leds DTS probe by vid, successed
Disable watchdog.
el=3
NAND:  zs->cs_regmap 0000000000000000
zx_sfc_probe: enter
zx_sfc_probe: done
spi_nand spi-flash@0: READ ID data: c8-92-c8, GigaDevice/Esmt SPI NAND was found                                              .
spi_nand spi-flash@0: 256 MiB, block size: 128 KiB, page size: 2048, OOB size: 6                                              4
spinand name:spi-nand0
Creating 15 MTD partitions on "spi-nand0":
0 MiB
Loading Environment from NAND... OK
In:    serial
Out:   serial
Err:   serial
clk_pll env is not setted, core clk won't change
read partition others
Size not on a page boundary (0x800), rounding to 0x800
Reading 2048 byte(s) (1 page(s)) at offset 0x00580000
[ERROR] SOFT VID(0x13300005) set failed, please set it again!
vid is [5]
enter outerphy info init!
get board_info_id by fdt,the phy_id is 0x5
Net:   rx data disable
The initial value of mdio_8226_id is 1.
innerGeLedPolarSet 1
innerGeLedPolarSet 1
innerGeLedPolarSet 1
innerGeLedPolarSet 1
mdio_miiphy_initialize ok
enter gpon pon pll cfg
mode_xgpon_nsyn_cfg_133
com_pll_lock_ready
rx los =0 rx data in
cdr_lock_ready
pon serdes init succeed
[get_dts_bosa_and_switch_ponmode_info] bosa_and_switch_ponmode_info=0x5200040.
[zx_pon_mode_init] switch_ponmode=0x40,multi_bosa_en=0x0,bosa_type=0x2.
read partition others
Reading 4096 byte(s) (2 page(s)) at offset 0x00000000
[zx_get_private_profile_uint] pKeyName=skyregioncode value=307 tmp=0x00000133
[zx_pon_mode_init]regioncode = 307
read partition others
Reading 4096 byte(s) (2 page(s)) at offset 0x00000000
[zx_get_private_profile_uint] pKeyName=factoryrestore value=0 tmp=0x00000000
read partition others
Reading 4096 byte(s) (2 page(s)) at offset 0x00000000
[zx_get_private_profile_uint] pKeyName=UpModeInfo value=64 tmp=0x00000040
[up_mode_get] UpModeInfo=0x40 ponmode_auto_en=0 upmode=0x40 lan_up_port=0 wlan_u                                              p_port=0
[up_mode_check_verify] upmode=0x40 ponmode_auto_en=0 lan_up_port=0 wlan_up_port=                                              0
read partition others
Reading 4096 byte(s) (2 page(s)) at offset 0x00000000
[zx_get_private_profile_uint] pKeyName=UpModeInfo value=64 tmp=0x00000040
[modify_bootargs_UpModeInfo] UpModeInfo_str=UpModeInfo=0x00000040
eth0
Hit any key to stop autoboot:  0
=> nand read 0x84000000 0x4200000 0x20000

NAND read: device 0 offset 0x4200000, size 0x20000
 131072 bytes read: OK
=>  mw 0x8400008c 0x30303030 1
=>  md 0x84000080 0x8
84000080: 646f636e 78303d65 30303030 30303030    ncode=0x00000000
84000090: 6361662c 79726f74 74736572 3d65726f    ,factoryrestore=
=>  nand erase 0x4200000 0x20000

NAND erase: device 0 offset 0x4200000, size 0x20000
MTD device GN25L95_datas not found, ret -19
Erasing at 0x4200000 -- 100% complete.
OK
=>  nand write 0x84000000 0x4200000 0x20000

NAND write: device 0 offset 0x4200000, size 0x20000
 131072 bytes written: OK
=> zxboot

```
