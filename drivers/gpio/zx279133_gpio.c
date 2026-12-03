// SPDX-License-Identifier: GPL-2.0+
/*
 * ZTE ZX279133 GPIO banks.
 *
 * Register layout and 16-bit accesses follow the Linux
 * 120-gpio-zx279133.patch. GPIO muxing is a separate pinctrl operation;
 * this driver requires the pins to have been muxed to GPIO by prior firmware.
 */

#include <dm.h>
#include <errno.h>
#include <asm/gpio.h>
#include <asm/io.h>
#include <dm/read.h>
#include <linux/bitops.h>

#define ZX_GPIO_DIR		0x00
#define ZX_GPIO_DATA		0x14
#define ZX_GPIO_SET		0x18
#define ZX_GPIO_CLEAR		0x1c
#define ZX_GPIO_BANK_WIDTH	16

struct zx279133_gpio_priv {
	void __iomem *base;
	u16 valid_mask;
};

static bool zx279133_gpio_valid(struct zx279133_gpio_priv *priv,
				unsigned int offset)
{
	return offset < ZX_GPIO_BANK_WIDTH && (priv->valid_mask & BIT(offset));
}

static int zx279133_gpio_request(struct udevice *dev, unsigned int offset,
				 const char *label)
{
	struct zx279133_gpio_priv *priv = dev_get_priv(dev);

	/* No pinmux writes: the firmware must already have selected GPIO. */
	return zx279133_gpio_valid(priv, offset) ? 0 : -EINVAL;
}

static int zx279133_gpio_direction_input(struct udevice *dev,
					 unsigned int offset)
{
	struct zx279133_gpio_priv *priv = dev_get_priv(dev);
	u16 direction;

	if (!zx279133_gpio_valid(priv, offset))
		return -EINVAL;

	/* DIR: 1 = output, 0 = input; preserve every other line. */
	direction = readw(priv->base + ZX_GPIO_DIR);
	writew(direction & ~BIT(offset), priv->base + ZX_GPIO_DIR);

	return 0;
}

static int zx279133_gpio_set_value(struct udevice *dev, unsigned int offset,
				   int value)
{
	struct zx279133_gpio_priv *priv = dev_get_priv(dev);

	if (!zx279133_gpio_valid(priv, offset))
		return -EINVAL;

	/* SET/CLEAR are atomic bit writes, not data register RMW operations. */
	writew(BIT(offset), priv->base + (value ? ZX_GPIO_SET : ZX_GPIO_CLEAR));

	return 0;
}

static int zx279133_gpio_direction_output(struct udevice *dev,
					  unsigned int offset, int value)
{
	struct zx279133_gpio_priv *priv = dev_get_priv(dev);
	u16 direction;
	int ret;

	/* Latch the level before enabling the output driver. */
	ret = zx279133_gpio_set_value(dev, offset, value);
	if (ret)
		return ret;

	direction = readw(priv->base + ZX_GPIO_DIR);
	writew(direction | BIT(offset), priv->base + ZX_GPIO_DIR);

	return 0;
}

static int zx279133_gpio_get_value(struct udevice *dev, unsigned int offset)
{
	struct zx279133_gpio_priv *priv = dev_get_priv(dev);

	if (!zx279133_gpio_valid(priv, offset))
		return -EINVAL;

	return !!(readw(priv->base + ZX_GPIO_DATA) & BIT(offset));
}

static int zx279133_gpio_get_function(struct udevice *dev, unsigned int offset)
{
	struct zx279133_gpio_priv *priv = dev_get_priv(dev);

	if (!zx279133_gpio_valid(priv, offset))
		return -EINVAL;

	/* Reports the GPIO direction register, not the separate pinmux state. */
	return readw(priv->base + ZX_GPIO_DIR) & BIT(offset) ?
		GPIOF_OUTPUT : GPIOF_INPUT;
}

static int zx279133_gpio_probe(struct udevice *dev)
{
	struct zx279133_gpio_priv *priv = dev_get_priv(dev);
	struct gpio_dev_priv *uc_priv = dev_get_uclass_priv(dev);
	fdt_size_t size;
	u32 ngpios;
	int ret;

	ret = dev_read_u32(dev, "ngpios", &ngpios);
	if (ret)
		return ret;
	if (ngpios != 6 && ngpios != ZX_GPIO_BANK_WIDTH)
		return -EINVAL;

	if (dev_read_addr_size(dev, &size) == FDT_ADDR_T_NONE ||
	    size < ZX_GPIO_CLEAR + sizeof(u16))
		return -EINVAL;

	priv->base = dev_remap_addr(dev);
	if (!priv->base)
		return -EINVAL;

	priv->valid_mask = GENMASK(ngpios - 1, 0);
	uc_priv->gpio_count = ngpios;
	uc_priv->bank_name = dev_read_string(dev, "gpio-bank-name");
	if (!uc_priv->bank_name)
		uc_priv->bank_name = dev->name;

	return 0;
}

static const struct dm_gpio_ops zx279133_gpio_ops = {
	.request = zx279133_gpio_request,
	.direction_input = zx279133_gpio_direction_input,
	.direction_output = zx279133_gpio_direction_output,
	.get_value = zx279133_gpio_get_value,
	.set_value = zx279133_gpio_set_value,
	.get_function = zx279133_gpio_get_function,
	.xlate = gpio_xlate_offs_flags,
};

static const struct udevice_id zx279133_gpio_ids[] = {
	{ .compatible = "zte,zx279133-gpio" },
	{ }
};

U_BOOT_DRIVER(zx279133_gpio) = {
	.name = "zx279133_gpio",
	.id = UCLASS_GPIO,
	.of_match = zx279133_gpio_ids,
	.probe = zx279133_gpio_probe,
	.ops = &zx279133_gpio_ops,
	.priv_auto = sizeof(struct zx279133_gpio_priv),
};
