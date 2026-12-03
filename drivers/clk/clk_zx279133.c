// SPDX-License-Identifier: GPL-2.0+
/* Minimal second-stage SFC clock provider, based on ZWRT's LSP0 driver. */
#include <clk-uclass.h>
#include <dm.h>
#include <regmap.h>
#include <syscon.h>
#include <linux/err.h>
#include <linux/kernel.h>

#define SFC_CTRL 0x2c
#define SFC_DIV_MASK GENMASK(11, 6)
#define SFC_PARENT_RATE 100000000UL

struct zx279133_clk_priv {
	struct regmap *lsp;
	struct regmap *top;
};

static int zx_clk_request(struct clk *clk)
{
	return clk->id > 1 ? -EINVAL : 0;
}

static ulong zx_clk_get_rate(struct clk *clk)
{
	struct zx279133_clk_priv *priv = dev_get_priv(clk->dev);
	u32 value;
	int ret;

	/* ID 0 is the inherited peripheral bus gate; its rate is not changed. */
	if (!clk->id)
		return -EOPNOTSUPP;
	ret = regmap_read(priv->lsp, SFC_CTRL, &value);
	if (ret)
		return ret;
	return SFC_PARENT_RATE / (((value & SFC_DIV_MASK) >> 6) + 1);
}

static ulong zx_clk_set_rate(struct clk *clk, ulong rate)
{
	struct zx279133_clk_priv *priv = dev_get_priv(clk->dev);
	ulong div;
	int ret;

	if (!clk->id || !rate)
		return -EINVAL;
	div = DIV_ROUND_UP(SFC_PARENT_RATE, rate);
	if (!div || div > 64)
		return -ERANGE;
	ret = regmap_update_bits(priv->lsp, SFC_CTRL, SFC_DIV_MASK,
				 (div - 1) << 6);
	return ret ? ret : zx_clk_get_rate(clk);
}

static int zx_clk_enable(struct clk *clk)
{
	struct zx279133_clk_priv *priv = dev_get_priv(clk->dev);
	int ret;

	/* Gate only; preserve the firmware's PLLs and bus clock dividers. */
	if (clk->id) {
		ret = regmap_update_bits(priv->top, 0x38, BIT(16), BIT(16));
		if (ret)
			return ret;
	}
	/* Reset bit 4 is active low. Do not pulse it while another user runs. */
	return regmap_update_bits(priv->lsp, SFC_CTRL,
				 BIT(clk->id) | BIT(4), BIT(clk->id) | BIT(4));
}

static int zx_clk_probe(struct udevice *dev)
{
	struct zx279133_clk_priv *priv = dev_get_priv(dev);

	priv->lsp = syscon_regmap_lookup_by_phandle(dev, "zte,lsp0");
	if (IS_ERR(priv->lsp))
		return PTR_ERR(priv->lsp);
	priv->top = syscon_regmap_lookup_by_phandle(dev, "zte,topcrm");
	if (IS_ERR(priv->top))
		return PTR_ERR(priv->top);
	return 0;
}

static const struct clk_ops zx_clk_ops = {
	.request = zx_clk_request,
	.get_rate = zx_clk_get_rate,
	.set_rate = zx_clk_set_rate,
	.enable = zx_clk_enable,
};

static const struct udevice_id zx_clk_ids[] = {
	{ .compatible = "zte,zx279133-uboot-sfc-clk" },
	{ }
};

U_BOOT_DRIVER(zx279133_sfc_clk) = {
	.name = "zx279133_sfc_clk",
	.id = UCLASS_CLK,
	.of_match = zx_clk_ids,
	.probe = zx_clk_probe,
	.priv_auto = sizeof(struct zx279133_clk_priv),
	.ops = &zx_clk_ops,
};
