// SPDX-License-Identifier: GPL-2.0-only
/*
 * SK-D840N first-stage LAN2: SMAC1, NPPT port 2, MDIO0 PHY 0xb.
 *
 * Register provenance (ZWRT/target/linux/zte/patches-7.3):
 *  250-mdio: MDIO transactions; 405-direct-ge: internal PHY wakeup;
 *  320-interfaces: descriptor layout, ring geometry, register offsets;
 *  330-datapath: SMAC, IDM configuration, doorbells/completions/refill;
 *  340-tables: SPA/MF/PRO/SDT layout and direct-port ingress contract;
 *  100-clk: TOPCRM 0x48 IDM ACLK bit 0 (1 = clock enabled).
 * Port mapping is from the SK-D840N + xgpon-onu DTS, not the generic
 * direct-ge driver's default lan1..lan4 names.
 *
 * This is an INHERITED-NPPT driver, not a cold NPPT initializer. There is
 * no evidenced SMAC-local DMA bypass. Firmware must leave BMU/PPU/SE/TM
 * initialized for direct Ethernet, but IDM must be unused on first start.
 * Reject incompatible handoffs rather than inventing a PPU program or
 * borrowing unknown firmware RX buffers. Structural checks below cannot
 * authenticate the inherited microcode or prove its entire table image.
 *
 * DMA is allocated at start from the U-Boot malloc heap, inside the
 * U-Boot LMB reservation and outside kernel preparation/HTTP upload RAM.
 * All published rings/buffers survive stop/error/remove; nothing which
 * DMA could still reference is returned to an allocator. stop gates IDM
 * ACLK after disabling LAN2 and waiting for TX completion. A fatal DMA
 * error requires reset: uncertain descriptors are never resubmitted.
 * A later OS must reinitialize IDM before reopening ingress/IDM clocks.
 */
#include <console.h>
#include <cpu_func.h>
#include <dm.h>
#include <dm/device_compat.h>
#include <dm/ofnode.h>
#include <net.h>
#include <miiphy.h>
#include <mapmem.h>
#include <lmb.h>
#include <malloc.h>
#include <env.h>
#include <u-boot/crc.h>
#include <asm/io.h>
#include <asm/global_data.h>
#include <asm/system.h>
#include <asm/unaligned.h>
#include <linux/bitfield.h>
#include <linux/build_bug.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <linux/mii.h>
#include <time.h>

DECLARE_GLOBAL_DATA_PTR;

#define ZX_PORT			2
#define ZX_SMAC_INDEX		1
#define ZX_PHY_ADDR		0xb
#define ZX_SMAC(i)		(0x40000 * ((i) + 1))
#define ZX_IDM			0x280000
#define ZX_RESET		0x2c0004
#define ZX_NP_READY		0x0080
#define ZX_NP_READY_MASK		0x01fd
#define ZX_PON_GATE		0x48
#define ZX_IDM_ACLK		BIT(0)
#define ZX_REQUIRED_CLOCKS	(BIT(0) | BIT(1) | BIT(2) | BIT(7))
#define ZX_SOPC_GATE		BIT(4)
#define ZX_SOPC_READY		(0x34294 + 4 * ZX_SMAC_INDEX)
#define ZX_SOPC_SEND		(0x342b0 + 4 * ZX_SMAC_INDEX)
#define ZX_SPA_CMD		0x8054
#define ZX_SPA_DONE		0x8058
#define ZX_SPA_DATA		0x805c
#define ZX_SPA_READ		BIT(27)
#define ZX_SPA_GATE		BIT(12)
#define ZX_SPA_MAC_HI		0x8300
#define ZX_SPA_MAC_LO		0x8304
#define ZX_SMMU_CMD		0x48004
#define ZX_SMMU_ADDR		0x48008
#define ZX_SMMU_DONE		0x4801c
#define ZX_SMMU_RDATA		0x48024
#define ZX_MF_BLOCK		17106
#define ZX_PRO_BLOCK		21266
#define ZX_PORT_TYPE_BLOCK	23026
#define ZX_RX_QUEUES		24
#define ZX_CPU_RX_QUEUES		16
#define ZX_RX_DEPTH		2048
#define ZX_TX_QUEUES		4
#define ZX_TX_DEPTH		1024
#define ZX_TX_QUEUE		1
#define ZX_TX_DOORBELL		0x00a0 /* 4 * (queue + 39) */
#define ZX_TX_DONE		0x00ac /* 4 * (queue + 42) */
#define ZX_RX_RELEASE		0x0088
#define ZX_BP_REFILL		0x0100
#define ZX_BP_DEPTH		4096
#define ZX_FREE_SIZE		0xc8000
#define ZX_POOL_COUNT		64
#define ZX_PAGE_SIZE		4096
#define ZX_PAYLOAD_OFFSET	256
#define ZX_FRAME_MAX		1536
#define ZX_DMA_SIZE		0x400000
#define ZX_RX_DESC_SIZE		(ZX_RX_QUEUES * ZX_RX_DEPTH * 32)
#define ZX_TX_DESC_SIZE		(ZX_TX_QUEUES * ZX_TX_DEPTH * 32)
#define ZX_RX_NC_SIZE		SZ_2M
#define ZX_TX_OFFSET		ZX_RX_NC_SIZE
#define ZX_FREE_OFFSET		(ZX_TX_OFFSET + ZX_TX_DESC_SIZE)
#define ZX_POOL_OFFSET		ALIGN(ZX_FREE_OFFSET + ZX_FREE_SIZE, ZX_PAGE_SIZE)
#define ZX_BOUNCE_OFFSET	(ZX_POOL_OFFSET + ZX_POOL_COUNT * ZX_PAGE_SIZE)
#define ZX_TX_TIMEOUT_US		100000

struct zx_desc {
	__le32 address;
	__le32 length_flags;
	__le32 metadata[6];
};

static_assert(sizeof(struct zx_desc) == 32);
static_assert(ZX_RX_DESC_SIZE <= ZX_RX_NC_SIZE);
static_assert(ZX_RX_NC_SIZE == MMU_SECTION_SIZE);
static_assert(ZX_BOUNCE_OFFSET + ZX_PAGE_SIZE <= ZX_DMA_SIZE);

struct zx_eth_priv {
	struct udevice *dev;
	struct udevice *mdio;
	void __iomem *base;
	void __iomem *pps;
	void __iomem *top;
	phys_addr_t dma_phys;
	u8 *dma;
	struct zx_desc *rx;
	struct zx_desc *tx;
	__be32 *bp;
	u16 rx_cons[ZX_CPU_RX_QUEUES];
	u16 bp_prod;
	u16 tx_done;
	u16 tx_prod;
	bool posted[ZX_POOL_COUNT];
	bool owned;
	bool running;
	bool fault;
	bool gated;
	bool tx_pending;
	bool rx_uncached;
	int held_buf;
	int held_queue;
	int held_len;
	u8 cursor;
};

/* Payload cache maintenance only: RX descriptors use a noncacheable mapping. */
static void zx_invalidate(const void *ptr, size_t size)
{
	ulong start = (ulong)ptr & ~(ARCH_DMA_MINALIGN - 1);
	ulong end = ALIGN((ulong)ptr + size, ARCH_DMA_MINALIGN);

	invalidate_dcache_range(start, end);
}

static void zx_flush(const void *ptr, size_t size)
{
	ulong start = (ulong)ptr & ~(ARCH_DMA_MINALIGN - 1);
	ulong end = ALIGN((ulong)ptr + size, ARCH_DMA_MINALIGN);

	flush_dcache_range(start, end);
}

static void zx_update(void __iomem *reg, u32 clear, u32 set)
{
	writel((readl(reg) & ~clear) | set, reg);
}

static void zx_smac_down(struct zx_eth_priv *priv)
{
	writel(0, priv->base + ZX_SOPC_SEND);
	zx_update(priv->base + ZX_SMAC(ZX_SMAC_INDEX), 3, 0);
	readl(priv->base + ZX_SMAC(ZX_SMAC_INDEX));
}

static void zx_gate(struct zx_eth_priv *priv)
{
	/* The backing store remains reserved even if an AXI transfer was in flight. */
	mb();
	zx_update(priv->top + ZX_PON_GATE, ZX_IDM_ACLK, 0);
	readl(priv->top + ZX_PON_GATE);
	/* Complete the gate write before any subsequent CPU ownership change. */
	mb();
	priv->gated = true;
	priv->running = false;
}

static int zx_fault(struct zx_eth_priv *priv, const char *reason)
{
	dev_err(priv->dev, "%s; DMA storage retained, reset required\n", reason);
	zx_smac_down(priv);
	zx_gate(priv);
	priv->fault = true;
	return -EIO;
}

static int zx_spa_read(struct zx_eth_priv *priv, u32 mem, u32 addr, u32 *data)
{
	u32 gate = readl(priv->base + 0xb8);
	u32 status;
	int ret;

	if (gate & ZX_SPA_GATE)
		writel(gate & ~ZX_SPA_GATE, priv->base + 0xb8);
	ret = readl_poll_sleep_timeout(priv->base + ZX_SPA_DONE, status,
				       status & BIT(0), 1, 1000);
	if (ret)
		goto out;
	zx_update(priv->base + ZX_SPA_CMD, GENMASK(27, 0),
		  ZX_SPA_READ | mem << 20 | addr);
	ret = readl_poll_sleep_timeout(priv->base + ZX_SPA_DONE, status,
				       status & BIT(0), 1, 1000);
	if (!ret)
		*data = readl(priv->base + ZX_SPA_DATA);
out:
	if (gate & ZX_SPA_GATE)
		writel(gate, priv->base + 0xb8);
	return ret;
}

static int zx_smmu_read(struct zx_eth_priv *priv, u32 block, u32 data[4])
{
	u32 gate = readl(priv->pps + 0x1c);
	u32 status;
	bool paused = (gate & GENMASK(12, 0)) == 1;
	int ret, i;

	if (paused)
		writel(gate & ~BIT(0), priv->pps + 0x1c);
	ret = readl_poll_sleep_timeout(priv->pps + ZX_SMMU_DONE, status,
				       status & 3, 1, 1000);
	if (ret)
		goto out;
	zx_update(priv->pps + ZX_SMMU_ADDR, GENMASK(27, 0), block << 7);
	zx_update(priv->pps + ZX_SMMU_CMD, GENMASK(31, 11), 0x0c000000);
	ret = readl_poll_sleep_timeout(priv->pps + ZX_SMMU_DONE, status,
				       status & 3, 1, 1000);
	if (!ret)
		for (i = 0; i < 4; i++)
			data[i] = readl(priv->pps + ZX_SMMU_RDATA + 4 * (3 - i));
out:
	if (paused)
		writel(gate, priv->pps + 0x1c);
	return ret;
}

static u16 zx_rx_count(struct zx_eth_priv *priv, unsigned int queue)
{
	unsigned int index = (queue & 7) >> 1;
	u32 word = readl(priv->base + ZX_IDM +
			 4 * (index + (queue < 8 ? 49 : 53)));

	return queue & 1 ? word >> 16 : word & 0xffff;
}

/* Exact LAN PRO image from patch 340, including local-destination reasons. */
static const u32 zx_lan_pro[16][4] = {
	{ 0x40024002, 0x14144002, 0x58181818, 0x58185818 },
	{ 0x58185818, 0x58185818, 0x58185818, 0x58185818 },
	{ 0x58185818, 0x58185818, 0x58185818, 0x58185818 },
	{ 0x58185818, 0x58185818, 0x58185818, 0x58185012 },
	{ 0x50125818, 0x58185818, 0x58185818, 0x58185818 },
	{ 0x58185818, 0x58185818, 0x58181818, 0x18181818 },
	{ 0x18185818, 0x58185818, 0x58185818, 0x58185818 },
	{ 0x58185818, 0x58185818, 0x58185818, 0x58185818 },
	{ 0x58185818, 0x58185818, 0x58185818, 0x18185818 },
	{ 0x08085818, 0x48084002, 0x58180808, 0x48084808 },
	{ 0x54145414, 0x58185414, 0x58184014, 0x58185818 },
	{ 0x58185818, 0x58185818, 0x58185818, 0x58185818 },
	{ 0x48084808, 0x58185818, 0x58185818, 0x58185818 },
	{ 0x58185818, 0x58185818, 0x58185818, 0x58185818 },
	{ 0x58185818, 0x58185818, 0x58185818, 0x58185818 },
	{ 0x58185818, 0x58185818, 0x58185818, 0x58185818 },
};

static bool zx_vendor_ram(u32 address, u64 size)
{
	/* Low 128 MiB belongs to this U-Boot/HTTP; EL3 starts at 0x9ff70000. */
	return size && address >= 0x88000000U &&
	       (u64)address + size <= 0x9ff70000ULL;
}

static int zx_check_backing(struct zx_eth_priv *priv)
{
	u32 normal_groups = readl(priv->base + 0x3c058);
	u32 jumbo_groups = readl(priv->base + 0x3c05c);
	u32 lengths = readl(priv->base + 0x68);
	u64 normal_bytes, jumbo_bytes;

	if (normal_groups > 255 || jumbo_groups > 255 ||
	    !(lengths & 0xffff) || !(lengths >> 16))
		return -EOPNOTSUPP;
	normal_bytes = (u64)(normal_groups + 1) * 32 * (lengths & 0xffff);
	jumbo_bytes = (u64)(jumbo_groups + 1) * 32 * (lengths >> 16);
	if (!zx_vendor_ram(readl(priv->base + 0x54), 0x10000) ||
	    !zx_vendor_ram(readl(priv->base + 0x58), 0x10000) ||
	    !zx_vendor_ram(readl(priv->base + 0x5c), 0x200000) ||
	    !zx_vendor_ram(readl(priv->base + 0x60), normal_bytes) ||
	    !zx_vendor_ram(readl(priv->base + 0x64), jumbo_bytes))
		return -EOPNOTSUPP;
	/* Single 16 MiB hash bulk, as in patch 330 se_hash_prepare(). */
	if (readl(priv->pps + 0x44000) > 0xfffff ||
	    !zx_vendor_ram(readl(priv->pps + 0x44000) << 12, 0x1000000) ||
	    (readl(priv->pps + 0x50208) & GENMASK(8, 1)) != BIT(1) ||
	    readl(priv->pps + 0x50280) != 18 ||
	    readl(priv->pps + 0x50284))
		return -EOPNOTSUPP;
	return 0;
}

static int zx_check_handoff(struct zx_eth_priv *priv)
{
	static const unsigned int pkt_type[] = { 0, 1, 128, 129 };
	u32 value, data[4];
	int i, ret;

	if ((readl(priv->top + ZX_PON_GATE) & ZX_REQUIRED_CLOCKS) !=
	    ZX_REQUIRED_CLOCKS ||
	    (readl(priv->base + ZX_NP_READY) & ZX_NP_READY_MASK) !=
	    ZX_NP_READY_MASK || !readl(priv->base + 0x3c000)) {
		dev_err(priv->dev, "NPPT/BMU/clocks not initialized by firmware\n");
		return -EOPNOTSUPP;
	}
	ret = zx_check_backing(priv);
	if (ret) {
		dev_err(priv->dev, "inherited BMU/SE backing layout is unsupported\n");
		return ret;
	}
	/* Reset bit 31 is shared NPPT bring-up state, not a PON-idle proof. */
	for (i = 0; i < 4; i++) {
		if (i != ZX_SMAC_INDEX &&
		    (readl(priv->base + ZX_SMAC(i)) & 3))
			goto busy;
	}
	if ((readl(priv->base + 0x140010) & BIT(0)) ||
	    (readl(priv->base + 0x180010) & BIT(0)))
		goto busy;
	/* Unused IDM only: there is no evidenced firmware RX-pool drain ABI. */
	if (readl(priv->base + ZX_IDM + 4) ||
	    readl(priv->base + ZX_IDM + 8) ||
	    readl(priv->base + ZX_IDM + 0x104))
		goto busy;
	for (i = 0; i < ZX_CPU_RX_QUEUES; i++)
		if (zx_rx_count(priv, i))
			goto busy;

	ret = zx_spa_read(priv, 0, 0, &value);
	if (ret)
		return ret;
	if ((value & GENMASK(23, 0)) != 0x463)
		goto route;
	ret = zx_spa_read(priv, ZX_PORT, 0, &value);
	if (ret)
		return ret;
	if ((value & GENMASK(23, 0)) != 0x463)
		goto route;
	ret = zx_spa_read(priv, ZX_PORT, 19, &value);
	if (ret)
		return ret;
	if (value != 0x148c0000)
		goto route;
	ret = zx_spa_read(priv, 15, 19, &value);
	if (ret)
		return ret;
	if (!(value & BIT(18)))
		goto route;
	ret = zx_smmu_read(priv, ZX_MF_BLOCK + 15, data);
	if (ret)
		return ret;
	if (!(data[3] & BIT(18)))
		goto route;
	ret = zx_smmu_read(priv, ZX_MF_BLOCK + ZX_PORT, data);
	if (ret)
		return ret;
	if (data[1] != 0x0e014400 || data[2] != 0x1f1 ||
	    data[3] != 0x148c0000)
		goto route;
	ret = zx_smmu_read(priv, ZX_PORT_TYPE_BLOCK + ZX_PORT, data);
	if (ret)
		return ret;
	if (data[0] != 0x40 || !(data[3] & BIT(31)))
		goto route;
	ret = zx_smmu_read(priv, 12288, data); /* VID 0 */
	if (ret)
		return ret;
	if (data[0] != 0xffc00000 || data[1] != 0xffff ||
	    data[2] != 0xffffffff || data[3] != 0x3fff)
		goto route;
	for (i = 0; i < ARRAY_SIZE(zx_lan_pro); i++) {
		ret = zx_smmu_read(priv, ZX_PRO_BLOCK + ZX_PORT * 16 + i, data);
		if (ret)
			return ret;
		if (memcmp(data, zx_lan_pro[i], sizeof(data)))
			goto route;
	}
	for (i = 0; i < ARRAY_SIZE(pkt_type); i++) {
		ret = zx_spa_read(priv, 0x40, pkt_type[i], &value);
		if (ret)
			return ret;
		if (value != 0x00f7c000)
			goto route;
	}
	return 0;
busy:
	dev_err(priv->dev, "shared NPPT ingress/IDM already owned; takeover refused\n");
	return -EBUSY;
route:
	dev_err(priv->dev, "inherited PPU direct-LAN2 route is incompatible\n");
	return -EOPNOTSUPP;
}

static int zx_phy_read(struct zx_eth_priv *priv, int reg)
{
	return dm_mdio_read(priv->mdio, ZX_PHY_ADDR, MDIO_DEVAD_NONE, reg);
}

static int zx_phy_write(struct zx_eth_priv *priv, int reg, u16 value)
{
	return dm_mdio_write(priv->mdio, ZX_PHY_ADDR, MDIO_DEVAD_NONE, reg, value);
}

static int zx_phy_start(struct zx_eth_priv *priv)
{
	ofnode phy = ofnode_parse_phandle(dev_ofnode(priv->dev), "phy-handle", 0);
	ulong start;
	int ret, id1, id2, control, status;

	if (!ofnode_valid(phy) ||
	    ofnode_read_u32_default(phy, "reg", -1) != ZX_PHY_ADDR)
		return -EINVAL;
	ret = uclass_get_device_by_ofnode(UCLASS_MDIO, ofnode_get_parent(phy),
					 &priv->mdio);
	if (ret)
		return ret;
	id1 = zx_phy_read(priv, MII_PHYSID1);
	id2 = zx_phy_read(priv, MII_PHYSID2);
	if (id1 < 0 || id2 < 0)
		return id1 < 0 ? id1 : id2;
	if ((!id1 && !id2) || (id1 == 0xffff && id2 == 0xffff))
		return -ENODEV;
	/* phy_zxicge_init()/zte_set_gephy_enable(), patch 405. */
	ret = zx_phy_write(priv, 0x17, 0x2448);
	if (ret)
		return ret;
	ret = zx_phy_write(priv, 0x15, 0);
	if (ret)
		return ret;
	/* First phase advertises 1000BASE-T full duplex only. */
	ret = zx_phy_write(priv, MII_ADVERTISE, ADVERTISE_CSMA);
	if (ret)
		return ret;
	control = zx_phy_read(priv, MII_CTRL1000);
	if (control < 0)
		return control;
	ret = zx_phy_write(priv, MII_CTRL1000,
			   (control & ~(ADVERTISE_1000HALF | ADVERTISE_1000FULL)) |
			   ADVERTISE_1000FULL);
	if (ret)
		return ret;
	control = zx_phy_read(priv, MII_BMCR);
	if (control < 0)
		return control;
	ret = zx_phy_write(priv, MII_BMCR,
			   (control & ~(BMCR_PDOWN | BMCR_ISOLATE | BMCR_LOOPBACK)) |
			   BMCR_ANENABLE | BMCR_ANRESTART);
	if (ret)
		return ret;
	start = get_timer(0);
	do {
		if (ctrlc())
			return -EINTR;
		status = zx_phy_read(priv, MII_BMSR); /* clear latched link */
		if (status < 0)
			return status;
		status = zx_phy_read(priv, MII_BMSR);
		if (status < 0)
			return status;
		if ((status & (BMSR_LSTATUS | BMSR_ANEGCOMPLETE)) ==
		    (BMSR_LSTATUS | BMSR_ANEGCOMPLETE)) {
			status = zx_phy_read(priv, MII_STAT1000);
			if (status < 0)
				return status;
			if (status & LPA_1000FULL)
				return 0;
		}
		mdelay(10);
	} while (get_timer(start) < 10000);
	dev_err(priv->dev, "LAN2 requires a 1000BASE-T full-duplex link\n");
	return -ETIMEDOUT;
}

static int zx_smac_up(struct zx_eth_priv *priv)
{
	void __iomem *smac = priv->base + ZX_SMAC(ZX_SMAC_INDEX);
	u32 gate, reset, value;
	int ret;

	zx_update(priv->base + 0x200018, 0, BIT(12));
	zx_update(priv->base + 0x14 + 4 * ZX_SMAC_INDEX, GENMASK(25, 23), 0);
	value = readl(priv->base + 0x34 + 4 * ZX_SMAC_INDEX);
	writel((value ?: 0x01010080) & ~BIT(18),
	       priv->base + 0x34 + 4 * ZX_SMAC_INDEX);
	gate = readl(priv->base + 0xb8);
	writel(gate & ~ZX_SOPC_GATE, priv->base + 0xb8);
	writel(0, priv->base + ZX_SOPC_SEND);
	writel(0x00ba2200, smac);
	reset = readl(priv->base + ZX_RESET);
	writel(reset & ~BIT(ZX_SMAC_INDEX), priv->base + ZX_RESET);
	udelay(1800);
	writel(reset | BIT(ZX_SMAC_INDEX), priv->base + ZX_RESET);
	writel(0x3fff, smac + 4);
	writel(0x80000001, smac + 8);
	writel(0xffff0006, smac + 0x18);
	writel(0x00011200, smac + 0xe0);
	zx_update(smac + 0xb00, 0, BIT(9));
	zx_update(smac + 0xd00, 0, BIT(1));
	zx_update(smac + 0xd30, 0, BIT(5));
	/* 330 smac_link_up: GMII 1000M/full, RX_EN|TX_EN. */
	writel((0x00fa2203 & ~BIT(15)) | BIT(13), smac);
	zx_update(priv->base + 0x343f0, BIT(ZX_SMAC_INDEX), 0);
	ret = readl_poll_sleep_timeout(priv->base + ZX_SOPC_READY, value,
				       value & BIT(0), 100, 10000);
	if (!ret) {
		/* Vendor SOPC settle interval: 4295..4395 us, patch 330. */
		mdelay(5);
		writel(1, priv->base + ZX_SOPC_SEND);
	} else {
		zx_smac_down(priv);
	}
	writel(gate, priv->base + 0xb8);
	return ret;
}

static u8 *zx_buffer(struct zx_eth_priv *priv, unsigned int index)
{
	return priv->dma + ZX_POOL_OFFSET + index * ZX_PAGE_SIZE + ZX_PAYLOAD_OFFSET;
}

static void zx_post_buffer(struct zx_eth_priv *priv, unsigned int index)
{
	u32 address = priv->dma_phys + ZX_POOL_OFFSET + index * ZX_PAGE_SIZE +
		      ZX_PAYLOAD_OFFSET;

	/* Flush+invalidate ownership before DMA may write this payload again. */
	zx_flush(zx_buffer(priv, index), ZX_PAGE_SIZE - ZX_PAYLOAD_OFFSET);
	zx_invalidate(zx_buffer(priv, index), ZX_PAGE_SIZE - ZX_PAYLOAD_OFFSET);
	priv->bp[priv->bp_prod] = cpu_to_be32(address);
	zx_flush(&priv->bp[priv->bp_prod], sizeof(*priv->bp));
	priv->bp_prod = (priv->bp_prod + 1) & (ZX_BP_DEPTH - 1);
	priv->posted[index] = true;
}

static void zx_idm_init(struct zx_eth_priv *priv)
{
	void __iomem *idm = priv->base + ZX_IDM;
	u32 value;
	unsigned int i;

	/* RX descriptors are Device/noncacheable; do not run cached memset on them. */
	memset_io(priv->rx, 0, ZX_RX_NC_SIZE);
	memset(priv->dma + ZX_RX_NC_SIZE, 0, ZX_DMA_SIZE - ZX_RX_NC_SIZE);
	zx_flush(priv->dma + ZX_RX_NC_SIZE, ZX_DMA_SIZE - ZX_RX_NC_SIZE);
	/* Geometry/configuration exactly follows patch 330 idm_tx_configure(). */
	value = readl(idm);
	value |= 0x000f0000;
	value = (value & 0xf00fffff) | 0x00f00000;
	value |= 0x00003000;
	value = (value & 0x8fffffff) | BIT(28);
	writel(value, idm);
	writel(priv->dma_phys, idm + 8);
	writel(0, idm + 0xc);
	writel(128, idm + 0x10);
	for (i = 0x14; i <= 0x34; i += 4)
		writel(0x00800080, idm + i);
	writel(50000, idm + 0x38);
	writel(0x07ffffff, idm + 0x40); /* polling: all interrupts masked */
	writel(0, idm + 0x44);
	writel(0x00ff0000, idm + 0x48);
	writel(0, idm + 0x4c);
	writel(0, idm + 0x50);
	writel(0x06060606, idm + 0x54);
	writel(0x00060606, idm + 0x58);
	writel(0x07070707, idm + 0x5c);
	writel(0x07070707, idm + 0x60);
	writel(0x7c1, idm + 0x6c);
	writel(ZX_RX_DEPTH - 1, idm + 0x70);
	writel(0x210, idm + 0x74);
	writel(20, idm + 0x90);
	writel(1, idm + 0x94);
	writel(0, idm + 0xc0);
	writel(0, idm + 0x124);
	writel(0xf49, idm + 0x3fc);
	writel(7, idm + 0x5c0);
	writel(priv->dma_phys + ZX_FREE_OFFSET, idm + 0x104);
	writel(priv->dma_phys + ZX_FREE_OFFSET + 0x4000, idm + 0x108);
	writel(priv->dma_phys + ZX_FREE_OFFSET + 0x8000, idm + 0x118);
	writel(priv->dma_phys + ZX_FREE_OFFSET + 0x48000, idm + 0x11c);
	writel(priv->dma_phys + ZX_FREE_OFFSET + 0x88000, idm + 0x408);
	writel(0x3d00, idm + 0x10c);
	writel(0x3d00, idm + 0x110);
	writel(0x3d00, idm + 0x40c);
	priv->tx_done = readl(idm + ZX_TX_DONE) & 0xffff;
	priv->tx_prod = priv->tx_done & (ZX_TX_DEPTH - 1);
	writel(priv->dma_phys + ZX_TX_OFFSET, idm + 4);
	priv->owned = true;
	for (i = 0; i < ZX_POOL_COUNT; i++)
		zx_post_buffer(priv, i);
	/* Publish the complete BE supply ring before its initial credit count. */
	wmb();
	writel(ZX_POOL_COUNT, idm + ZX_BP_REFILL);
}

static int zx_write_hwaddr(struct udevice *dev)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	struct eth_pdata *pdata = dev_get_plat(dev);

	/* eth-uclass calls this during enumeration; keep enumeration passive. */
	if (!priv->running)
		return 0;
	if (!is_valid_ethaddr(pdata->enetaddr))
		return -EINVAL;
	writel(get_unaligned_be32(pdata->enetaddr + 2), priv->base + ZX_SPA_MAC_HI);
	zx_update(priv->base + ZX_SPA_MAC_LO, GENMASK(15, 0),
		  get_unaligned_be16(pdata->enetaddr));
	return 0;
}

static int zx_read_rom_hwaddr(struct udevice *dev)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	struct eth_pdata *pdata = dev_get_plat(dev);
	const char *serial;
	u32 hi, lo, hash;
	int i;

	/* Do not enable NPPT just to read a MAC at boot. */
	if (readl(priv->top + ZX_PON_GATE) & BIT(2)) {
		for (i = 0; i < 8; i++) {
			hi = readl(priv->base + ZX_SPA_MAC_HI + i * 8);
			lo = readl(priv->base + ZX_SPA_MAC_LO + i * 8);
			put_unaligned_be16(lo & 0xffff, pdata->enetaddr);
			put_unaligned_be32(hi, pdata->enetaddr + 2);
			if (is_valid_ethaddr(pdata->enetaddr))
				return 0;
		}
	}
	/* eth-uclass also honors ethaddr and permits an explicit override. */
	if (eth_env_get_enetaddr("ethaddr", pdata->enetaddr))
		return 0;
	serial = env_get("serial#");
	if (serial && *serial) {
		/* Stable local address only when a per-device identity is supplied. */
		hash = crc32(0, (const u8 *)serial, strlen(serial));
		pdata->enetaddr[0] = 0x02;
		pdata->enetaddr[1] = 0x13;
		put_unaligned_be32(hash, pdata->enetaddr + 2);
		printf("LAN2: using local MAC %pM derived from serial#; ethaddr overrides it\n",
		       pdata->enetaddr);
		return 0;
	}
	memset(pdata->enetaddr, 0, ETH_ALEN);
	dev_err(dev, "no inherited MAC or serial#; set a unique ethaddr\n");
	return -ENODATA;
}

static int zx_alloc_dma(struct zx_eth_priv *priv)
{
	phys_addr_t page;

	if (priv->dma)
		return 0;
	if (!dcache_status() || !gd->arch.tlb_emerg) {
		dev_err(priv->dev, "RX descriptors require initialized ARMv8 MMU tables\n");
		return -EOPNOTSUPP;
	}
	/* Isolate a complete 2 MiB MMU block; never change another heap user's PTE. */
	priv->dma = memalign(MMU_SECTION_SIZE, ZX_DMA_SIZE);
	if (!priv->dma)
		return -ENOMEM;
	priv->dma_phys = map_to_sysmem(priv->dma);
	/* Keep all 62 MiB of kernel preparation and all 32 MiB of HTTP RAM. */
	if (priv->dma_phys < 0x86000000ULL ||
	    priv->dma_phys + ZX_DMA_SIZE > 0x88000000ULL ||
	    !IS_ALIGNED(priv->dma_phys, MMU_SECTION_SIZE))
		goto invalid;
	for (page = priv->dma_phys; page < priv->dma_phys + ZX_DMA_SIZE;
	     page += ZX_PAGE_SIZE) {
		if (!lmb_is_reserved_flags(page, LMB_NOOVERWRITE))
			goto invalid;
	}
	/*
	 * Two 32-byte RX descriptors share a Cortex-A53 cache line. Making this
	 * exclusively owned block noncacheable permits an aligned 32-bit ready
	 * clear without writing back a neighboring descriptor owned by DMA.
	 * This uses the same ARM MMU API as zynq_gem/mvneta, on a whole L2 block:
	 * no extra page-table split or arch/board changes are needed.
	 */
	zx_flush(priv->dma, ZX_RX_NC_SIZE);
	zx_invalidate(priv->dma, ZX_RX_NC_SIZE);
	mmu_set_region_dcache_behaviour(priv->dma_phys, ZX_RX_NC_SIZE, DCACHE_OFF);
	priv->rx_uncached = true;
	priv->rx = (struct zx_desc *)priv->dma;
	priv->tx = (struct zx_desc *)(priv->dma + ZX_TX_OFFSET);
	priv->bp = (__be32 *)(priv->dma + ZX_FREE_OFFSET);
	return 0;
invalid:
	dev_err(priv->dev, "DMA allocation is outside reserved U-Boot heap\n");
	free(priv->dma);
	priv->dma = NULL;
	return -ERANGE;
}

static int zx_start(struct udevice *dev)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	int ret;

	if (priv->fault)
		return -EIO;
	if (priv->running)
		return 0;
	if (!priv->owned) {
		ret = zx_check_handoff(priv);
		if (ret)
			return ret;
		ret = zx_alloc_dma(priv);
		if (ret)
			return ret;
	} else if (priv->gated) {
		zx_update(priv->top + ZX_PON_GATE, 0, ZX_IDM_ACLK);
		readl(priv->top + ZX_PON_GATE);
		priv->gated = false;
	}
	zx_smac_down(priv);
	/* Internal GE PHYs require the NPPT 25 MHz reference before MDIO. */
	zx_update(priv->base + 0x200018, 0, BIT(12));
	ret = zx_phy_start(priv);
	if (ret)
		goto fail;
	if (!priv->owned)
		zx_idm_init(priv);
	priv->running = true;
	ret = zx_write_hwaddr(dev);
	if (ret)
		goto fail;
	ret = zx_smac_up(priv);
	if (ret)
		goto fail;
	printf("LAN2: SMAC1 / MDIO0 PHY 0xb, 1000 Mbps full duplex (inherited NPPT)\n");
	return 0;
fail:
	zx_smac_down(priv);
	if (priv->owned) {
		zx_gate(priv);
	} else {
		/* No DMA address was published; restore ordinary heap attributes. */
		if (priv->rx_uncached) {
			mmu_set_region_dcache_behaviour(priv->dma_phys, ZX_RX_NC_SIZE,
						DCACHE_WRITEBACK);
			priv->rx_uncached = false;
		}
		free(priv->dma);
		priv->dma = NULL;
	}
	return ret;
}

static int zx_tx_wait(struct zx_eth_priv *priv)
{
	u32 done;
	u16 delta;
	int ret;

	if (!priv->tx_pending)
		return 0;
	ret = readl_poll_sleep_timeout(priv->base + ZX_IDM + ZX_TX_DONE, done,
				       (u16)(done - priv->tx_done) != 0,
				       10, ZX_TX_TIMEOUT_US);
	if (ret)
		return ret;
	delta = (u16)(done - priv->tx_done);
	if (delta != 1)
		return -EIO;
	/* Observe the completion before reusing the TX descriptor and bounce. */
	mb();
	priv->tx_done = done;
	priv->tx_prod = (priv->tx_prod + 1) & (ZX_TX_DEPTH - 1);
	priv->tx_pending = false;
	return 0;
}

static int zx_send(struct udevice *dev, void *packet, int length)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	struct zx_desc *desc;
	u8 *bounce = priv->dma + ZX_BOUNCE_OFFSET;
	int ret, size;

	if (!priv->running || priv->fault)
		return -ENETDOWN;
	if (length < ETH_HLEN || length > ZX_FRAME_MAX)
		return -EMSGSIZE;
	if (priv->tx_pending)
		return -EBUSY;
	size = max(length, ETH_ZLEN);
	memcpy(bounce, packet, length);
	if (size > length)
		memset(bounce + length, 0, size - length);
	zx_flush(bounce, size);
	desc = priv->tx + ZX_TX_QUEUE * ZX_TX_DEPTH + priv->tx_prod;
	memset(desc, 0, sizeof(*desc));
	desc->address = cpu_to_le32(priv->dma_phys + ZX_BOUNCE_OFFSET);
	desc->length_flags = cpu_to_le32((size << 1) | 0x0f000000);
	desc->metadata[0] = cpu_to_le32(0x00400000 | ZX_PORT << 16);
	desc->metadata[4] = cpu_to_le32(0x08000000);
	zx_flush(desc, sizeof(*desc));
	priv->tx_pending = true;
	/* Payload and descriptor must reach RAM before the TX doorbell. */
	wmb();
	writel(1 << 17, priv->base + ZX_IDM + ZX_TX_DOORBELL);
	ret = zx_tx_wait(priv);
	if (ret) {
		zx_fault(priv, "TX completion timeout/invalid counter");
		return ret;
	}
	return 0;
}

static int zx_release(struct zx_eth_priv *priv)
{
	unsigned int queue = priv->held_queue;
	unsigned int index = priv->held_buf;
	struct zx_desc *desc;

	if (priv->held_buf < 0)
		return -EINVAL;
	desc = priv->rx + queue * ZX_RX_DEPTH + priv->rx_cons[queue];
	/*
	 * Address is the hardware ready marker (patch 330). The RX block is
	 * noncacheable: this aligned word store cannot flush stale neighboring
	 * DMA fields, even when the next descriptor shares a CPU cache line.
	 */
	WRITE_ONCE(desc->address, cpu_to_le32(0));
	priv->rx_cons[queue] = (priv->rx_cons[queue] + 1) & (ZX_RX_DEPTH - 1);
	/* Make the ready clear visible before hardware can reuse the ring slot. */
	wmb();
	writel(1 | (queue << 12), priv->base + ZX_IDM + ZX_RX_RELEASE);
	zx_post_buffer(priv, index);
	/* Publish the recycled BE supply slot before making it available. */
	wmb();
	writel(1, priv->base + ZX_IDM + ZX_BP_REFILL);
	priv->held_buf = -1;
	return 0;
}

static int zx_recv(struct udevice *dev, int flags, uchar **packetp)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	unsigned int scanned;

	*packetp = NULL;
	if (!priv->running || priv->fault)
		return -ENETDOWN;
	if (priv->held_buf >= 0)
		return -EBUSY;
	/* Bounded work even under a flood of malformed/foreign-port packets. */
	for (scanned = 0; scanned < 32; scanned++) {
		struct zx_desc *desc;
		u32 address, word, offset;
		unsigned int queue = priv->cursor++ % ZX_CPU_RX_QUEUES;
		unsigned int index;
		u16 count = zx_rx_count(priv, queue);
		int length;

		if (!count)
			continue;
		if (count > ZX_RX_DEPTH)
			return zx_fault(priv, "RX count exceeds ring capacity");
		desc = priv->rx + queue * ZX_RX_DEPTH + priv->rx_cons[queue];
		address = le32_to_cpu(READ_ONCE(desc->address));
		/* Count can arrive before the DMA ready marker; defer this queue. */
		if (!address)
			continue;
		/* Acquire length/metadata only after observing the nonzero address. */
		rmb();
		word = le32_to_cpu(READ_ONCE(desc->length_flags));
		if (address < priv->dma_phys + ZX_POOL_OFFSET + ZX_PAYLOAD_OFFSET)
			return zx_fault(priv, "RX address outside owned pool");
		offset = address - (priv->dma_phys + ZX_POOL_OFFSET + ZX_PAYLOAD_OFFSET);
		index = offset / ZX_PAGE_SIZE;
		if (offset % ZX_PAGE_SIZE || index >= ZX_POOL_COUNT ||
		    !priv->posted[index])
			return zx_fault(priv, "RX address unknown or already delivered");
		priv->posted[index] = false;
		priv->held_buf = index;
		priv->held_queue = queue;
		length = word & GENMASK(13, 0);
		priv->held_len = length;
		if ((word & (BIT(14) | BIT(15))) ||
		    ((word >> 16) & 0x3f) != ZX_PORT ||
		    length < ETH_HLEN || length > ZX_FRAME_MAX) {
			zx_release(priv);
			continue;
		}
		zx_invalidate(zx_buffer(priv, index), length);
		/* Finish ownership transfer before exposing bytes to the network stack. */
		rmb();
		*packetp = zx_buffer(priv, index);
		return length;
	}
	return -EAGAIN;
}

static int zx_free_pkt(struct udevice *dev, uchar *packet, int length)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);

	if (!priv->running || priv->fault)
		return -ENETDOWN;
	if (priv->held_buf < 0 || packet != zx_buffer(priv, priv->held_buf) ||
	    length != priv->held_len)
		return -EINVAL;
	return zx_release(priv);
}

static void zx_stop(struct udevice *dev)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);

	/* Enumeration must not switch clocks or disturb vendor Ethernet. */
	if (!priv->owned || priv->gated)
		return;
	zx_smac_down(priv);
	if (priv->held_buf >= 0)
		zx_release(priv);
	if (zx_tx_wait(priv))
		priv->fault = true;
	zx_gate(priv);
}

static int zx_probe(struct udevice *dev)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);

	priv->dev = dev;
	priv->held_buf = -1;
	priv->base = dev_remap_addr_name(dev, "nppt");
	priv->pps = dev_remap_addr_name(dev, "pps");
	priv->top = dev_remap_addr_name(dev, "topcrm");
	return priv->base && priv->pps && priv->top ? 0 : -EINVAL;
}

static const struct eth_ops zx_eth_ops = {
	.start = zx_start,
	.send = zx_send,
	.recv = zx_recv,
	.free_pkt = zx_free_pkt,
	.stop = zx_stop,
	.read_rom_hwaddr = zx_read_rom_hwaddr,
	.write_hwaddr = zx_write_hwaddr,
};

static const struct udevice_id zx_eth_ids[] = {
	{ .compatible = "zte,zx279133-uboot-lan2" },
	{ }
};

U_BOOT_DRIVER(zx279133_eth) = {
	.name = "zx279133_eth",
	.id = UCLASS_ETH,
	.of_match = zx_eth_ids,
	.probe = zx_probe,
	.ops = &zx_eth_ops,
	.priv_auto = sizeof(struct zx_eth_priv),
	.plat_auto = sizeof(struct eth_pdata),
	.flags = DM_FLAG_ACTIVE_DMA,
};
