// SPDX-License-Identifier: GPL-2.0+
/*
 * ZTE ZX279133 UART, using the ZTE PL011 register layout.
 *
 * Register offsets, access width and flag bits: Linux v7.3
 * drivers/tty/serial/amba-pl011.c (pl011_zte_offsets, vendor_zte) and
 * include/linux/amba/serial.h (ZX_UART011_*, ZX_UART01x_FR_BUSY).
 * The ZX279133 Linux 220-serial-pl011 patch uses this layout for earlycon.
 * Clocks, reset, line format and baud divisors must be set by prior firmware.
 */

#include <dm.h>
#include <errno.h>
#include <serial.h>
#include <asm/io.h>
#include <dm/read.h>
#include <linux/bitops.h>

#define ZX_UART_DR		0x04
#define ZX_UART_FR		0x14

#define ZX_UART_DR_DATA_MASK	0xff
#define ZX_UART_DR_ERROR_MASK	GENMASK(11, 8)
#define ZX_UART_FR_RXFE		BIT(4)
#define ZX_UART_FR_TXFF		BIT(5)
#define ZX_UART_FR_TXFE		BIT(7)
#define ZX_UART_FR_BUSY		BIT(8)

struct zx279133_serial_priv {
	void __iomem *base;
	u32 baudrate;
};

static int zx279133_serial_setbrg(struct udevice *dev, int baudrate)
{
	struct zx279133_serial_priv *priv = dev_get_priv(dev);

	/* Acknowledge the inherited rate without touching clocks or divisors. */
	if (baudrate <= 0 || baudrate != priv->baudrate)
		return -EINVAL;

	return 0;
}

static int zx279133_serial_putc(struct udevice *dev, const char ch)
{
	struct zx279133_serial_priv *priv = dev_get_priv(dev);

	if (readl(priv->base + ZX_UART_FR) & ZX_UART_FR_TXFF)
		return -EAGAIN;

	writel((u8)ch, priv->base + ZX_UART_DR);
	return 0;
}

static int zx279133_serial_getc(struct udevice *dev)
{
	struct zx279133_serial_priv *priv = dev_get_priv(dev);
	u32 data;

	if (readl(priv->base + ZX_UART_FR) & ZX_UART_FR_RXFE)
		return -EAGAIN;

	data = readl(priv->base + ZX_UART_DR);
	/* ZTE has no documented RSR/ECR: do not write the standard PL011 ECR. */
	if (data & ZX_UART_DR_ERROR_MASK)
		return -EIO;

	return data & ZX_UART_DR_DATA_MASK;
}

static int zx279133_serial_pending(struct udevice *dev, bool input)
{
	struct zx279133_serial_priv *priv = dev_get_priv(dev);
	u32 flags = readl(priv->base + ZX_UART_FR);

	if (input)
		return !(flags & ZX_UART_FR_RXFE);

	return !(flags & ZX_UART_FR_TXFE) || (flags & ZX_UART_FR_BUSY);
}

static int zx279133_serial_probe(struct udevice *dev)
{
	struct zx279133_serial_priv *priv = dev_get_priv(dev);
	fdt_size_t size;
	int ret;

	if (dev_read_addr_size(dev, &size) == FDT_ADDR_T_NONE ||
	    size < ZX_UART_FR + sizeof(u32))
		return -EINVAL;

	priv->base = dev_remap_addr(dev);
	if (!priv->base)
		return -EINVAL;

	ret = dev_read_u32(dev, "current-speed", &priv->baudrate);
	if (ret)
		return ret;
	if (!priv->baudrate || priv->baudrate > 0x7fffffff)
		return -EINVAL;

	return 0;
}

static const struct dm_serial_ops zx279133_serial_ops = {
	.putc = zx279133_serial_putc,
	.getc = zx279133_serial_getc,
	.pending = zx279133_serial_pending,
	.setbrg = zx279133_serial_setbrg,
};

static const struct udevice_id zx279133_serial_ids[] = {
	{ .compatible = "zte,zx279133-uart" },
	{ }
};

U_BOOT_DRIVER(zx279133_serial) = {
	.name = "zx279133_serial",
	.id = UCLASS_SERIAL,
	.of_match = zx279133_serial_ids,
	.probe = zx279133_serial_probe,
	.ops = &zx279133_serial_ops,
	.priv_auto = sizeof(struct zx279133_serial_priv),
	.flags = DM_FLAG_PRE_RELOC,
};
