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
 * no evidenced SMAC-local DMA bypass. Firmware must leave clocks, NP global
 * init, PPU/SE/TM routing and microcode initialized for direct Ethernet.
 * Vendor np_init 1 also leaves all four SMACs enabled and IDM active with
 * pending RX credits; takeover stops SMAC/XMAC, drains those credits through
 * IDM_RX_RELEASE, then reprograms the LAN2..4 routes, the CPU-port/VID tables
 * and IDM itself. The two
 * pieces vendor U-Boot leaves to Linux are initialized here on first start:
 * the BMU backing tables and the SE hash table, in two LMB-reserved 16 MiB
 * windows of vendor RAM. Reject incompatible handoffs rather than inventing
 * a PPU program or borrowing unknown firmware RX buffers. Structural checks
 * below cannot authenticate the inherited microcode or prove its entire
 * table image. Linux also programs the CPU133 IDM CCI syscon and the direct
 * multi-port route gates before opening the packet path; both are applied
 * here on first start, and the CCI words are restored when IDM ACLK is gated.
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
#include <vsprintf.h>

DECLARE_GLOBAL_DATA_PTR;

#define ZX_LAN2_PORT		2
#define ZX_LAN2_SMAC		1
#define ZX_SMAC(i)		(0x40000 * ((i) + 1))
#define ZX_IDM			0x280000
#define ZX_RESET		0x2c0004
#define ZX_NP_READY		0x0080
#define ZX_NP_READY_MASK		0x01fd
#define ZX_PON_GATE		0x48
#define ZX_IDM_ACLK		BIT(0)
#define ZX_REQUIRED_CLOCKS	(BIT(0) | BIT(1) | BIT(2) | BIT(7))
#define ZX_SOPC_GATE		BIT(4)
#define ZX_SOPC_READY(i)	(0x34294 + 4 * (i))
#define ZX_SOPC_SEND(i)		(0x342b0 + 4 * (i))
#define ZX_SPA_CMD		0x8054
#define ZX_SPA_DONE		0x8058
#define ZX_SPA_DATA		0x805c
#define ZX_SPA_READ		BIT(27)
#define ZX_SPA_GATE		BIT(12)
#define ZX_SPA_MAC_HI		0x8300
#define ZX_SPA_MAC_LO		0x8304
#define ZX_SMMU_CMD		0x48004
#define ZX_SMMU_ADDR		0x48008
#define ZX_SMMU_WDATA		0x4800c
#define ZX_SMMU_DONE		0x4801c
#define ZX_SMMU_RDATA		0x48024
#define ZX_MF_BLOCK		17106
#define ZX_PRO_BLOCK		21266
#define ZX_PORT_TYPE_BLOCK	23026
#define ZX_VLAN_BLOCK		12288
#define ZX_LAN_TRANSPORT_VID_MIN 59
#define ZX_LAN_TRANSPORT_VID_MAX 62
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
#define ZX_IDM_DIRECT_RX_MASK	0xf00f
#define ZX_IDM_LOCAL_MASK	0x0ff0
#define ZX_XMAC0_BASE		0x140000
#define ZX_XMAC1_BASE		0x180000
#define ZX_XMAC_CTRL		0x0000
#define ZX_XMAC_RX_CTRL		0x0010
#define ZX_SIPC_CFG		0x4000
#define ZX_SIPC_RX_SPA_MASK	GENMASK(2, 0)
#define ZX_SIPC_RX_SPA_VALUE	3
#define ZX_SIPC_SCH_MODE_SW	BIT(2)
#define ZX_SIPC_RX_GAP		0x4010
#define ZX_PPU_CLUSTER_PC	0x90d00
#define ZX_PPU_CLUSTER_RDY	0x90d04
#define ZX_PPU_CLUSTER_RDATA	0x90d58
#define ZX_PPU_CLUSTER_ME_TABLE	0x90350
#define ZX_PPU_CLUSTER_PKT_TYPE	0x9045c
#define ZX_PPU_AGCLK_CFG	0x1c
/* Linux zx279133_route_set() offsets from the NPPT base (patches 320/340). */
#define ZX_ROUTE_CLK		0x019c
#define ZX_ROUTE_CTRL		0x2438
#define ZX_ROUTE_CLK_EN		BIT(0)
#define ZX_ROUTE_XMAC1		BIT(2) /* sdet_pon_select in direct multi-port mode */
#define ZX_PON_ROUTE_ON		1
/* Linux zx279133_idm_cci_enable(): CPU133-only IDM CCI syscon (320/330). */
#define ZX_IDM_CCI_VALUE	0x00200020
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
/*
 * IDM free rings 1..4, as Linux points them at idm_base + IDM_FREE_RING1..4
 * (patch 320): a 0x4000-byte RX jumbo ring, then three 0x40000-byte TX normal
 * / TX jumbo / CPU133-extra rings. U-Boot has no IDM reserved memory, so the
 * zx_free_rings mode carves them out of the tail of the DMA window, which
 * zx_idm_init() already zeroes and flushes.
 */
#define ZX_IDM_RING_SIZE	0x4000
#define ZX_IDM_TX_RING_SIZE	0x40000
/*
 * Linux patch 320 vendor free-ring layout, as offsets from idm_base: ring 0 is
 * the 0x4000-byte RX normal ring, ring 1 the RX jumbo ring, rings 2..4 the
 * 0x40000-byte TX normal / TX jumbo / CPU133-extra rings.
 */
#define ZX_IDM_FREE_RING0	0x1a0000
#define ZX_IDM_FREE_RING1	(ZX_IDM_FREE_RING0 + 0x4000)
#define ZX_IDM_FREE_RING2	(ZX_IDM_FREE_RING1 + 0x4000)
#define ZX_IDM_FREE_RING3	(ZX_IDM_FREE_RING2 + 0x40000)
#define ZX_IDM_FREE_RING4	(ZX_IDM_FREE_RING3 + 0x40000)
#define ZX_RING1_OFFSET		ALIGN(ZX_BOUNCE_OFFSET + ZX_PAGE_SIZE, ZX_PAGE_SIZE)
#define ZX_RING2_OFFSET		(ZX_RING1_OFFSET + ZX_IDM_RING_SIZE)
#define ZX_RING3_OFFSET		(ZX_RING2_OFFSET + ZX_IDM_TX_RING_SIZE)
#define ZX_RING4_OFFSET		(ZX_RING3_OFFSET + ZX_IDM_TX_RING_SIZE)
#define ZX_TX_TIMEOUT_US		100000

/* NPPT BMU and SE hash backing: fixed LMB-reserved windows of vendor RAM. */
#define ZX_BMU_BASE		0x88000000UL
#define ZX_SE_HASH_BASE		0x89000000UL
#define ZX_BACKING_WINDOW	SZ_16M
#define ZX_BMU_REQUIRED_SIZE	0x00ecc000
#define ZX_SE_HASH_REQUIRED_SIZE SZ_16M
#define ZX_BMU_BPPE_SIZE	0x00020000
#define ZX_BMU_NORMAL_COUNT	0x00001800
#define ZX_BMU_NORMAL_SIZE	0x00000840
#define ZX_BMU_JUMBO_COUNT	0x00000020
#define ZX_BMU_JUMBO_SIZE	0x00002600
#define ZX_BMU_DESC_SIZE	0x00200000
#define ZX_BMU_JUMBO_BPPE_OFFSET 0x00010000
#define ZX_GREG_BUFFER_USABLE_VALUE 0x00000781
#define ZX_BMU_ENABLE		0x3c000
#define ZX_BMU_BPPI_THRESH	0x3c004
#define ZX_BMU_BPO_THRESH	0x3c008
#define ZX_BMU_BPPE_BASE	0x54
#define ZX_BMU_JUMBO_BPPE_BASE	0x58
#define ZX_BMU_DESC_BASE	0x5c
#define ZX_BMU_NORMAL_BASE	0x60
#define ZX_BMU_JUMBO_BASE	0x64
#define ZX_BMU_BUFFER_SIZE	0x68
#define ZX_BMU_NORMAL_CFG	0x3c048
#define ZX_BMU_JUMBO_CFG	0x3c04c
#define ZX_BMU_NORMAL_INDEX_MAX	0x3c058
#define ZX_BMU_JUMBO_INDEX_MAX	0x3c05c
#define ZX_BMU_NORMAL_RLS_CFG	0x3c060
#define ZX_BMU_JUMBO_RLS_CFG	0x3c064
#define ZX_BMU_NORMAL_COUNT_REG	0x20030
#define ZX_BMU_JUMBO_COUNT_REG	0x20034
#define ZX_BMU_USABLE_SIZE	0x20078
#define ZX_SE_PARSER_RAM_DONE	0x40008
#define ZX_SE_PARSER_DEBUG_CFG	0x400c0
#define ZX_SE_SMMU0_RAM_DONE	0x48084
#define ZX_SE_SMMU1_HASH_BASE	0x44000
#define ZX_SE_SMMU1_HASH_REGS	8
#define ZX_SE_ALG_HASH_CRC	0x500c8
#define ZX_SE_ALG_HASH_BULK	0x50208
#define ZX_SE_ALG_HASH_DEPTH0	0x50280
#define ZX_SE_ALG_HASH_DEPTH1	0x50284
#define ZX_SE_PARSER_RAM_MASK	GENMASK(4, 0)
#define ZX_SE_PARSER_DEBUG_MASK	GENMASK(1, 0)
#define ZX_SE_SMMU0_RAM_MASK	BIT(0)

struct zx_desc {
	__le32 address;
	__le32 length_flags;
	__le32 metadata[6];
};

static_assert(sizeof(struct zx_desc) == 32);
static_assert(ZX_RX_DESC_SIZE <= ZX_RX_NC_SIZE);
static_assert(ZX_RX_NC_SIZE == MMU_SECTION_SIZE);
static_assert(ZX_BOUNCE_OFFSET + ZX_PAGE_SIZE <= ZX_DMA_SIZE);
static_assert(ZX_RING4_OFFSET + ZX_IDM_TX_RING_SIZE <= ZX_DMA_SIZE);
static_assert(ZX_BMU_REQUIRED_SIZE <= ZX_BACKING_WINDOW);
static_assert(ZX_SE_HASH_REQUIRED_SIZE <= ZX_BACKING_WINDOW);
static_assert(ZX_BMU_BPPE_SIZE +
	      ZX_BMU_NORMAL_COUNT * ZX_BMU_NORMAL_SIZE +
	      ZX_BMU_JUMBO_COUNT * ZX_BMU_JUMBO_SIZE +
	      ZX_BMU_DESC_SIZE <= ZX_BMU_REQUIRED_SIZE);

struct zx_eth_shared {
	phys_addr_t dma_phys;
	u8 *dma;
	struct zx_desc *rx;
	struct zx_desc *tx;
	__be32 *bp;
	u16 rx_cons[ZX_CPU_RX_QUEUES];
	/* Vendor ring 0 at its CPU alias: the memory hardware really pops. */
	__be32 *vendor_bp;
	u32 vendor_bp_phys;
	u16 tx_done;
	u16 tx_prod;
	bool posted[ZX_POOL_COUNT];
	bool owned;
	bool fault;
	bool gated;
	bool tx_pending;
	bool rx_uncached;
	bool cci_enabled;
	u32 cci_saved[2];
	int held_buf;
	int held_queue;
	int held_len;
	struct udevice *held_dev;
	/* Descriptor from vendor np_init's pool outside our own buffers. */
	u8 *held_foreign;
	u8 cursor;
	u32 running_mask;
	u32 flags;
};

struct zx_eth_priv {
	struct udevice *dev;
	struct udevice *mdio;
	void __iomem *base;
	void __iomem *pps;
	void __iomem *top;
	void __iomem *idm_cci;
	void __iomem *pon_route;
	unsigned int hw_port;
	unsigned int smac_index;
	int phy_addr;
	bool running;
};

static struct zx_eth_shared zx_shared = {
	.held_buf = -1,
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

/*
 * Board-side switches for the inherited-NPPT RX path. They exist only to
 * answer "which first-start write breaks ingress" without one rebuild per
 * experiment; neither is a supported operating mode.
 *   zx_debug=1        dump NPPT/SMAC/IDM while the interface is up and again
 *                     just before stop. zx_stop() gates IDM ACLK, so a
 *                     console md.l after a failed ping reads IDM with its
 *                     clock off and hangs the bus.
 *   zx_free_rings=1   also program IDM free rings 1..4 (0x108/0x118/0x11c/
 *                     0x408) out of the tail of the DMA window, the way Linux
 *                     idm_tx_configure() points them at IDM reserved memory.
 *                     Vendor np_init leaves all four at 0.
 *   zx_vendor_ring=<hex CPU address>
 *                     where vendor free ring 0 lives in CPU DRAM. That is
 *                     the NP 0xb0000000 ring hardware pops regardless of
 *                     0x104; the default is its DRAM offset (NP 0xb0000000
 *                     is CPU 0x90000000 on this 512 MiB board). It must be
 *                     mapped DRAM, or the access aborts.
 *
 * zx_debug is re-read on every start, so it can be toggled between pings.
 * zx_free_rings and zx_vendor_ring only take effect on the first start of a
 * boot (IDM init runs once), so changing them needs a power cycle.
 */
#define ZX_FLAG_DEBUG		BIT(0)
#define ZX_FLAG_FREE_RINGS	BIT(1)

static bool zx_env_on(const char *name)
{
	/* env_get_yesno() returns -1 for an unset variable: treat that as off. */
	return env_get(name) && env_get_yesno(name) > 0;
}

static bool zx_env_is(const char *name, const char *want)
{
	const char *value = env_get(name);

	if (!value)
		return false;
	while (*value && *want) {
		if (*value++ != *want++)
			return false;
	}
	return !*value && !*want;
}

/*
 * Free-ring programming mode for IDM rings 1..4. Linux always writes them at
 * idm_base + FREE_RING1..4 (patch 330:1559, 406:2202) while vendor np_init
 * left rings 2..4 at zero on this board, so "linux" is the default.
 * zx_free_rings=1 stays as an alias for "ours".
 */
enum zx_ring_mode {
	ZX_RINGS_LINUX,
	ZX_RINGS_VENDOR,
	ZX_RINGS_OURS,
};

static enum zx_ring_mode zx_ring_mode(void)
{
	if (zx_env_on("zx_free_rings") || zx_env_is("zx_idm_rings", "ours"))
		return ZX_RINGS_OURS;
	if (zx_env_is("zx_idm_rings", "vendor"))
		return ZX_RINGS_VENDOR;
	return ZX_RINGS_LINUX;
}

static const char *zx_ring_mode_name(enum zx_ring_mode mode)
{
	switch (mode) {
	case ZX_RINGS_OURS:
		return "ours";
	case ZX_RINGS_VENDOR:
		return "vendor";
	case ZX_RINGS_LINUX:
	default:
		return "linux";
	}
}

static void zx_load_flags(void)
{
	const char *debug = env_get("zx_debug");
	const char *rings = env_get("zx_free_rings");

	zx_shared.flags = 0;
	if (zx_env_on("zx_debug"))
		zx_shared.flags |= ZX_FLAG_DEBUG;
	if (zx_env_on("zx_free_rings"))
		zx_shared.flags |= ZX_FLAG_FREE_RINGS;
	printf("ZX flags: debug=%u(%s) free_rings=%u(%s) idm_rings=%s\n",
	       !!(zx_shared.flags & ZX_FLAG_DEBUG), debug ? debug : "unset",
	       !!(zx_shared.flags & ZX_FLAG_FREE_RINGS), rings ? rings : "unset",
	       zx_ring_mode_name(zx_ring_mode()));
}

static void zx_smac_down_idx(struct zx_eth_priv *priv, unsigned int index)
{
	writel(0, priv->base + ZX_SOPC_SEND(index));
	zx_update(priv->base + ZX_SMAC(index), 3, 0);
	readl(priv->base + ZX_SMAC(index));
}

static void zx_smac_down(struct zx_eth_priv *priv)
{
	zx_smac_down_idx(priv, priv->smac_index);
}

/*
 * Linux zx279133_idm_cci_enable() runs first in hardware_prepare(): the
 * CPU133-only IDM CCI syscon (0x10e00078/0x10e0007c) must hold 0x00200020
 * before any IDM traffic. Only ZX279132 skips it; zx279133 does not, so the
 * inherited np_init value cannot be assumed. Saved words are restored when
 * IDM ACLK is gated again.
 */
static void zx_idm_cci_enable(struct zx_eth_priv *priv)
{
	if (zx_shared.cci_enabled)
		return;
	zx_shared.cci_saved[0] = readl(priv->idm_cci);
	zx_shared.cci_saved[1] = readl(priv->idm_cci + 4);
	printf("IDM CCI before: 0x%08x 0x%08x\n",
	       zx_shared.cci_saved[0], zx_shared.cci_saved[1]);
	writel(ZX_IDM_CCI_VALUE, priv->idm_cci);
	writel(ZX_IDM_CCI_VALUE, priv->idm_cci + 4);
	zx_shared.cci_enabled = true;
	printf("IDM CCI after: 0x%08x 0x%08x\n",
	       readl(priv->idm_cci), readl(priv->idm_cci + 4));
}

static void zx_idm_cci_restore(struct zx_eth_priv *priv)
{
	if (!zx_shared.cci_enabled)
		return;
	writel(zx_shared.cci_saved[0], priv->idm_cci);
	writel(zx_shared.cci_saved[1], priv->idm_cci + 4);
	zx_shared.cci_enabled = false;
}

static void zx_gate(struct zx_eth_priv *priv)
{
	/* The backing store remains reserved even if an AXI transfer was in flight. */
	mb();
	zx_update(priv->top + ZX_PON_GATE, ZX_IDM_ACLK, 0);
	readl(priv->top + ZX_PON_GATE);
	/* Complete the gate write before any subsequent CPU ownership change. */
	mb();
	zx_shared.gated = true;
	zx_idm_cci_restore(priv);
}

static int zx_fault(struct zx_eth_priv *priv, const char *reason)
{
	unsigned int i;

	dev_err(priv->dev, "%s; DMA storage retained, reset required\n", reason);
	for (i = 0; i < 4; i++)
		if (zx_shared.running_mask & BIT(i))
			zx_smac_down_idx(priv, i);
	zx_shared.running_mask = 0;
	zx_gate(priv);
	zx_shared.fault = true;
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

static int zx_spa_write(struct zx_eth_priv *priv, u32 mem, u32 addr, u32 data)
{
	u32 gate = readl(priv->base + 0xb8);
	u32 status;
	int ret;

	if (gate & ZX_SPA_GATE)
		writel(gate & ~ZX_SPA_GATE, priv->base + 0xb8);
	ret = readl_poll_sleep_timeout(priv->base + ZX_SPA_DONE, status,
				       status & BIT(0), 1, 1000);
	if (!ret) {
		zx_update(priv->base + ZX_SPA_CMD, GENMASK(27, 0),
			  mem << 20 | addr);
		writel(data, priv->base + ZX_SPA_DATA);
	}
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

static int zx_smmu_write(struct zx_eth_priv *priv, u32 block,
			 const u32 data[4])
{
	u32 gate = readl(priv->pps + 0x1c);
	u32 status;
	bool paused = (gate & GENMASK(12, 0)) == 1;
	int ret, i;

	if (paused)
		writel(gate & ~BIT(0), priv->pps + 0x1c);
	ret = readl_poll_sleep_timeout(priv->pps + ZX_SMMU_DONE, status,
				       status & 3, 1, 1000);
	if (!ret) {
		zx_update(priv->pps + ZX_SMMU_ADDR, GENMASK(27, 0), block << 7);
		for (i = 3; i >= 0; i--)
			writel(data[i], priv->pps + ZX_SMMU_WDATA + 4 * i);
		zx_update(priv->pps + ZX_SMMU_CMD, GENMASK(31, 11),
			  0x8c000000);
		ret = readl_poll_sleep_timeout(priv->pps + ZX_SMMU_DONE, status,
					       status & 3, 1, 1000);
	}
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

/* Exact WAN/CPU PRO image from patch 340 (zx279133_wan_proto_table). */
static const u32 zx_wan_pro[16][4] = {
	{ 0x7c3c7c3c, 0x30307c3c, 0x70303030, 0x70307030 },
	{ 0x70307030, 0x70307030, 0x70307030, 0x70307030 },
	{ 0x70307030, 0x70307030, 0x70307030, 0x70307030 },
	{ 0x70307030, 0x70307030, 0x70307030, 0x70307434 },
	{ 0x74347030, 0x70307030, 0x70307030, 0x70307030 },
	{ 0x70307030, 0x70307030, 0x70303030, 0x30303030 },
	{ 0x30307030, 0x70307030, 0x70307030, 0x70307030 },
	{ 0x70307030, 0x70307030, 0x78387838, 0x70307030 },
	{ 0x70307030, 0x70307030, 0x70307030, 0x30307030 },
	{ 0x2c2c7030, 0x2c2c6022, 0x70302c2c, 0x6c2c6c2c },
	{ 0x70307030, 0x70307030, 0x70306030, 0x70307030 },
	{ 0x70307030, 0x70307030, 0x70307030, 0x70307030 },
	{ 0x6c2c6c2c, 0x70307030, 0x70307030, 0x70307030 },
	{ 0x70307030, 0x70307030, 0x70307030, 0x70307030 },
	{ 0x70307030, 0x70307030, 0x70307030, 0x70307030 },
	{ 0x70307030, 0x70307030, 0x70307030, 0x70307030 },
};

static bool zx_vendor_ram(u32 address, u64 size)
{
	/* Low 128 MiB belongs to this U-Boot/HTTP; EL3 starts at 0x9ff70000. */
	return size && address >= 0x88000000U &&
	       (u64)address + size <= 0x9ff70000ULL;
}

static int zx_check_backing(struct zx_eth_priv *priv)
{
	u32 normal_groups = readl(priv->base + ZX_BMU_NORMAL_INDEX_MAX);
	u32 jumbo_groups = readl(priv->base + ZX_BMU_JUMBO_INDEX_MAX);
	u32 lengths = readl(priv->base + ZX_BMU_BUFFER_SIZE);
	u64 normal_bytes, jumbo_bytes;

	if (normal_groups > 255 || jumbo_groups > 255 ||
	    !(lengths & 0xffff) || !(lengths >> 16))
		return -EOPNOTSUPP;
	normal_bytes = (u64)(normal_groups + 1) * 32 * (lengths & 0xffff);
	jumbo_bytes = (u64)(jumbo_groups + 1) * 32 * (lengths >> 16);
	if (!zx_vendor_ram(readl(priv->base + ZX_BMU_BPPE_BASE), 0x10000) ||
	    !zx_vendor_ram(readl(priv->base + ZX_BMU_JUMBO_BPPE_BASE), 0x10000) ||
	    !zx_vendor_ram(readl(priv->base + ZX_BMU_DESC_BASE),
			   ZX_BMU_DESC_SIZE) ||
	    !zx_vendor_ram(readl(priv->base + ZX_BMU_NORMAL_BASE), normal_bytes) ||
	    !zx_vendor_ram(readl(priv->base + ZX_BMU_JUMBO_BASE), jumbo_bytes))
		return -EOPNOTSUPP;
	/* Single 16 MiB hash bulk, as in patch 330 se_hash_prepare(). */
	if (readl(priv->pps + ZX_SE_SMMU1_HASH_BASE) > 0xfffff ||
	    !zx_vendor_ram(readl(priv->pps + ZX_SE_SMMU1_HASH_BASE) << 12,
			   ZX_SE_HASH_REQUIRED_SIZE) ||
	    (readl(priv->pps + ZX_SE_ALG_HASH_BULK) & GENMASK(8, 1)) != BIT(1) ||
	    readl(priv->pps + ZX_SE_ALG_HASH_DEPTH0) != 18 ||
	    readl(priv->pps + ZX_SE_ALG_HASH_DEPTH1))
		return -EOPNOTSUPP;
	return 0;
}

static void zx_bmu_prepare(struct zx_eth_priv *priv)
{
	u32 normal_base = ZX_BMU_BASE + ZX_BMU_BPPE_SIZE;
	u32 jumbo_base = normal_base +
			 ZX_BMU_NORMAL_COUNT * ZX_BMU_NORMAL_SIZE;
	u32 desc_base = jumbo_base +
			ZX_BMU_JUMBO_COUNT * ZX_BMU_JUMBO_SIZE;
	unsigned int i;

	/* Linux zx279133_bmu_prepare(): fixed BPPE tables and ring geometry. */
	writel(0, priv->base + ZX_BMU_ENABLE);
	for (i = 0; i < ZX_BMU_NORMAL_COUNT; i++)
		__raw_writew(cpu_to_be16(i),
			     (void __iomem *)(ZX_BMU_BASE + 2 * i));
	for (i = 0; i < ZX_BMU_JUMBO_COUNT; i++)
		__raw_writew(cpu_to_be16(i),
			     (void __iomem *)(ZX_BMU_BASE +
					      ZX_BMU_JUMBO_BPPE_OFFSET + 2 * i));
	/* Publish both BPPE tables before enabling the BMU. */
	wmb();

	writel(0x0104c040, priv->base + ZX_BMU_BPPI_THRESH);
	writel(0x0104c040, priv->base + ZX_BMU_BPO_THRESH);
	writel(ZX_BMU_BASE, priv->base + ZX_BMU_BPPE_BASE);
	writel(ZX_BMU_BASE + ZX_BMU_JUMBO_BPPE_OFFSET,
	       priv->base + ZX_BMU_JUMBO_BPPE_BASE);
	writel(desc_base, priv->base + ZX_BMU_DESC_BASE);
	writel(normal_base, priv->base + ZX_BMU_NORMAL_BASE);
	writel(jumbo_base, priv->base + ZX_BMU_JUMBO_BASE);
	writel(ZX_BMU_NORMAL_SIZE | ZX_BMU_JUMBO_SIZE << 16,
	       priv->base + ZX_BMU_BUFFER_SIZE);
	writel(ZX_BMU_NORMAL_COUNT << 16, priv->base + ZX_BMU_NORMAL_CFG);
	writel(ZX_BMU_JUMBO_COUNT << 16, priv->base + ZX_BMU_JUMBO_CFG);
	writel((ZX_BMU_NORMAL_COUNT >> 5) - 1,
	       priv->base + ZX_BMU_NORMAL_INDEX_MAX);
	writel((ZX_BMU_JUMBO_COUNT >> 5) - 1,
	       priv->base + ZX_BMU_JUMBO_INDEX_MAX);
	writel(ZX_BMU_NORMAL_COUNT << 16, priv->base + ZX_BMU_NORMAL_RLS_CFG);
	writel(ZX_BMU_JUMBO_COUNT << 16, priv->base + ZX_BMU_JUMBO_RLS_CFG);
	writel(ZX_BMU_NORMAL_COUNT, priv->base + ZX_BMU_NORMAL_COUNT_REG);
	writel(ZX_BMU_JUMBO_COUNT, priv->base + ZX_BMU_JUMBO_COUNT_REG);
	writel(ZX_GREG_BUFFER_USABLE_VALUE, priv->base + ZX_BMU_USABLE_SIZE);
	writel(1, priv->base + ZX_BMU_ENABLE);
	writel(0x01058080, priv->base + ZX_BMU_BPPI_THRESH);
}

static int zx_se_prepare(struct zx_eth_priv *priv)
{
	u32 value, base = ZX_SE_HASH_BASE >> 12;
	u32 crc, bulk;
	int ret, i;

	ret = readl_poll_sleep_timeout(priv->pps + ZX_SE_PARSER_RAM_DONE, value,
				       (value & ZX_SE_PARSER_RAM_MASK) ==
				       ZX_SE_PARSER_RAM_MASK, 1, 1000);
	if (ret) {
		dev_err(priv->dev, "SE parser RAM initialization timed out: %#x\n",
			value);
		return ret;
	}
	ret = readl_poll_sleep_timeout(priv->pps + ZX_SE_SMMU0_RAM_DONE, value,
				       value & ZX_SE_SMMU0_RAM_MASK, 1, 1000);
	if (ret) {
		dev_err(priv->dev, "SE SMMU0 RAM initialization timed out: %#x\n",
			value);
		return ret;
	}
	zx_update(priv->pps + ZX_SE_PARSER_DEBUG_CFG,
		  ZX_SE_PARSER_DEBUG_MASK, 1);

	/* Linux zx279133_se_hash_prepare(): one 16 MiB, depth-18 bulk 0. */
	memset_io((void __iomem *)ZX_SE_HASH_BASE, 0,
		  ZX_SE_HASH_REQUIRED_SIZE);
	/* Publish the empty hash window before enabling hardware lookups. */
	wmb();
	for (i = 0; i < ZX_SE_SMMU1_HASH_REGS; i++)
		writel(i ? 0 : base,
		       priv->pps + ZX_SE_SMMU1_HASH_BASE + 4 * i);

	/* CRC32 0x04c11db7, 512-bit buckets, 2^18 entries in bulk 0. */
	crc = readl(priv->pps + ZX_SE_ALG_HASH_CRC) & ~GENMASK(15, 0);
	/* The register descriptor shifts the eight logical bulk bits by one. */
	bulk = (readl(priv->pps + ZX_SE_ALG_HASH_BULK) & ~GENMASK(8, 1)) |
	       BIT(1);
	writel(crc, priv->pps + ZX_SE_ALG_HASH_CRC);
	writel(bulk, priv->pps + ZX_SE_ALG_HASH_BULK);
	writel(18, priv->pps + ZX_SE_ALG_HASH_DEPTH0);
	writel(0, priv->pps + ZX_SE_ALG_HASH_DEPTH1);
	return 0;
}

static int zx_init_backing(struct zx_eth_priv *priv)
{
	phys_addr_t window;
	int ret;

	for (window = ZX_BMU_BASE; window <= ZX_SE_HASH_BASE;
	     window += ZX_BACKING_WINDOW) {
		phys_addr_t page;

		for (page = window; page < window + ZX_BACKING_WINDOW;
		     page += ZX_PAGE_SIZE) {
			if (!lmb_is_reserved_flags(page, LMB_NOOVERWRITE)) {
				dev_err(priv->dev,
					"BMU/SE hash window %#llx is not LMB-reserved\n",
					(unsigned long long)window);
				return -ERANGE;
			}
		}
	}
	ret = zx_se_prepare(priv);
	if (ret)
		return ret;
	zx_bmu_prepare(priv);
	ret = zx_check_backing(priv);
	if (ret) {
		dev_err(priv->dev, "BMU/SE backing layout verification failed\n");
		return ret;
	}
	return 0;
}

static int zx_idm_drain_rx(struct zx_eth_priv *priv)
{
	void __iomem *idm = priv->base + ZX_IDM;
	ulong start = get_timer(0);

	for (;;) {
		unsigned int queue;
		bool pending = false;

		if (readl(idm + ZX_RX_RELEASE) & BIT(31)) {
			pending = true;
		} else {
			for (queue = 0; queue < ZX_CPU_RX_QUEUES; queue++) {
				u16 count = zx_rx_count(priv, queue);
				u32 chunk;

				if (!count)
					continue;
				pending = true;
				chunk = count > 0x800 ? 0x800 : count;
				writel((queue << 12) | chunk,
				       idm + ZX_RX_RELEASE);
				break;
			}
		}
		if (!pending)
			return 0;
		if (get_timer(start) > 100)
			return -ETIMEDOUT;
		mdelay(1);
	}
}

static int zx_takeover_shared(struct zx_eth_priv *priv)
{
	unsigned int i;

	/* Vendor np_init leaves all four SMACs enabled and IDM active. */
	for (i = 0; i < 4; i++)
		zx_smac_down_idx(priv, i);
	zx_update(priv->base + ZX_XMAC0_BASE + ZX_XMAC_CTRL, BIT(0), 0);
	zx_update(priv->base + ZX_XMAC0_BASE + ZX_XMAC_RX_CTRL, BIT(0), 0);
	zx_update(priv->base + ZX_XMAC1_BASE + ZX_XMAC_CTRL, BIT(0), 0);
	zx_update(priv->base + ZX_XMAC1_BASE + ZX_XMAC_RX_CTRL, BIT(0), 0);
	readl(priv->base + ZX_XMAC0_BASE + ZX_XMAC_RX_CTRL);
	readl(priv->base + ZX_XMAC1_BASE + ZX_XMAC_RX_CTRL);
	/* Match Linux np_prepare()/np_reset_prepare() runtime SIPC state.
	 * SIPC_RX_GAP keeps its inherited value: Linux writes 0x1042 only while
	 * the block is in reset and restores the saved word afterwards.
	 */
	printf("SIPC before: cfg=0x%08x gap=0x%08x\n",
	       readl(priv->base + ZX_SIPC_CFG),
	       readl(priv->base + ZX_SIPC_RX_GAP));
	zx_update(priv->base + ZX_SIPC_CFG,
		  ZX_SIPC_RX_SPA_MASK | ZX_SIPC_SCH_MODE_SW,
		  ZX_SIPC_RX_SPA_VALUE);
	printf("SIPC after: cfg=0x%08x gap=0x%08x\n",
	       readl(priv->base + ZX_SIPC_CFG),
	       readl(priv->base + ZX_SIPC_RX_GAP));
	/* Let in-flight RX DMA settle, then return vendor-completed credits. */
	mb();
	mdelay(1);
	if (zx_idm_drain_rx(priv)) {
		dev_err(priv->dev, "failed to drain vendor IDM RX rings\n");
		return -EBUSY;
	}
	return 0;
}

/*
 * Read a PPU instruction block through the cluster debug window. Linux
 * zx279133_ppu_instruction_read() uses BIT(12) in PPU_CLUSTER_PC to select
 * the read command; the result lands in the 0x90d58 window. Comparing the
 * words at PC 16/560/596 with mcode_intel.bin (v0x10001.0x1) tells us whether
 * the vendor np_init loaded the same PPU image the Linux tables target.
 */
static void zx_ppu_inst_dump(struct zx_eth_priv *priv, u32 pc)
{
	void __iomem *c = priv->pps + ZX_PPU_CLUSTER_PC;
	u32 value, i;
	u64 w[2];

	if (readl_poll_sleep_timeout(priv->pps + ZX_PPU_CLUSTER_RDY, value,
				     value & BIT(0), 1, 1000))
		return;
	writel((readl(c) & ~GENMASK(12, 0)) | BIT(12) | (pc >> 2), c);
	if (readl_poll_sleep_timeout(c, value, value & BIT(0), 1, 1000))
		return;
	for (i = 0; i < 2; i++)
		w[i] = ((u64)(readl(priv->pps + ZX_PPU_CLUSTER_RDATA +
				     8 * i + 4) & GENMASK(26, 0)) << 32) |
		       readl(priv->pps + ZX_PPU_CLUSTER_RDATA + 8 * i);
	printf("PPU pc=%u: %016llx %016llx\n", pc,
	       (unsigned long long)w[0], (unsigned long long)w[1]);
}

static void zx_ppu_probe(struct zx_eth_priv *priv)
{
	unsigned int i;

	printf("PPU agclk=0x%08x me=", readl(priv->pps + ZX_PPU_AGCLK_CFG));
	for (i = 0; i < 4; i++)
		printf("%08x", readl(priv->pps + ZX_PPU_CLUSTER_ME_TABLE +
					4 * i));
	printf(" pkt_type=0x%08x\n",
	       readl(priv->pps + ZX_PPU_CLUSTER_PKT_TYPE));
	zx_ppu_inst_dump(priv, 16);
	zx_ppu_inst_dump(priv, 560);
	zx_ppu_inst_dump(priv, 596);
	zx_ppu_inst_dump(priv, 6804);
}

static int zx_check_handoff(struct zx_eth_priv *priv)
{
	if ((readl(priv->top + ZX_PON_GATE) & ZX_REQUIRED_CLOCKS) !=
	    ZX_REQUIRED_CLOCKS ||
	    (readl(priv->base + ZX_NP_READY) & ZX_NP_READY_MASK) !=
	    ZX_NP_READY_MASK) {
		dev_err(priv->dev, "NPPT/clocks not initialized by firmware\n");
		return -EOPNOTSUPP;
	}
	return 0;
}

/*
 * Vendor np_init 1 leaves the PPU tables in its own runtime state, not the
 * direct-LAN one. The Linux driver writes these entries itself in
 * np_prepare()/bring-up (mf_port_ppuinit(), vlan_runtime_prepare() and the
 * CPU-port start-PC write), so program them here instead of requiring them
 * from firmware.
 */
static int zx_tables_prepare(struct zx_eth_priv *priv)
{
	static const u32 vlan_entry[4] = {
		0xffc00000, 0x0000ffff, 0xffffffff, 0x00003fff,
	};
	u32 value, data[4];
	unsigned int vid;
	int ret;

	/* CPU port memory 0: Tbl Vld + start PC 561 (0x463). */
	ret = zx_spa_read(priv, 0, 0, &value);
	if (ret)
		return ret;
	value = (value & ~GENMASK(23, 0)) | 0x463;
	ret = zx_spa_write(priv, 0, 0, value);
	if (ret)
		return ret;
	/* CPU-originated IDM frames enter the PPU through logical port 15. */
	ret = zx_spa_read(priv, 15, 19, &value);
	if (ret)
		return ret;
	value |= BIT(18);
	ret = zx_spa_write(priv, 15, 19, value);
	if (ret)
		return ret;
	ret = zx_smmu_read(priv, ZX_MF_BLOCK + 15, data);
	if (ret)
		return ret;
	data[3] = value;
	ret = zx_smmu_write(priv, ZX_MF_BLOCK + 15, data);
	if (ret)
		return ret;
	/* VID 0 and the LAN transport VIDs, as in vlan_runtime_prepare(). */
	ret = zx_smmu_write(priv, ZX_VLAN_BLOCK, vlan_entry);
	if (ret)
		return ret;
	for (vid = ZX_LAN_TRANSPORT_VID_MIN; vid <= ZX_LAN_TRANSPORT_VID_MAX;
	     vid++) {
		ret = zx_smmu_write(priv, ZX_VLAN_BLOCK + vid, vlan_entry);
		if (ret)
			return ret;
	}
	return 0;
}

static int zx_port_pro_write(struct zx_eth_priv *priv, unsigned int mem,
			     const u32 table[16][4])
{
	int i, ret;

	for (i = 0; i < 16; i++) {
		ret = zx_smmu_write(priv, ZX_PRO_BLOCK + mem * 16 + i, table[i]);
		if (ret)
			return ret;
	}
	return 0;
}

/*
 * CPU port (PPU memory 0) and companion memory 14, as Linux
 * direct_port_bringup(eth, 0) + direct_port_mode_write(eth, 0, true):
 * WAN protocol table, attr 19 with iswanport, MF/SDT6 entries and the
 * companion SPA start-PC 0x00c00459 (PC 6848 stamps port 0 then jumps to
 * PC 561). Inherited np_init leaves these zeroed, so frames routed to the
 * CPU are dropped.
 */
static int zx_cpu_port_init(struct zx_eth_priv *priv)
{
	static const u32 mf_entry[4] = {
		0, 0x0e014400, 0x000001f1, 0x148e0000,
	};
	static const u32 sdt6_entry[4] = { 0x00000040, 0, 0, 0 };
	static const struct { u8 word; u32 val; } cpu_cfg[] = {
		{ 1, 0x0000088f }, { 10, 0x01f4000c }, { 13, 0x00008008 },
		{ 17, 0x0e014400 }, { 18, 0x000001f1 }, { 19, 0x148e0000 },
	};
	static const struct { u8 word; u32 val; } comp_cfg[] = {
		{ 0, 0x00c00459 }, { 1, 0x0000088e }, { 10, 0x01f4000c },
		{ 13, 0x00008008 }, { 17, 0x0e014400 }, { 18, 0x000001f1 },
		{ 19, 0x148e0000 },
	};
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(cpu_cfg); i++) {
		ret = zx_spa_write(priv, 0, cpu_cfg[i].word, cpu_cfg[i].val);
		if (ret)
			return ret;
	}
	ret = zx_port_pro_write(priv, 0, zx_wan_pro);
	if (ret)
		return ret;
	ret = zx_smmu_write(priv, ZX_MF_BLOCK + 0, mf_entry);
	if (ret)
		return ret;
	ret = zx_smmu_write(priv, ZX_PORT_TYPE_BLOCK + 0, sdt6_entry);
	if (ret)
		return ret;
	for (i = 0; i < ARRAY_SIZE(comp_cfg); i++) {
		ret = zx_spa_write(priv, 14, comp_cfg[i].word, comp_cfg[i].val);
		if (ret)
			return ret;
	}
	ret = zx_port_pro_write(priv, 14, zx_wan_pro);
	if (ret)
		return ret;
	ret = zx_smmu_write(priv, ZX_MF_BLOCK + 14, mf_entry);
	if (ret)
		return ret;
	return zx_smmu_write(priv, ZX_PORT_TYPE_BLOCK + 14, sdt6_entry);
}

static int zx_port_route_init(struct zx_eth_priv *priv, unsigned int hw_port)
{
	u32 attr19 = 0x148c0000;
	u32 mf_entry[4] = { 0, 0x0e014400, 0x000001f1, attr19 };
	u32 sdt6_entry[4] = { 0x00000040, 0, 0, BIT(31) };
	u32 value;
	int ret;

	ret = zx_spa_read(priv, 0, 0, &value);
	if (ret)
		return ret;
	if ((value & GENMASK(23, 0)) != 0x463)
		return -EOPNOTSUPP;
	ret = zx_spa_read(priv, hw_port, 0, &value);
	if (ret)
		return ret;
	value = (value & ~GENMASK(23, 0)) | 0x463;
	ret = zx_spa_write(priv, hw_port, 0, value);
	if (ret)
		return ret;
	ret = zx_spa_write(priv, hw_port, 1, 0x0000088f);
	if (ret)
		return ret;
	ret = zx_spa_write(priv, hw_port, 10, 0x01f4000c);
	if (ret)
		return ret;
	ret = zx_spa_write(priv, hw_port, 13, 0x00008008);
	if (ret)
		return ret;
	ret = zx_spa_write(priv, hw_port, 17, 0x0e014400);
	if (ret)
		return ret;
	ret = zx_spa_write(priv, hw_port, 18, 0x000001f1);
	if (ret)
		return ret;
	ret = zx_spa_write(priv, hw_port, 19, attr19);
	if (ret)
		return ret;
	ret = zx_port_pro_write(priv, hw_port, zx_lan_pro);
	if (ret)
		return ret;
	ret = zx_smmu_write(priv, ZX_MF_BLOCK + hw_port, mf_entry);
	if (ret)
		return ret;
	return zx_smmu_write(priv, ZX_PORT_TYPE_BLOCK + hw_port, sdt6_entry);
}

/*
 * Linux zx279133_route_set() for multi_port_mode (the SK-D840N DTS carries
 * zte,direct-multi-port plus a ge-ports child): greg_sdet_share_clk_cfg
 * BIT(0) = 0, pon_glb + 0x80 = 1, sdet_pon_select BIT(2) = 1. Linux applies it
 * after np_prepare()/vlan_runtime_prepare() and ignores `enabled` in this
 * mode, so there is nothing to undo on stop.
 */
static void zx_route_set_direct(struct zx_eth_priv *priv)
{
	u32 clk = readl(priv->base + ZX_ROUTE_CLK);
	u32 ctrl = readl(priv->base + ZX_ROUTE_CTRL);
	u32 pon = readl(priv->pon_route);

	printf("route before: clk=0x%08x ctrl=0x%08x pon=0x%08x\n", clk, ctrl, pon);
	writel(clk & ~ZX_ROUTE_CLK_EN, priv->base + ZX_ROUTE_CLK);
	writel(ZX_PON_ROUTE_ON, priv->pon_route);
	writel(ctrl | ZX_ROUTE_XMAC1, priv->base + ZX_ROUTE_CTRL);
	printf("route after: clk=0x%08x ctrl=0x%08x pon=0x%08x\n",
	       readl(priv->base + ZX_ROUTE_CLK),
	       readl(priv->base + ZX_ROUTE_CTRL), readl(priv->pon_route));
}

static int zx_bringup_routes(struct zx_eth_priv *priv)
{
	static const u32 pkt_type[] = { 0, 1, 128, 129 };
	bool linux_ppu = env_get("zx_linux_ppu") != NULL;
	unsigned int i, port;
	int ret;

	for (i = 1; i <= 3; i++)
		zx_smac_down_idx(priv, i);
	/*
	 * Vendor np_init 1 loads its own PPU microcode and working port
	 * tables (its own ping receives frames), while the Linux tables and
	 * start PCs 0x463/0x459 only match mcode_intel.bin. Keep the vendor
	 * tables by default; setenv zx_linux_ppu 1 selects the old Linux
	 * table/route writes for the mcode-loading experiment.
	 */
	if (!linux_ppu) {
		printf("PPU: keeping vendor np_init tables/microcode\n");
		return 0;
	}
	ret = zx_tables_prepare(priv);
	if (ret) {
		dev_err(priv->dev, "failed to prepare PPU port/VID tables\n");
		return ret;
	}
	ret = zx_cpu_port_init(priv);
	if (ret) {
		dev_err(priv->dev, "failed to program CPU-port PPU tables\n");
		return ret;
	}
	for (port = 2; port <= 4; port++) {
		ret = zx_port_route_init(priv, port);
		if (ret) {
			dev_err(priv->dev, "failed to program LAN%u direct-port route\n",
				port);
			return ret;
		}
	}
	for (i = 0; i < ARRAY_SIZE(pkt_type); i++) {
		ret = zx_spa_write(priv, 0x40, pkt_type[i], 0x00f7c000);
		if (ret)
			return ret;
	}
	zx_route_set_direct(priv);
	return 0;
}

static int zx_phy_read(struct zx_eth_priv *priv, int reg)
{
	return dm_mdio_read(priv->mdio, priv->phy_addr, MDIO_DEVAD_NONE, reg);
}

static int zx_phy_write(struct zx_eth_priv *priv, int reg, u16 value)
{
	return dm_mdio_write(priv->mdio, priv->phy_addr, MDIO_DEVAD_NONE,
			     reg, value);
}

static int zx_phy_start(struct zx_eth_priv *priv)
{
	ofnode phy = ofnode_parse_phandle(dev_ofnode(priv->dev), "phy-handle", 0);
	ulong start;
	int ret, id1, id2, control, status;

	if (!ofnode_valid(phy) ||
	    ofnode_read_u32_default(phy, "reg", -1) != priv->phy_addr)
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
	dev_err(priv->dev, "LAN%u requires a 1000BASE-T full-duplex link\n",
		priv->hw_port);
	return -ETIMEDOUT;
}

/*
 * zx_smac_up() writes follow Linux zx279133_smac_init(), but the zx_debug
 * "up" dump read back 0x18/0xe0/0xd00/0xd30 as 0 while conf/0x04/0x08 kept
 * their written values, so verify every write here: read before, write, read
 * back, and retry once with the SOPC auto gate closed again. Mismatches are
 * reported; the programmed sequence itself is unchanged.
 */
static void zx_smac_write(struct zx_eth_priv *priv, void __iomem *smac,
			  u32 offset, u32 value, u32 mask)
{
	u32 before = readl(smac + offset);
	unsigned int attempt;

	for (attempt = 0; attempt < 2; attempt++) {
		writel(value, smac + offset);
		if ((readl(smac + offset) & mask) == (value & mask))
			return;
		writel(readl(priv->base + 0xb8) & ~ZX_SOPC_GATE,
		       priv->base + 0xb8);
		udelay(100);
	}
	printf("SMAC%u: +0x%03x did not stick: before=0x%08x wrote=0x%08x after=0x%08x\n",
	       priv->smac_index, offset, before, value, readl(smac + offset));
}

static int zx_smac_up(struct zx_eth_priv *priv)
{
	unsigned int index = priv->smac_index;
	void __iomem *smac = priv->base + ZX_SMAC(index);
	u32 gate, reset, value;
	int ret;

	zx_update(priv->base + 0x200018, 0, BIT(12));
	zx_update(priv->base + 0x14 + 4 * index, GENMASK(25, 23), 0);
	value = readl(priv->base + 0x34 + 4 * index);
	writel((value ?: 0x01010080) & ~BIT(18),
	       priv->base + 0x34 + 4 * index);
	gate = readl(priv->base + 0xb8);
	writel(gate & ~ZX_SOPC_GATE, priv->base + 0xb8);
	writel(0, priv->base + ZX_SOPC_SEND(index));
	writel(0x00ba2200, smac);
	reset = readl(priv->base + ZX_RESET);
	writel(reset & ~BIT(index), priv->base + ZX_RESET);
	udelay(1800);
	writel(reset | BIT(index), priv->base + ZX_RESET);
	zx_smac_write(priv, smac, 0x04, 0x00003fff, ~0U);
	zx_smac_write(priv, smac, 0x08, 0x80000001, ~0U);
	zx_smac_write(priv, smac, 0x18, 0xffff0006, ~0U);
	zx_smac_write(priv, smac, 0xe0, 0x00011200, ~0U);
	zx_smac_write(priv, smac, 0xb00, readl(smac + 0xb00) & ~BIT(9), ~BIT(9));
	zx_smac_write(priv, smac, 0xd00, readl(smac + 0xd00) & ~BIT(1), ~BIT(1));
	zx_smac_write(priv, smac, 0xd30, readl(smac + 0xd30) & ~BIT(5), ~BIT(5));
	printf("SMAC%u regs: conf=0x%08x 0x04=0x%08x 0x08=0x%08x 0x18=0x%08x 0xe0=0x%08x 0xb00=0x%08x 0xd00=0x%08x 0xd30=0x%08x\n",
	       index, readl(smac), readl(smac + 0x04), readl(smac + 0x08),
	       readl(smac + 0x18), readl(smac + 0xe0), readl(smac + 0xb00),
	       readl(smac + 0xd00), readl(smac + 0xd30));
	/* 330 smac_link_up: GMII 1000M/full, RX_EN|TX_EN. */
	writel((0x00fa2203 & ~BIT(15)) | BIT(13), smac);
	zx_update(priv->base + 0x343f0, BIT(index), 0);
	ret = readl_poll_sleep_timeout(priv->base + ZX_SOPC_READY(index), value,
				       value & BIT(0), 100, 10000);
	if (!ret) {
		/* Vendor SOPC settle interval: 4295..4395 us, patch 330. */
		mdelay(5);
		writel(1, priv->base + ZX_SOPC_SEND(index));
	} else {
		zx_smac_down(priv);
	}
	writel(gate, priv->base + 0xb8);
	return ret;
}

static u8 *zx_buffer(struct zx_eth_priv *priv, unsigned int index)
{
	return zx_shared.dma + ZX_POOL_OFFSET + index * ZX_PAGE_SIZE +
	       ZX_PAYLOAD_OFFSET;
}

/*
 * Hardware pops free pointer number i while writing RX descriptor number i
 * (board runs: descriptor 96 used pointer 96, descriptor 182 used pointer
 * 182), and writing 0x104 does not retarget that pop: every pointer came
 * from the ring vendor np_init filled. Instead of retargeting or resetting
 * that index, make every slot of both rings valid: slot s always offers
 * buffer s % ZX_POOL_COUNT, so buffer b is reused only by descriptor b + 64k,
 * and zx_recv() releases in order under ZX_POOL_COUNT - 1 credits, which
 * keeps those descriptors apart.
 */
static u32 zx_bp_slot(unsigned int slot)
{
	unsigned int index = slot & (ZX_POOL_COUNT - 1);

	return (u32)(zx_shared.dma_phys + ZX_POOL_OFFSET + index * ZX_PAGE_SIZE +
		     ZX_PAYLOAD_OFFSET);
}

static void zx_bp_prefill(__be32 *ring)
{
	unsigned int slot;

	for (slot = 0; slot < ZX_BP_DEPTH; slot++)
		ring[slot] = cpu_to_be32(zx_bp_slot(slot));
	zx_flush(ring, ZX_BP_DEPTH * sizeof(*ring));
}

/*
 * Hedge against hardware clearing the slots it pops: rewrite the slot of
 * the next descriptor (identical bytes, so a concurrent pop is harmless).
 */
static void zx_bp_refresh(unsigned int slot)
{
	slot &= ZX_BP_DEPTH - 1;
	zx_shared.bp[slot] = cpu_to_be32(zx_bp_slot(slot));
	zx_flush(&zx_shared.bp[slot], sizeof(*zx_shared.bp));
	if (zx_shared.vendor_bp) {
		zx_shared.vendor_bp[slot] = cpu_to_be32(zx_bp_slot(slot));
		zx_flush(&zx_shared.vendor_bp[slot],
			 sizeof(*zx_shared.vendor_bp));
	}
}

/*
 * Vendor np_init addresses NP memory at 0xb0xxxxxx, beyond this board's
 * 512 MiB of DRAM. The interconnect folds that alias onto the same DRAM:
 * at the vendor console, NP ring 0 (0xb0000000) reads at CPU 0x90000000,
 * entry 182 holding the 0xb014e600 that RX descriptor 182 carried. Return
 * the CPU address of an NP address: identity inside DRAM.
 */
static u32 zx_np_to_cpu(u32 np)
{
	phys_addr_t start = gd->bd->bi_dram[0].start;
	phys_size_t size = gd->bd->bi_dram[0].size;

	if (!size || (np >= start && np - start < size))
		return np;
	return (u32)(start + (np - start) % size);
}

/*
 * Find vendor ring 0 (the NP address still in 0x104) at its CPU alias and
 * keep it when it holds np_init's pointer pattern: entries advancing by a
 * constant stride. pending (0x88) is the next descriptor hardware writes,
 * i.e. the slot it pops next.
 */
static void zx_bp_locate_vendor(u32 vendor_r0, u32 pending)
{
	const char *override = env_get("zx_vendor_ring");
	__be32 *ring;
	phys_addr_t page;
	u32 cpu, stride, v[4], at;
	unsigned int i;

	zx_shared.vendor_bp = NULL;
	zx_shared.vendor_bp_phys = 0;
	cpu = override ? (u32)simple_strtoul(override, NULL, 16)
		       : zx_np_to_cpu(vendor_r0);
	/* Like the BMU/SE windows: only memory no later image may overwrite. */
	for (page = cpu; page < cpu + ZX_BP_DEPTH * sizeof(__be32);
	     page += ZX_PAGE_SIZE) {
		if (!lmb_is_reserved_flags(page, LMB_NOOVERWRITE)) {
			printf("IDM free ring: vendor r0 NP 0x%08x alias CPU 0x%08x is not LMB-reserved; own ring only\n",
			       vendor_r0, cpu);
			return;
		}
	}
	ring = (__be32 *)(uintptr_t)cpu;
	for (i = 0; i < 4; i++)
		v[i] = be32_to_cpu(ring[i]);
	stride = v[1] - v[0];
	at = be32_to_cpu(ring[pending & (ZX_BP_DEPTH - 1)]);
	if (stride && v[2] == v[1] + stride && v[3] == v[2] + stride &&
	    !((v[0] ^ vendor_r0) & 0xff000000)) {
		zx_shared.vendor_bp = ring;
		zx_shared.vendor_bp_phys = cpu;
		printf("IDM free ring: vendor r0 NP 0x%08x is CPU 0x%08x: entry0=0x%08x stride=0x%x entry[%u]=0x%08x (pattern 0x%08x)\n",
		       vendor_r0, cpu, v[0], stride, pending, at,
		       v[0] + pending * stride);
		return;
	}
	printf("IDM free ring: vendor r0 NP 0x%08x has no pointer pattern at CPU 0x%08x (0x%08x 0x%08x 0x%08x 0x%08x); own ring only\n",
	       vendor_r0, cpu, v[0], v[1], v[2], v[3]);
}

static void zx_post_buffer(struct zx_eth_priv *priv, unsigned int index)
{
	/* Flush+invalidate ownership before DMA may write this payload again. */
	zx_flush(zx_buffer(priv, index), ZX_PAGE_SIZE - ZX_PAYLOAD_OFFSET);
	zx_invalidate(zx_buffer(priv, index), ZX_PAGE_SIZE - ZX_PAYLOAD_OFFSET);
	/* Both free rings already offer this buffer (zx_bp_prefill). */
	zx_shared.posted[index] = true;
}

static void zx_idm_init(struct zx_eth_priv *priv)
{
	void __iomem *idm = priv->base + ZX_IDM;
	u32 value;
	u32 vendor_ctl;
	u32 vendor_r0, vendor_r1, idm_base;
	u32 ring1, ring2, ring3, ring4;
	unsigned int i;

	/* RX descriptors are Device/noncacheable; do not run cached memset on them. */
	memset_io(zx_shared.rx, 0, ZX_RX_NC_SIZE);
	memset(zx_shared.dma + ZX_RX_NC_SIZE, 0, ZX_DMA_SIZE - ZX_RX_NC_SIZE);
	zx_flush(zx_shared.dma + ZX_RX_NC_SIZE, ZX_DMA_SIZE - ZX_RX_NC_SIZE);
	/*
	 * Geometry/configuration and ordering follow patch 406
	 * idm_tx_configure(): pool depths (0x10c/0x110/0x40c) must be programmed
	 * before the free-ring bases, then final control/ring depth/RX base,
	 * then interrupt routing/length words.
	 */
	vendor_ctl = readl(idm);
	value = vendor_ctl;
	value |= 0x000f0000;
	value = (value & 0xf00fffff) | 0x00f00000;
	value |= 0x00003000;
	writel(value, idm);
	writel(0x06060606, idm + 0x54);
	writel(0x00060606, idm + 0x58);
	writel(0x07070707, idm + 0x5c);
	writel(0x07070707, idm + 0x60);
	writel(7, idm + 0x5c0);
	writel(20, idm + 0x90);
	writel(1, idm + 0x94);
	writel(0xf49, idm + 0x3fc);
	writel(0x210, idm + 0x74);
	for (i = 0x14; i <= 0x34; i += 4)
		writel(0x00800080, idm + i);
	writel(50000, idm + 0x38);
	writel(128, idm + 0x10);
	writel(0, idm + 0x124);
	/* Keep the vendor np_init IDM bits Linux never touches (0xbc, 0x2c8). */
	printf("IDM pre: ctl=0x%08x 0x2c8=0x%08x 0xbc=0x%08x\n",
	       vendor_ctl, readl(idm + 0x2c8), readl(idm + 0xbc));
	writel(0x3d00, idm + 0x10c);
	writel(0x3d00, idm + 0x110);
	writel(0x3d00, idm + 0x40c);
	/*
	 * Only the normal RX free ring (0x104) belongs to this driver by
	 * default. Linux points rings 1..4 at IDM reserved memory
	 * (idm_base + IDM_FREE_RING1..4); U-Boot has no such allocation, and
	 * zx_free_rings=1 carves equivalent zero-filled rings out of the tail
	 * of the DMA window instead. Vendor np_init leaves all four at 0, which
	 * is what a plain boot keeps.
	 */
	vendor_r0 = readl(idm + 0x104);
	vendor_r1 = readl(idm + 0x108);
	/* 0x88 counts delivered, unreleased descriptors: the next pop. */
	zx_bp_locate_vendor(vendor_r0, readl(idm + 0x88));
	ring1 = vendor_r1;
	ring2 = readl(idm + 0x118);
	ring3 = readl(idm + 0x11c);
	ring4 = readl(idm + 0x408);
	printf("IDM rings: vendor r0=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x r4=0x%08x\n",
	       vendor_r0, ring1, ring2, ring3, ring4);
	switch (zx_ring_mode()) {
	case ZX_RINGS_OURS:
		ring1 = (u32)(zx_shared.dma_phys + ZX_RING1_OFFSET);
		ring2 = (u32)(zx_shared.dma_phys + ZX_RING2_OFFSET);
		ring3 = (u32)(zx_shared.dma_phys + ZX_RING3_OFFSET);
		ring4 = (u32)(zx_shared.dma_phys + ZX_RING4_OFFSET);
		writel(ring1, idm + 0x108);
		writel(ring2, idm + 0x118);
		writel(ring3, idm + 0x11c);
		writel(ring4, idm + 0x408);
		printf("IDM rings: ours r1=0x%08x r2=0x%08x r3=0x%08x r4=0x%08x\n",
		       ring1, ring2, ring3, ring4);
		break;
	case ZX_RINGS_VENDOR:
		printf("IDM rings: keeping vendor r1..r4\n");
		break;
	case ZX_RINGS_LINUX:
	default:
		/*
		 * idm_base is derived from the vendor ring-0 base minus Linux's
		 * FREE_RING0 offset, so ring 1 must reproduce the value np_init
		 * already programmed; a mismatch means the vendor layout differs.
		 */
		idm_base = vendor_r0 - ZX_IDM_FREE_RING0;
		ring1 = idm_base + ZX_IDM_FREE_RING1;
		ring2 = idm_base + ZX_IDM_FREE_RING2;
		ring3 = idm_base + ZX_IDM_FREE_RING3;
		ring4 = idm_base + ZX_IDM_FREE_RING4;
		writel(ring1, idm + 0x108);
		writel(ring2, idm + 0x118);
		writel(ring3, idm + 0x11c);
		writel(ring4, idm + 0x408);
		printf("IDM rings: linux idm_base=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x r4=0x%08x (vendor r1 was 0x%08x%s)\n",
		       idm_base, ring1, ring2, ring3, ring4, vendor_r1,
		       vendor_r1 == ring1 ? "" : " MISMATCH");
		break;
	}
	writel(zx_shared.dma_phys + ZX_FREE_OFFSET, idm + 0x104);
	writel(0, idm + 0xc0);
	value = (value & 0x8fffffff) | BIT(28);
	writel(value, idm);
	writel(ZX_RX_DEPTH - 1, idm + 0x70);
	writel(zx_shared.dma_phys, idm + 8);
	writel(0, idm + 0xc);
	writel(0x07ffffff, idm + 0x40); /* polling: all interrupts masked */
	writel(ZX_IDM_DIRECT_RX_MASK, idm + 0x44);
	writel(0x00ff0000, idm + 0x48);
	writel(0, idm + 0x4c);
	writel(ZX_IDM_LOCAL_MASK, idm + 0x50);
	writel(0x7c1, idm + 0x6c);
	zx_shared.tx_done = readl(idm + ZX_TX_DONE) & 0xffff;
	zx_shared.tx_prod = zx_shared.tx_done & (ZX_TX_DEPTH - 1);
	writel(zx_shared.dma_phys + ZX_TX_OFFSET, idm + 4);
	zx_shared.owned = true;
	/* Every slot must be valid before the first credit: see zx_bp_slot(). */
	zx_bp_prefill(zx_shared.bp);
	if (zx_shared.vendor_bp)
		zx_bp_prefill(zx_shared.vendor_bp);
	for (i = 0; i < ZX_POOL_COUNT; i++)
		zx_post_buffer(priv, i);
	/* Publish the complete BE supply rings before the initial credit count. */
	wmb();
	writel(ZX_POOL_COUNT - 1, idm + ZX_BP_REFILL);
	printf("IDM credits: wrote=%u read=0x%08x", ZX_POOL_COUNT - 1,
	       readl(idm + ZX_BP_REFILL));
	mdelay(1);
	printf(" after 1ms=0x%08x\n", readl(idm + ZX_BP_REFILL));
	printf("IDM post: ctl=0x%08x int=0x%08x mask=0x%08x local=0x%08x bp=0x%08x\n",
	       readl(idm), readl(idm + 0x40), readl(idm + 0x44),
	       readl(idm + 0x50), readl(idm + ZX_BP_REFILL));
}

/* Diagnostic-only offsets: Linux programs these, this driver does not. */
#define ZX_GLB_OAM_EN		0x0010
#define ZX_GREG_SMAC_RUNT	0x0034
#define ZX_GREG_SMAC6_RUNT	0x004c
#define ZX_GREG_XMAC_RUNT0	0x00d0
#define ZX_GREG_XMAC_RUNT1	0x00d4
#define ZX_GREG_BUFFER_USABLE	0x006c
#define ZX_ISU_CFG		0x10000
#define ZX_ISU_INIT_REQ		0x10004
#define ZX_ISU_DWRR_WEIGHT	0x10040
#define ZX_ISU_RING_GAP		0x1010c
#define ZX_ODMA_ISU_SP_EN	0x14000
/* Values used by Linux zx279133_nppu_early_prepare() (patch 340:5338). */
#define ZX_ISU_CFG_MASK		GENMASK(1, 0)
#define ZX_ISU_SPA_SP_EN	BIT(1)
#define ZX_ISU_INIT_REQ_MASK	GENMASK(2, 0)
#define ZX_ISU_INIT_REQ_VALUE	0x7
#define ZX_ISU_DWRR_WEIGHT_VALUE	0x01010202
#define ZX_ISU_RING_GAP_MASK	GENMASK(11, 0)
#define ZX_ISU_RING_GAP_VALUE	3
#define ZX_ODMA_ISU_SP_EN_BIT	BIT(0)
#define ZX_SDET_FRAME_CFG	0x2040
#define ZX_SDET_DOWN_FRAME_CFG	0x2044
#define ZX_SPA_TRAP_DMAC_HI	0x8398
#define ZX_SPA_TRAP_DMAC_LO	0x839c
#define ZX_SOPC_DUPLEX		0x343f0
/*
 * SMAC MMC counters. Only 0x714/0x718/0x780/0x784 are evidenced in ZWRT
 * (406-net-zx279133-direct-multiport-wan.patch); the error block is the
 * dwmac4-compatible layout inferred from them and is printed as a hint only.
 */
#define ZX_SMAC_MMC_TX_OCTETS	0x0714
#define ZX_SMAC_MMC_TX_FRAMES	0x0718
#define ZX_SMAC_MMC_RX_FRAMES	0x0780
#define ZX_SMAC_MMC_RX_OCTETS	0x0784
#define ZX_SMAC_MMC_RX_BCAST	0x078c
#define ZX_SMAC_MMC_RX_MCAST	0x0790
#define ZX_SMAC_MMC_RX_CRC	0x0794
#define ZX_SMAC_MMC_RX_ALIGN	0x0798
#define ZX_SMAC_MMC_RX_RUNT	0x079c
#define ZX_SMAC_MMC_RX_JABBER	0x07a0
#define ZX_SMAC_MMC_RX_UNDER	0x07a4
#define ZX_SMAC_MMC_RX_OVER	0x07a8
#define ZX_SMAC_MMC_RX_UNICAST	0x07c4

/*
 * zx_debug dump. Everything is read while the interface is still up, i.e.
 * before zx_stop() gates IDM ACLK. GREG/BMU/SMAC/ISU/SDET/SPA offsets are the
 * ones Linux zx279133_{greg,bmu,smac,nppu,sdet,spa}_prepare() program; IDM
 * offsets match zx_idm_init() and patch 406 idm_tx_configure().
 */
static void zx_dump(struct zx_eth_priv *priv, const char *when)
{
	void __iomem *idm = priv->base + ZX_IDM;
	void __iomem *smac = priv->base + ZX_SMAC(priv->smac_index);
	unsigned int posted = 0;
	unsigned int i;

	for (i = 0; i < ZX_POOL_COUNT; i++)
		if (zx_shared.posted[i])
			posted++;

	printf("ZX debug (%s): port=%u smac=%u flags=0x%08x\n", when,
	       priv->hw_port, priv->smac_index, zx_shared.flags);
	printf("  top: gate=0x%08x cci=0x%08x/0x%08x ppu_agclk=0x%08x\n",
	       readl(priv->top + ZX_PON_GATE), readl(priv->idm_cci),
	       readl(priv->idm_cci + 4),
	       readl(priv->pps + ZX_PPU_AGCLK_CFG));
	printf("  greg: size=0x%08x usable=0x%08x red=0x%08x smac6=0x%08x xmac0=0x%08x xmac1=0x%08x\n",
	       readl(priv->base + ZX_BMU_BUFFER_SIZE),
	       readl(priv->base + ZX_GREG_BUFFER_USABLE),
	       readl(priv->base + ZX_BMU_USABLE_SIZE),
	       readl(priv->base + ZX_GREG_SMAC6_RUNT),
	       readl(priv->base + ZX_GREG_XMAC_RUNT0),
	       readl(priv->base + ZX_GREG_XMAC_RUNT1));
	printf("  greg-smac:");
	for (i = 0; i < 4; i++)
		printf(" 0x%08x", readl(priv->base + ZX_GREG_SMAC_RUNT + 4 * i));
	printf(" uni=0x%08x glb=0x%08x\n",
	       readl(priv->base + 0x14 + 4 * priv->smac_index),
	       readl(priv->base + ZX_GLB_OAM_EN));
	printf("  bmu: en=0x%08x bppi=0x%08x bpo=0x%08x ncfg=0x%08x jcfg=0x%08x nmax=0x%08x jmax=0x%08x ncount=0x%08x jcount=0x%08x\n",
	       readl(priv->base + ZX_BMU_ENABLE),
	       readl(priv->base + ZX_BMU_BPPI_THRESH),
	       readl(priv->base + ZX_BMU_BPO_THRESH),
	       readl(priv->base + ZX_BMU_NORMAL_CFG),
	       readl(priv->base + ZX_BMU_JUMBO_CFG),
	       readl(priv->base + ZX_BMU_NORMAL_INDEX_MAX),
	       readl(priv->base + ZX_BMU_JUMBO_INDEX_MAX),
	       readl(priv->base + ZX_BMU_NORMAL_COUNT_REG),
	       readl(priv->base + ZX_BMU_JUMBO_COUNT_REG));
	printf("  bmu-base: 0x54=0x%08x 0x58=0x%08x 0x5c=0x%08x 0x60=0x%08x 0x64=0x%08x\n",
	       readl(priv->base + ZX_BMU_BPPE_BASE),
	       readl(priv->base + ZX_BMU_JUMBO_BPPE_BASE),
	       readl(priv->base + ZX_BMU_DESC_BASE),
	       readl(priv->base + ZX_BMU_NORMAL_BASE),
	       readl(priv->base + ZX_BMU_JUMBO_BASE));
	printf("  sipc: cfg=0x%08x gap=0x%08x ready=0x%08x\n",
	       readl(priv->base + ZX_SIPC_CFG),
	       readl(priv->base + ZX_SIPC_RX_GAP),
	       readl(priv->base + ZX_NP_READY));
	printf("  isu: cfg=0x%08x init=0x%08x dwrr=0x%08x gap=0x%08x odma=0x%08x\n",
	       readl(priv->base + ZX_ISU_CFG),
	       readl(priv->base + ZX_ISU_INIT_REQ),
	       readl(priv->base + ZX_ISU_DWRR_WEIGHT),
	       readl(priv->base + ZX_ISU_RING_GAP),
	       readl(priv->base + ZX_ODMA_ISU_SP_EN));
	printf("  sdet: up=0x%08x down=0x%08x\n",
	       readl(priv->base + ZX_SDET_FRAME_CFG),
	       readl(priv->base + ZX_SDET_DOWN_FRAME_CFG));
	printf("  spa-mac:");
	for (i = 0; i < 8; i++)
		printf(" %08x/%04x", readl(priv->base + ZX_SPA_MAC_HI + 8 * i),
		       readl(priv->base + ZX_SPA_MAC_LO + 8 * i) & 0xffff);
	printf("\n  spa-trap:");
	for (i = 0; i < 4; i++)
		printf(" %08x/%04x",
		       readl(priv->base + ZX_SPA_TRAP_DMAC_HI + 8 * i),
		       readl(priv->base + ZX_SPA_TRAP_DMAC_LO + 8 * i) & 0xffff);
	printf("\n  smac: conf=0x%08x 0x04=0x%08x 0x08=0x%08x 0x18=0x%08x 0xe0=0x%08x 0xb00=0x%08x 0xd00=0x%08x 0xd30=0x%08x gate=0x%08x\n",
	       readl(smac), readl(smac + 0x04), readl(smac + 0x08),
	       readl(smac + 0x18), readl(smac + 0xe0), readl(smac + 0xb00),
	       readl(smac + 0xd00), readl(smac + 0xd30),
	       readl(priv->base + 0xb8));
	printf("  smac-mmc: tx_oct=0x%08x tx_frm=0x%08x rx_frm=0x%08x rx_oct=0x%08x\n",
	       readl(smac + ZX_SMAC_MMC_TX_OCTETS),
	       readl(smac + ZX_SMAC_MMC_TX_FRAMES),
	       readl(smac + ZX_SMAC_MMC_RX_FRAMES),
	       readl(smac + ZX_SMAC_MMC_RX_OCTETS));
	printf("  smac-mmc-hint: bcast=0x%08x mcast=0x%08x crc=0x%08x align=0x%08x runt=0x%08x jabber=0x%08x under=0x%08x over=0x%08x uni=0x%08x\n",
	       readl(smac + ZX_SMAC_MMC_RX_BCAST),
	       readl(smac + ZX_SMAC_MMC_RX_MCAST),
	       readl(smac + ZX_SMAC_MMC_RX_CRC),
	       readl(smac + ZX_SMAC_MMC_RX_ALIGN),
	       readl(smac + ZX_SMAC_MMC_RX_RUNT),
	       readl(smac + ZX_SMAC_MMC_RX_JABBER),
	       readl(smac + ZX_SMAC_MMC_RX_UNDER),
	       readl(smac + ZX_SMAC_MMC_RX_OVER),
	       readl(smac + ZX_SMAC_MMC_RX_UNICAST));
	printf("  sopc: ready=0x%08x send=0x%08x duplex=0x%08x\n",
	       readl(priv->base + ZX_SOPC_READY(priv->smac_index)),
	       readl(priv->base + ZX_SOPC_SEND(priv->smac_index)),
	       readl(priv->base + ZX_SOPC_DUPLEX));
	printf("  idm: ctl=0x%08x txbase=0x%08x rxbase=0x%08x txcfg=0x%08x\n",
	       readl(idm), readl(idm + 4), readl(idm + 8), readl(idm + 0xc));
	printf("  idm-int: 0x40=0x%08x 0x44=0x%08x 0x48=0x%08x 0x4c=0x%08x 0x50=0x%08x\n",
	       readl(idm + 0x40), readl(idm + 0x44), readl(idm + 0x48),
	       readl(idm + 0x4c), readl(idm + 0x50));
	printf("  idm-wm: 0x54=0x%08x 0x58=0x%08x 0x5c=0x%08x 0x60=0x%08x 0x6c=0x%08x 0x70=0x%08x 0x74=0x%08x\n",
	       readl(idm + 0x54), readl(idm + 0x58), readl(idm + 0x5c),
	       readl(idm + 0x60), readl(idm + 0x6c), readl(idm + 0x70),
	       readl(idm + 0x74));
	printf("  idm-misc: 0x10=0x%08x 0x38=0x%08x 0x88=0x%08x 0x90=0x%08x 0x94=0x%08x 0xbc=0x%08x 0xc0=0x%08x 0x124=0x%08x 0x2c8=0x%08x 0x3fc=0x%08x 0x5c0=0x%08x\n",
	       readl(idm + 0x10), readl(idm + 0x38),
	       readl(idm + ZX_RX_RELEASE), readl(idm + 0x90), readl(idm + 0x94),
	       readl(idm + 0xbc), readl(idm + 0xc0), readl(idm + 0x124),
	       readl(idm + 0x2c8), readl(idm + 0x3fc), readl(idm + 0x5c0));
	printf("  idm-rx-q0-15:");
	for (i = 0; i < 8; i++)
		printf(" 0x%08x", readl(idm + 0xc4 + 4 * i));
	printf("\n  idm-rx-q16-23:");
	for (i = 0; i < 4; i++)
		printf(" 0x%08x", readl(idm + 0xe4 + 4 * i));
	printf("\n  idm-bp: 0x100=0x%08x 0x104=0x%08x 0x108=0x%08x 0x10c=0x%08x 0x110=0x%08x 0x118=0x%08x 0x11c=0x%08x 0x408=0x%08x 0x40c=0x%08x\n",
	       readl(idm + ZX_BP_REFILL), readl(idm + 0x104), readl(idm + 0x108),
	       readl(idm + 0x10c), readl(idm + 0x110), readl(idm + 0x118),
	       readl(idm + 0x11c), readl(idm + 0x408), readl(idm + 0x40c));
	printf("  drv: dma=0x%08llx rx_cons0=0x%04x vendor_bp=0x%08x tx_prod=0x%04x tx_done=0x%04x held=%d owned=%u gated=%u posted=%u/%u\n",
	       (unsigned long long)zx_shared.dma_phys, zx_shared.rx_cons[0],
	       zx_shared.vendor_bp_phys, zx_shared.tx_prod, zx_shared.tx_done,
	       zx_shared.held_buf, zx_shared.owned ? 1 : 0,
	       zx_shared.gated ? 1 : 0, posted, ZX_POOL_COUNT);
	printf("  drv-rings: r0=0x%08x r1=0x%08x r2=0x%08x r3=0x%08x r4=0x%08x (zx_free_rings=%u)\n",
	       (u32)(zx_shared.dma_phys + ZX_FREE_OFFSET),
	       (u32)(zx_shared.dma_phys + ZX_RING1_OFFSET),
	       (u32)(zx_shared.dma_phys + ZX_RING2_OFFSET),
	       (u32)(zx_shared.dma_phys + ZX_RING3_OFFSET),
	       (u32)(zx_shared.dma_phys + ZX_RING4_OFFSET),
	       !!(zx_shared.flags & ZX_FLAG_FREE_RINGS));
	printf("  drv-buf: payload_off=0x%x buf0=0x%08x buf%u=0x%08x\n",
	       ZX_PAYLOAD_OFFSET,
	       (u32)(zx_shared.dma_phys + ZX_POOL_OFFSET + ZX_PAYLOAD_OFFSET),
	       ZX_POOL_COUNT - 1,
	       (u32)(zx_shared.dma_phys + ZX_POOL_OFFSET +
		      (ZX_POOL_COUNT - 1) * ZX_PAGE_SIZE + ZX_PAYLOAD_OFFSET));
	printf("  rx-desc0[0..3]:");
	for (i = 0; i < 4; i++)
		printf(" %08x/%08x",
		       le32_to_cpu(READ_ONCE(zx_shared.rx[i].address)),
		       le32_to_cpu(READ_ONCE(zx_shared.rx[i].length_flags)));
	printf("\n");
	if (zx_shared.bp) {
		unsigned int nonzero = 0;

		printf("  bp[0..7]:");
		for (i = 0; i < 8; i++)
			printf(" 0x%08x", be32_to_cpu(zx_shared.bp[i]));
		printf("\n  bp[60..67]:");
		for (i = 60; i < 68; i++)
			printf(" 0x%08x", be32_to_cpu(zx_shared.bp[i]));
		for (i = 0; i < ZX_BP_DEPTH; i++)
			if (zx_shared.bp[i])
				nonzero++;
		printf("\n  bp-ring: nonzero=%u/%u (slot s offers buffer s%%%u)\n",
		       nonzero, ZX_BP_DEPTH, ZX_POOL_COUNT);
	}
	if (zx_shared.vendor_bp) {
		u32 pending = readl(idm + ZX_RX_RELEASE);

		printf("  vendor-bp[0..7]:");
		for (i = 0; i < 8; i++)
			printf(" 0x%08x",
			       be32_to_cpu(zx_shared.vendor_bp[i]));
		printf("\n  vendor-bp[%u..%u]:", pending & (ZX_BP_DEPTH - 1),
		       (pending + 3) & (ZX_BP_DEPTH - 1));
		for (i = 0; i < 4; i++)
			printf(" 0x%08x",
			       be32_to_cpu(zx_shared.vendor_bp[(pending + i) &
								       (ZX_BP_DEPTH - 1)]));
		printf("\n");
	}
	/*
	 * Descriptor-driven view of every RX ring. zx_recv() used to gate on the
	 * per-queue counter block at 0xc4.., whose queue mapping is inferred
	 * rather than evidenced in Linux, so report where hardware actually
	 * wrote the address ready marker instead.
	 */
	{
		unsigned int q, total = 0;

		for (q = 0; q < ZX_RX_QUEUES; q++) {
			struct zx_desc *ring = zx_shared.rx + q * ZX_RX_DEPTH;
			unsigned int hits = 0, first = 0;

			for (i = 0; i < ZX_RX_DEPTH; i++) {
				if (!le32_to_cpu(READ_ONCE(ring[i].address)))
					continue;
				if (!hits)
					first = i;
				hits++;
			}
			if (!hits)
				continue;
			total += hits;
			printf("  rx-scan q%u: nonzero=%u first=%u addr=0x%08x lf=0x%08x m0=0x%08x m1=0x%08x cons=%u\n",
			       q, hits, first,
			       le32_to_cpu(READ_ONCE(ring[first].address)),
			       le32_to_cpu(READ_ONCE(ring[first].length_flags)),
			       le32_to_cpu(READ_ONCE(ring[first].metadata[0])),
			       le32_to_cpu(READ_ONCE(ring[first].metadata[1])),
			       q < ZX_CPU_RX_QUEUES ? zx_shared.rx_cons[q] : 0);
		}
		printf("  rx-scan: total nonzero descs=%u\n", total);
	}
	/* Did hardware DMA anything into the posted buffers? */
	for (i = 0; i < 4; i++) {
		u8 *data = zx_buffer(priv, i);
		unsigned int j;

		zx_invalidate(data, 64);
		printf("  buf%u:", i);
		for (j = 0; j < 32; j++)
			printf(" %02x", data[j]);
		printf("\n");
	}
	printf("  idm-sweep 0x80..0xfc:");
	for (i = 0x80; i <= 0xfc; i += 4) {
		if (!((i - 0x80) % 32))
			printf("\n   ");
		printf(" %03x=%08x", i, readl(idm + i));
	}
	printf("\n  idm-sweep 0x100..0x12c:");
	for (i = 0x100; i <= 0x12c; i += 4) {
		if (!((i - 0x100) % 32))
			printf("\n   ");
		printf(" %03x=%08x", i, readl(idm + i));
	}
	printf("\n");
}

static int zx_write_hwaddr(struct udevice *dev)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	struct eth_pdata *pdata = dev_get_plat(dev);
	unsigned int slot;

	/* eth-uclass calls this during enumeration; keep enumeration passive. */
	if (!priv->running)
		return 0;
	if (!is_valid_ethaddr(pdata->enetaddr))
		return -EINVAL;
	slot = priv->hw_port - 2;
	writel(get_unaligned_be32(pdata->enetaddr + 2),
	       priv->base + ZX_SPA_MAC_HI + 8 * slot);
	zx_update(priv->base + ZX_SPA_MAC_LO + 8 * slot, GENMASK(15, 0),
		  get_unaligned_be16(pdata->enetaddr));
	return 0;
}

static int zx_read_rom_hwaddr(struct udevice *dev)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	struct eth_pdata *pdata = dev_get_plat(dev);
	const char *serial;
	u32 hi, lo, hash;
	u8 base[ETH_ALEN];
	bool found = false, from_serial = false;
	int i;

	/* Do not enable NPPT just to read a MAC at boot. */
	if (readl(priv->top + ZX_PON_GATE) & BIT(2)) {
		for (i = 0; i < 8; i++) {
			hi = readl(priv->base + ZX_SPA_MAC_HI + i * 8);
			lo = readl(priv->base + ZX_SPA_MAC_LO + i * 8);
			put_unaligned_be16(lo & 0xffff, base);
			put_unaligned_be32(hi, base + 2);
			if (is_valid_ethaddr(base)) {
				found = true;
				break;
			}
		}
	}
	/* eth-uclass also honors ethaddr/ethNaddr and permits an override. */
	if (!found && eth_env_get_enetaddr("ethaddr", base))
		found = true;
	if (!found) {
		serial = env_get("serial#");
		if (serial && *serial) {
			/* Stable local address only when a per-device identity is supplied. */
			hash = crc32(0, (const u8 *)serial, strlen(serial));
			base[0] = 0x02;
			base[1] = 0x13;
			put_unaligned_be32(hash, base + 2);
			found = true;
			from_serial = true;
		}
	}
	if (!found || !is_valid_ethaddr(base)) {
		memset(pdata->enetaddr, 0, ETH_ALEN);
		dev_err(dev, "no inherited MAC or serial#; set a unique ethaddr\n");
		return -ENODATA;
	}
	memcpy(pdata->enetaddr, base, ETH_ALEN);
	if (priv->hw_port > 2)
		pdata->enetaddr[5] ^= priv->hw_port - 2;
	if (from_serial)
		printf("LAN%u: using local MAC %pM derived from serial#; ethaddr overrides it\n",
		       priv->hw_port, pdata->enetaddr);
	return 0;
}

static int zx_alloc_dma(struct zx_eth_priv *priv)
{
	phys_addr_t page;

	if (zx_shared.dma)
		return 0;
	if (!dcache_status() || !gd->arch.tlb_emerg) {
		dev_err(priv->dev, "RX descriptors require initialized ARMv8 MMU tables\n");
		return -EOPNOTSUPP;
	}
	/* Isolate a complete 2 MiB MMU block; never change another heap user's PTE. */
	zx_shared.dma = memalign(MMU_SECTION_SIZE, ZX_DMA_SIZE);
	if (!zx_shared.dma)
		return -ENOMEM;
	zx_shared.dma_phys = map_to_sysmem(zx_shared.dma);
	/* Keep all 62 MiB of kernel preparation and all 32 MiB of HTTP RAM. */
	if (zx_shared.dma_phys < 0x86000000ULL ||
	    zx_shared.dma_phys + ZX_DMA_SIZE > 0x88000000ULL ||
	    !IS_ALIGNED(zx_shared.dma_phys, MMU_SECTION_SIZE))
		goto invalid;
	for (page = zx_shared.dma_phys; page < zx_shared.dma_phys + ZX_DMA_SIZE;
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
	zx_flush(zx_shared.dma, ZX_RX_NC_SIZE);
	zx_invalidate(zx_shared.dma, ZX_RX_NC_SIZE);
	mmu_set_region_dcache_behaviour(zx_shared.dma_phys, ZX_RX_NC_SIZE,
					DCACHE_OFF);
	zx_shared.rx_uncached = true;
	zx_shared.rx = (struct zx_desc *)zx_shared.dma;
	zx_shared.tx = (struct zx_desc *)(zx_shared.dma + ZX_TX_OFFSET);
	zx_shared.bp = (__be32 *)(zx_shared.dma + ZX_FREE_OFFSET);
	return 0;
invalid:
	dev_err(priv->dev, "DMA allocation is outside reserved U-Boot heap\n");
	free(zx_shared.dma);
	zx_shared.dma = NULL;
	return -ERANGE;
}

/*
 * Linux zx279133_nppu_early_prepare() (340-net-zx279133-npu-tables.patch:5338)
 * is the only code that initialises the ISU fabric between IDM and the SMACs;
 * until now this driver merely read those registers in the zx_debug dump. The
 * board evidence from the f394a351 run is that IDM consumed TX descriptors
 * while the SMAC1 MMC TX counters stayed 0, and that the SMAC1 MMC RX counters
 * advanced while every IDM RX queue counter stayed 0, i.e. both directions die
 * inside that fabric. Mirror the Linux sequence here: wait for the init request
 * to be idle, request a full init (bits [2:0]), program CFG/DWRR/RING_GAP/ODMA
 * and wait for the request to be consumed again. RING_GAP is written because
 * this board is not the zx279132 variant that skips it (vendor np_init left 5).
 *
 * A poll timeout is reported but does not abort the start: this is a bring-up
 * driver, and the zx_debug dump plus the ping attempt are still worth seeing.
 * Nothing is restored on stop; the second-stage U-Boot net stack is single-shot.
 */
static void zx_isu_prepare(struct zx_eth_priv *priv)
{
	void __iomem *base = priv->base;
	u32 cfg, init, dwrr, gap, odma, value;
	int ret;

	cfg = readl(base + ZX_ISU_CFG);
	init = readl(base + ZX_ISU_INIT_REQ);
	dwrr = readl(base + ZX_ISU_DWRR_WEIGHT);
	gap = readl(base + ZX_ISU_RING_GAP);
	odma = readl(base + ZX_ODMA_ISU_SP_EN);
	printf("ISU before: cfg=0x%08x init=0x%08x dwrr=0x%08x gap=0x%08x odma=0x%08x\n",
	       cfg, init, dwrr, gap, odma);

	ret = readl_poll_sleep_timeout(base + ZX_ISU_INIT_REQ, value,
				       !(value & ZX_ISU_INIT_REQ_MASK),
				       10, 10000);
	if (ret)
		printf("warning: ISU init request still busy before kick (0x%08x)\n",
		       value);

	writel((value & ~ZX_ISU_INIT_REQ_MASK) | ZX_ISU_INIT_REQ_VALUE,
	       base + ZX_ISU_INIT_REQ);
	writel((cfg & ~ZX_ISU_CFG_MASK) | ZX_ISU_SPA_SP_EN, base + ZX_ISU_CFG);
	writel(ZX_ISU_DWRR_WEIGHT_VALUE, base + ZX_ISU_DWRR_WEIGHT);
	writel((gap & ~ZX_ISU_RING_GAP_MASK) | ZX_ISU_RING_GAP_VALUE,
	       base + ZX_ISU_RING_GAP);
	writel(odma | ZX_ODMA_ISU_SP_EN_BIT, base + ZX_ODMA_ISU_SP_EN);

	ret = readl_poll_sleep_timeout(base + ZX_ISU_INIT_REQ, value,
				       !(value & ZX_ISU_INIT_REQ_MASK),
				       10, 10000);
	if (ret)
		printf("warning: ISU init request did not clear (0x%08x)\n",
		       value);

	printf("ISU after: cfg=0x%08x init=0x%08x dwrr=0x%08x gap=0x%08x odma=0x%08x\n",
	       readl(base + ZX_ISU_CFG), readl(base + ZX_ISU_INIT_REQ),
	       readl(base + ZX_ISU_DWRR_WEIGHT), readl(base + ZX_ISU_RING_GAP),
	       readl(base + ZX_ODMA_ISU_SP_EN));
}

static int zx_start(struct udevice *dev)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	bool first = false;
	int ret;

	if (zx_shared.fault)
		return -EIO;
	if (priv->running)
		return 0;
	zx_load_flags();
	if (zx_shared.owned && (zx_shared.flags & ZX_FLAG_FREE_RINGS))
		printf("ZX: zx_free_rings only applies to the first start; power-cycle to apply\n");
	if (!zx_shared.owned) {
		ret = zx_check_handoff(priv);
		if (ret)
			return ret;
		ret = zx_takeover_shared(priv);
		if (ret)
			return ret;
		zx_idm_cci_enable(priv);
		zx_ppu_probe(priv);
		ret = zx_init_backing(priv);
		if (ret)
			return ret;
		ret = zx_alloc_dma(priv);
		if (ret)
			return ret;
		zx_isu_prepare(priv);
		ret = zx_bringup_routes(priv);
		if (ret)
			goto fail;
		first = true;
	} else if (zx_shared.gated) {
		zx_update(priv->top + ZX_PON_GATE, 0, ZX_IDM_ACLK);
		readl(priv->top + ZX_PON_GATE);
		zx_shared.gated = false;
		zx_idm_cci_enable(priv);
	}
	zx_smac_down(priv);
	/* Internal GE PHYs require the NPPT 25 MHz reference before MDIO. */
	zx_update(priv->base + 0x200018, 0, BIT(12));
	ret = zx_phy_start(priv);
	if (ret)
		goto fail;
	if (first)
		zx_idm_init(priv);
	priv->running = true;
	zx_shared.running_mask |= BIT(priv->smac_index);
	ret = zx_write_hwaddr(dev);
	if (ret)
		goto fail;
	ret = zx_smac_up(priv);
	if (ret)
		goto fail;
	if (zx_shared.flags & ZX_FLAG_DEBUG)
		zx_dump(priv, "up");
	printf("LAN%u: SMAC%u / MDIO0 PHY 0x%x, 1000 Mbps full duplex (inherited NPPT)\n",
	       priv->hw_port, priv->smac_index, priv->phy_addr);
	return 0;
fail:
	zx_smac_down(priv);
	priv->running = false;
	zx_shared.running_mask &= ~BIT(priv->smac_index);
	if (zx_shared.owned) {
		if (!zx_shared.running_mask)
			zx_gate(priv);
	} else {
		/* No DMA address was published; restore ordinary heap attributes. */
		if (zx_shared.rx_uncached) {
			mmu_set_region_dcache_behaviour(zx_shared.dma_phys,
							ZX_RX_NC_SIZE,
							DCACHE_WRITEBACK);
			zx_shared.rx_uncached = false;
		}
		free(zx_shared.dma);
		zx_shared.dma = NULL;
	}
	return ret;
}

static int zx_tx_wait(struct zx_eth_priv *priv)
{
	u32 done;
	u16 delta;
	int ret;

	if (!zx_shared.tx_pending)
		return 0;
	ret = readl_poll_sleep_timeout(priv->base + ZX_IDM + ZX_TX_DONE, done,
				       (u16)(done - zx_shared.tx_done) != 0,
				       10, ZX_TX_TIMEOUT_US);
	if (ret)
		return ret;
	delta = (u16)(done - zx_shared.tx_done);
	if (delta != 1)
		return -EIO;
	/* Observe the completion before reusing the TX descriptor and bounce. */
	mb();
	zx_shared.tx_done = done;
	zx_shared.tx_prod = (zx_shared.tx_prod + 1) & (ZX_TX_DEPTH - 1);
	zx_shared.tx_pending = false;
	return 0;
}

static int zx_send(struct udevice *dev, void *packet, int length)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	struct zx_desc *desc;
	u8 *bounce = zx_shared.dma + ZX_BOUNCE_OFFSET;
	int ret, size;

	if (!priv->running || zx_shared.fault)
		return -ENETDOWN;
	if (length < ETH_HLEN || length > ZX_FRAME_MAX)
		return -EMSGSIZE;
	if (zx_shared.tx_pending)
		return -EBUSY;
	size = max(length, ETH_ZLEN);
	memcpy(bounce, packet, length);
	if (size > length)
		memset(bounce + length, 0, size - length);
	zx_flush(bounce, size);
	desc = zx_shared.tx + ZX_TX_QUEUE * ZX_TX_DEPTH + zx_shared.tx_prod;
	memset(desc, 0, sizeof(*desc));
	desc->address = cpu_to_le32(zx_shared.dma_phys + ZX_BOUNCE_OFFSET);
	desc->length_flags = cpu_to_le32((size << 1) | 0x0f000000);
	desc->metadata[0] = cpu_to_le32(0x00400000 | priv->hw_port << 16);
	desc->metadata[4] = cpu_to_le32(0x08000000);
	zx_flush(desc, sizeof(*desc));
	zx_shared.tx_pending = true;
	/* Payload and descriptor must reach RAM before the TX doorbell. */
	wmb();
	writel(1 << 17, priv->base + ZX_IDM + ZX_TX_DOORBELL);
	ret = zx_tx_wait(priv);
	if (ret) {
		zx_fault(priv, "TX completion timeout/invalid counter");
		return ret;
	}
	{
		static unsigned int txs;

		if (txs++ < 8)
			printf("TX ok len=%d port=%u\n", size, priv->hw_port);
	}
	return 0;
}

static int zx_release(struct zx_eth_priv *priv)
{
	unsigned int queue = zx_shared.held_queue;
	unsigned int index = zx_shared.held_buf;
	struct zx_desc *desc;

	if (zx_shared.held_buf < 0 && !zx_shared.held_foreign)
		return -EINVAL;
	desc = zx_shared.rx + queue * ZX_RX_DEPTH + zx_shared.rx_cons[queue];
	/*
	 * Address is the hardware ready marker (patch 330). The RX block is
	 * noncacheable: this aligned word store cannot flush stale neighboring
	 * DMA fields, even when the next descriptor shares a CPU cache line.
	 */
	WRITE_ONCE(desc->address, cpu_to_le32(0));
	zx_shared.rx_cons[queue] = (zx_shared.rx_cons[queue] + 1) &
				   (ZX_RX_DEPTH - 1);
	/* Make the ready clear visible before hardware can reuse the ring slot. */
	wmb();
	writel(1 | (queue << 12), priv->base + ZX_IDM + ZX_RX_RELEASE);
	if (!zx_shared.held_foreign)
		zx_post_buffer(priv, index);
	zx_bp_refresh(zx_shared.rx_cons[queue]);
	/* Publish the recycled BE supply slot before making it available. */
	wmb();
	writel(1, priv->base + ZX_IDM + ZX_BP_REFILL);
	zx_shared.held_buf = -1;
	zx_shared.held_foreign = NULL;
	zx_shared.held_dev = NULL;
	return 0;
}

/*
 * Vendor np_init's own buffer pool: 4096 x 0x900 bytes at NP 0xb00e8000,
 * offered by ring 0 slot s as 0xb00e8000 + s * 0x900. Slots the hardware
 * prefetched before the ring was refilled keep popping those addresses
 * (zx_bp_locate_vendor), so accept a descriptor whose address maps into
 * the reserved NP window mapped device-nGnRnE by init.c (0x90000000).
 */
#define ZX_VENDOR_NP_WINDOW	0x90000000
#define ZX_VENDOR_NP_SIZE	0x01000000
static bool zx_vendor_pkt(u32 address, u8 **pktp)
{
	u32 cpu;

	if (address & 0x3)
		return false;
	cpu = zx_np_to_cpu(address);
	if (cpu < ZX_VENDOR_NP_WINDOW ||
	    cpu + ZX_FRAME_MAX > ZX_VENDOR_NP_WINDOW + ZX_VENDOR_NP_SIZE)
		return false;
	*pktp = (u8 *)(uintptr_t)cpu;
	return true;
}

/*
 * Hardware keeps its own RX write pointer per queue, and vendor np_init left it
 * mid-ring on this board (0x88 read back 0x49). Linux polls descriptors
 * directly and never consults a per-queue counter, so resynchronise rx_cons to
 * the first ready descriptor instead of assuming index 0.
 */
static bool zx_rx_resync(struct zx_eth_priv *priv, unsigned int queue)
{
	struct zx_desc *ring = zx_shared.rx + queue * ZX_RX_DEPTH;
	unsigned int i;
	u16 cons = zx_shared.rx_cons[queue];

	for (i = 0; i < ZX_RX_DEPTH; i++) {
		unsigned int index = (cons + i) & (ZX_RX_DEPTH - 1);

		if (!le32_to_cpu(READ_ONCE(ring[index].address)))
			continue;
		if (i) {
			static unsigned int resyncs;

			if (resyncs++ < 8)
				printf("RX resync q=%u cons %u -> %u (+%u)\n",
				       queue, cons, index, i);
			zx_shared.rx_cons[queue] = index;
		}
		return true;
	}
	return false;
}

/*
 * Called before zx_fault() gates IDM ACLK: once the clock is off, IDM
 * registers can no longer be read, not even from the console.
 */
static void zx_rx_desc_info(struct zx_eth_priv *priv, unsigned int queue)
{
	struct zx_desc *desc = zx_shared.rx + queue * ZX_RX_DEPTH +
			       zx_shared.rx_cons[queue];
	void __iomem *idm = priv->base + ZX_IDM;
	u32 pending = readl(idm + ZX_RX_RELEASE);
	u32 address = le32_to_cpu(desc->address);
	u32 slot = pending & (ZX_BP_DEPTH - 1);
	unsigned int i;

	printf("RX desc q=%u idx=%u: addr=0x%08x lf=0x%08x m0=0x%08x m1=0x%08x m2=0x%08x m3=0x%08x m4=0x%08x m5=0x%08x\n",
	       queue, zx_shared.rx_cons[queue], address,
	       le32_to_cpu(desc->length_flags), le32_to_cpu(desc->metadata[0]),
	       le32_to_cpu(desc->metadata[1]), le32_to_cpu(desc->metadata[2]),
	       le32_to_cpu(desc->metadata[3]), le32_to_cpu(desc->metadata[4]),
	       le32_to_cpu(desc->metadata[5]));
	printf("RX idm: 0x88=0x%08x 0x8c=0x%08x 0x90=0x%08x 0xc4=0x%08x 0x100=0x%08x 0x104=0x%08x\n",
	       readl(idm + 0x88), readl(idm + 0x8c), readl(idm + 0x90),
	       readl(idm + 0xc4), readl(idm + ZX_BP_REFILL), readl(idm + 0x104));
	printf("RX free rings at slot %u: own=0x%08x vendor=0x%08x\n", slot,
	       be32_to_cpu(zx_shared.bp[slot]),
	       zx_shared.vendor_bp ? be32_to_cpu(zx_shared.vendor_bp[slot]) : 0);
	if (address) {
		const u8 *frame = (const u8 *)(uintptr_t)zx_np_to_cpu(address);

		printf("RX frame at CPU 0x%08x:", zx_np_to_cpu(address));
		for (i = 0; i < 16; i++)
			printf(" %02x", frame[i]);
		printf("\n");
	}
}

static int zx_recv(struct udevice *dev, int flags, uchar **packetp)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	unsigned int scanned;

	*packetp = NULL;
	if (!priv->running || zx_shared.fault)
		return -ENETDOWN;
	if (zx_shared.held_buf >= 0 || zx_shared.held_foreign)
		return -EBUSY;
	{
		static unsigned int polls;

		if (polls++ < 2)
			printf("RX poll %u\n", polls);
	}
	/*
	 * Bounded work even under a flood of malformed/foreign-port packets.
	 * Pass 0 checks rx_cons on every CPU queue; pass 1 additionally follows
	 * hardware's write pointer with zx_rx_resync().
	 */
	for (scanned = 0; scanned < 2 * ZX_CPU_RX_QUEUES; scanned++) {
		unsigned int pass = scanned / ZX_CPU_RX_QUEUES;
		struct zx_desc *desc;
		u32 address, word, offset;
		unsigned int queue = zx_shared.cursor++ % ZX_CPU_RX_QUEUES;
		unsigned int index;
		u16 count = zx_rx_count(priv, queue);
		u8 *pkt;
		bool foreign = false;
		int length;

		if (count > ZX_RX_DEPTH) {
			static unsigned int warns;

			if (warns++ < 4)
				printf("RX count q=%u is 0x%04x (counter mapping suspect)\n",
				       queue, count);
		}
		desc = zx_shared.rx + queue * ZX_RX_DEPTH +
		       zx_shared.rx_cons[queue];
		address = le32_to_cpu(READ_ONCE(desc->address));
		/*
		 * The counter block is advisory only: its queue mapping is not
		 * evidenced in Linux, and hardware may be ahead of rx_cons.
		 */
		if (!address) {
			if (!pass || !zx_rx_resync(priv, queue))
				continue;
			desc = zx_shared.rx + queue * ZX_RX_DEPTH +
			       zx_shared.rx_cons[queue];
			address = le32_to_cpu(READ_ONCE(desc->address));
			if (!address)
				continue;
		}
		/* Acquire length/metadata only after observing the nonzero address. */
		rmb();
		word = le32_to_cpu(READ_ONCE(desc->length_flags));
		offset = address - (zx_shared.dma_phys + ZX_POOL_OFFSET +
				    ZX_PAYLOAD_OFFSET);
		index = offset / ZX_PAGE_SIZE;
		if (address < zx_shared.dma_phys + ZX_POOL_OFFSET +
			       ZX_PAYLOAD_OFFSET ||
		    offset % ZX_PAGE_SIZE || index >= ZX_POOL_COUNT) {
			if (!zx_vendor_pkt(address, &pkt)) {
				zx_rx_desc_info(priv, queue);
				return zx_fault(priv, "RX address outside owned pool");
			}
			foreign = true;
			index = 0;
		} else {
			pkt = zx_buffer(priv, index);
			if (!zx_shared.posted[index]) {
				zx_rx_desc_info(priv, queue);
				return zx_fault(priv, "RX address already delivered");
			}
			zx_shared.posted[index] = false;
		}
		zx_shared.held_buf = foreign ? -1 : (int)index;
		zx_shared.held_foreign = foreign ? pkt : NULL;
		zx_shared.held_queue = queue;
		length = word & GENMASK(13, 0);
		zx_shared.held_len = length;
		if ((word & (BIT(14) | BIT(15))) ||
		    ((word >> 16) & 0x3f) != priv->hw_port ||
		    length < ETH_HLEN || length > ZX_FRAME_MAX) {
			static unsigned int drops;

			if (drops++ < 16)
				printf("RX drop len=%d word=0x%08x port=%u want=%u\n",
				       length, word, (word >> 16) & 0x3f,
				       priv->hw_port);
			zx_release(priv);
			continue;
		}
		zx_shared.held_dev = dev;
		if (!foreign)
			zx_invalidate(pkt, length);
		/* Finish ownership transfer before exposing bytes to the network stack. */
		rmb();
		{
			static unsigned int oks;

			if (oks++ < 8)
				printf("RX ok len=%d port=%u q=%u idx=%u buf=%s%u\n", length,
				       (word >> 16) & 0x3f, queue,
				       zx_shared.rx_cons[queue],
				       foreign ? "vendor:" : "",
				       foreign ? zx_np_to_cpu(address) : index);
		}
		*packetp = pkt;
		return length;
	}
	return -EAGAIN;
}

static int zx_free_pkt(struct udevice *dev, uchar *packet, int length)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);

	if (!priv->running || zx_shared.fault)
		return -ENETDOWN;
	if ((zx_shared.held_buf < 0 && !zx_shared.held_foreign) ||
	    zx_shared.held_dev != dev ||
	    packet != (zx_shared.held_foreign ? zx_shared.held_foreign :
		       zx_buffer(priv, zx_shared.held_buf)) ||
	    length != zx_shared.held_len)
		return -EINVAL;
	return zx_release(priv);
}

static void zx_stop(struct udevice *dev)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);

	/* Enumeration must not switch clocks or disturb vendor Ethernet. */
	if (!zx_shared.owned || !priv->running)
		return;
	if (zx_shared.fault) {
		priv->running = false;
		zx_shared.running_mask &= ~BIT(priv->smac_index);
		return;
	}
	zx_smac_down(priv);
	if (zx_shared.flags & ZX_FLAG_DEBUG)
		zx_dump(priv, "pre-stop");
	if ((zx_shared.held_buf >= 0 || zx_shared.held_foreign) &&
	    zx_shared.held_dev == dev)
		zx_release(priv);
	if (zx_tx_wait(priv)) {
		priv->running = false;
		zx_fault(priv, "TX completion timeout/invalid counter");
		return;
	}
	priv->running = false;
	zx_shared.running_mask &= ~BIT(priv->smac_index);
	if (!zx_shared.running_mask && !zx_shared.gated)
		zx_gate(priv);
}

static int zx_probe(struct udevice *dev)
{
	struct zx_eth_priv *priv = dev_get_priv(dev);
	ofnode node = dev_ofnode(dev);
	ofnode phy;
	u32 hw_port, smac_index;

	priv->dev = dev;
	hw_port = ofnode_read_u32_default(node, "zte,hw-port", ZX_LAN2_PORT);
	smac_index = ofnode_read_u32_default(node, "zte,smac-index",
					     ZX_LAN2_SMAC);
	if (hw_port < 2 || hw_port > 4 || smac_index < 1 || smac_index > 3)
		return -EINVAL;
	phy = ofnode_parse_phandle(node, "phy-handle", 0);
	if (!ofnode_valid(phy))
		return -EINVAL;
	priv->phy_addr = ofnode_read_u32_default(phy, "reg", -1);
	if (priv->phy_addr < 0 || priv->phy_addr > 31)
		return -EINVAL;
	priv->hw_port = hw_port;
	priv->smac_index = smac_index;
	priv->base = dev_remap_addr_name(dev, "nppt");
	priv->pps = dev_remap_addr_name(dev, "pps");
	priv->top = dev_remap_addr_name(dev, "topcrm");
	priv->idm_cci = dev_remap_addr_name(dev, "idm-cci");
	priv->pon_route = dev_remap_addr_name(dev, "pon-route");
	return priv->base && priv->pps && priv->top && priv->idm_cci &&
	       priv->pon_route ? 0 : -EINVAL;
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
