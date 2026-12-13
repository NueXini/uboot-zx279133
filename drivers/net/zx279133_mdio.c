// SPDX-License-Identifier: GPL-2.0-only
/*
 * ZX279133 MDIO. Register/clock sequences: ZWRT patches 250-mdio and
 * 100-clk. Keep the firmware divider; its parent rate is firmware-owned.
 * Probe is passive: clocks/reset are touched only by an MDIO transaction.
 */
#include <dm.h>
#include <dm/device_compat.h>
#include <asm/io.h>
#include <linux/bitfield.h>
#include <linux/delay.h>
#include <linux/iopoll.h>
#include <miiphy.h>

#define ZX_MDIO_WDATA		0x04
#define ZX_MDIO_RDATA		0x08
#define ZX_MDIO_C45_REG		0x0c
#define ZX_MDIO_STATUS		0x10
#define ZX_MDIO_CONTROL		0x14
#define ZX_MDIO_START		BIT(14)
#define ZX_MDIO_C45		BIT(13)
#define ZX_MDIO_FACTORY		BIT(12)
#define ZX_MDIO_OP		GENMASK(11, 10)
#define ZX_MDIO_PHY		GENMASK(9, 5)
#define ZX_MDIO_REG		GENMASK(4, 0)
#define ZX_MDIO_CLK_GATES	GENMASK(1, 0)
#define ZX_MDIO_RESET_N		BIT(4)
#define ZX_MDIO_DIV		GENMASK(17, 11)

struct zx_mdio_priv {
	void __iomem *base;
	void __iomem *clock;
	bool ready;
};

static int zx_mdio_enable(struct udevice *dev)
{
	struct zx_mdio_priv *priv = dev_get_priv(dev);
	u32 value;

	if (priv->ready)
		return 0;
	value = readl(priv->clock);
	if (!(value & ZX_MDIO_DIV)) {
		dev_err(dev, "firmware MDIO divider is unset; parent rate unknown\n");
		return -EOPNOTSUPP;
	}
	value |= ZX_MDIO_CLK_GATES;
	writel(value, priv->clock);
	/* Reset only a controller which firmware left in reset. */
	if (!(value & ZX_MDIO_RESET_N)) {
		udelay(300);
		writel(value | ZX_MDIO_RESET_N, priv->clock);
		udelay(300);
	}
	readl(priv->clock);
	priv->ready = true;
	return 0;
}

static int zx_mdio_transfer(struct zx_mdio_priv *priv, u32 control)
{
	u32 status;
	int ret;

	writel(0, priv->base + ZX_MDIO_STATUS);
	writel(control | ZX_MDIO_START, priv->base + ZX_MDIO_CONTROL);
	ret = readl_poll_sleep_timeout(priv->base + ZX_MDIO_STATUS, status,
				       status & BIT(0), 50, 10000);
	/* Clear completion and START on both success and timeout. */
	writel(0, priv->base + ZX_MDIO_STATUS);
	writel(control, priv->base + ZX_MDIO_CONTROL);
	return ret;
}

static int zx_mdio_access(struct udevice *dev, int addr, int devad,
			  int reg, u16 value, bool write)
{
	struct zx_mdio_priv *priv = dev_get_priv(dev);
	u32 control;
	int ret;

	if (addr < 0 || addr > 31 || reg < 0 ||
	    (devad == MDIO_DEVAD_NONE ? reg > 31 :
	     (devad < 0 || devad > 31 || reg > 0xffff)))
		return -EINVAL;
	ret = zx_mdio_enable(dev);
	if (ret)
		return ret;
	control = ZX_MDIO_FACTORY | FIELD_PREP(ZX_MDIO_PHY, addr);
	if (devad != MDIO_DEVAD_NONE) {
		/* Native C45 preserves firmware's other non-command control bits. */
		control = readl(priv->base + ZX_MDIO_CONTROL);
		control &= ~(ZX_MDIO_REG | ZX_MDIO_PHY | ZX_MDIO_OP | ZX_MDIO_START);
		control |= ZX_MDIO_FACTORY | ZX_MDIO_C45 |
			   FIELD_PREP(ZX_MDIO_PHY, addr) |
			   FIELD_PREP(ZX_MDIO_REG, devad);
		if (write)
			writel(value, priv->base + ZX_MDIO_WDATA);
		writel(reg, priv->base + ZX_MDIO_C45_REG);
		ret = zx_mdio_transfer(priv, control); /* C45 address opcode 0 */
		if (ret)
			return ret;
		control |= FIELD_PREP(ZX_MDIO_OP, write ? 1 : 3);
	} else {
		control |= FIELD_PREP(ZX_MDIO_REG, reg) |
			   FIELD_PREP(ZX_MDIO_OP, write ? 1 : 2);
		if (write)
			writel(value, priv->base + ZX_MDIO_WDATA);
	}
	ret = zx_mdio_transfer(priv, control);
	if (ret || write)
		return ret;
	return readl(priv->base + ZX_MDIO_RDATA) & 0xffff;
}

static int zx_mdio_read(struct udevice *dev, int addr, int devad, int reg)
{
	return zx_mdio_access(dev, addr, devad, reg, 0, false);
}

static int zx_mdio_write(struct udevice *dev, int addr, int devad, int reg,
			 u16 value)
{
	return zx_mdio_access(dev, addr, devad, reg, value, true);
}

static int zx_mdio_probe(struct udevice *dev)
{
	struct zx_mdio_priv *priv = dev_get_priv(dev);

	priv->base = dev_remap_addr_name(dev, "mdio");
	priv->clock = dev_remap_addr_name(dev, "clock");
	return priv->base && priv->clock ? 0 : -EINVAL;
}

static const struct mdio_ops zx_mdio_ops = {
	.read = zx_mdio_read,
	.write = zx_mdio_write,
};

static const struct udevice_id zx_mdio_ids[] = {
	{ .compatible = "zte,zx279133-uboot-mdio" },
	{ }
};

U_BOOT_DRIVER(zx279133_mdio) = {
	.name = "zx279133_mdio",
	.id = UCLASS_MDIO,
	.of_match = zx_mdio_ids,
	.probe = zx_mdio_probe,
	.ops = &zx_mdio_ops,
	.priv_auto = sizeof(struct zx_mdio_priv),
};
