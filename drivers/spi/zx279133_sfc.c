// SPDX-License-Identifier: GPL-2.0-only
/*
 * ZTE ZX279133 SPI-MEM controller, based on the Linux ZX279133 SFC driver.
 * Firmware must initialise DDR and pinmux before U-Boot; clocks use DM CLK.
 */

#include <clk.h>
#include <dm.h>
#include <dm/device_compat.h>
#include <dm/read.h>
#include <env.h>
#include <regmap.h>
#include <spi.h>
#include <spi-mem.h>
#include <syscon.h>
#include <asm/io.h>
#include <linux/bitfield.h>
#include <linux/err.h>
#include <linux/iopoll.h>

/* Register offsets, bits and encodings are taken from the Linux driver. */
#define ZX_SFC_CTRL			0x04
#define ZX_SFC_TRIGGER			0x08
#define ZX_SFC_CFG			0x0c
#define ZX_SFC_MODE			0x10
#define ZX_SFC_FORMAT			0x14
#define ZX_SFC_LENGTH			0x18
#define ZX_SFC_ADDRESS			0x1c
#define ZX_SFC_COMMAND			0x20
#define ZX_SFC_IRQ_ENABLE		0x28
#define ZX_SFC_STATUS			0x2c
#define ZX_SFC_IRQ_STATUS		0x30
#define ZX_SFC_FIFO_STATUS		0x34
#define ZX_SFC_FIFO			0x38

#define ZX_SFC_CTRL_START		BIT(0)
#define ZX_SFC_MODE_DATA_OUT		BIT(0)
#define ZX_SFC_MODE_DATA_IN		BIT(1)
#define ZX_SFC_MODE_DUMMY		BIT(2)
#define ZX_SFC_MODE_ADDRESS		BIT(4)
#define ZX_SFC_STATUS_ERROR		0x36
#define ZX_SFC_FIFO_RX_COUNT		GENMASK(12, 8)
#define ZX_SFC_FIFO_TX_SPACE		GENMASK(20, 16)
#define ZX_SFC_IRQ_ALL			0x37

#define ZX_SFC_CFG_DEFAULT		0x0001c440
#define ZX_SFC_TIMEOUT_US		100000
#define ZX_SFC_DONE_TIMEOUT_US		1000000
#define ZX_SFC_FIFO_WORDS		16

struct zx_sfc {
	void __iomem *base;
	struct regmap *chipselect_map;
	u32 chipselect_offset;
	u32 chipselect_mask;
	ulong rate;
	bool broken;
};

static u32 zx_sfc_read(struct zx_sfc *sfc, unsigned int reg)
{
	return readl(sfc->base + reg);
}

static void zx_sfc_write(struct zx_sfc *sfc, unsigned int reg, u32 value)
{
	writel(value, sfc->base + reg);
}

static int zx_sfc_wait_idle(struct zx_sfc *sfc)
{
	u32 value;

	return readl_poll_sleep_timeout(sfc->base + ZX_SFC_CTRL, value,
					!(value & ZX_SFC_CTRL_START), 1,
					ZX_SFC_TIMEOUT_US);
}

static u32 zx_sfc_ack_irq(struct zx_sfc *sfc)
{
	u32 status = zx_sfc_read(sfc, ZX_SFC_IRQ_STATUS);

	if (status)
		zx_sfc_write(sfc, ZX_SFC_IRQ_STATUS, status);

	return status;
}

static u32 zx_sfc_errors(struct zx_sfc *sfc)
{
	return (zx_sfc_read(sfc, ZX_SFC_STATUS) |
		zx_sfc_read(sfc, ZX_SFC_IRQ_STATUS)) & ZX_SFC_STATUS_ERROR;
}

static int zx_sfc_stop(struct zx_sfc *sfc)
{
	u32 status;
	int ret;

	zx_sfc_write(sfc, ZX_SFC_IRQ_ENABLE, 0);
	status = zx_sfc_read(sfc, ZX_SFC_STATUS) | zx_sfc_ack_irq(sfc);
	zx_sfc_write(sfc, ZX_SFC_TRIGGER, 0);
	status |= zx_sfc_read(sfc, ZX_SFC_STATUS) | zx_sfc_ack_irq(sfc);
	ret = zx_sfc_wait_idle(sfc);
	status |= zx_sfc_read(sfc, ZX_SFC_STATUS) | zx_sfc_ack_irq(sfc);
	if (ret) {
		/* No reset provider: do not reuse a controller which did not stop. */
		sfc->broken = true;
		return ret;
	}

	return status & ZX_SFC_STATUS_ERROR ? -EIO : 0;
}

/*
 * Experiment only, defaults to zero: the manual register rungs are hundreds of
 * milliseconds apart because a human types them, while exec_op polls the FIFO
 * and releases the chip select within microseconds of the last clock.  These
 * knobs reproduce that pacing without a rebuild per rung.
 *
 * H5 rungs 1 and 2 showed that delaying either side alone does not help. The
 * route knobs skip CS selection or delay descriptor programming, respectively.
 * The CS route shares lsp0+0x2c with the SFC clocks and reset; only a route
 * change now writes that register. Keep these knobs until target validation.
 */
static void zx_sfc_exp_delay(const char *name)
{
	ulong ms = env_get_ulong(name, 10, 0);

	if (ms)
		mdelay(ms);
}

static int zx_sfc_pio(struct zx_sfc *sfc, const struct spi_mem_op *op)
{
	bool read = op->data.dir == SPI_MEM_DATA_IN;
	const u8 *tx = op->data.buf.out;
	u8 *rx = op->data.buf.in;
	unsigned int len = op->data.nbytes;
	u32 mask = read ? ZX_SFC_FIFO_RX_COUNT : ZX_SFC_FIFO_TX_SPACE;

	while (len) {
		u32 value, words;
		int ret;

		ret = readl_poll_sleep_timeout(sfc->base + ZX_SFC_FIFO_STATUS,
					       value, (value & mask) ||
					       zx_sfc_errors(sfc), 1,
					       ZX_SFC_TIMEOUT_US);
		if (ret)
			return ret;
		if (zx_sfc_errors(sfc))
			return -EIO;

		words = read ? FIELD_GET(ZX_SFC_FIFO_RX_COUNT, value) :
			      FIELD_GET(ZX_SFC_FIFO_TX_SPACE, value);
		if (words > ZX_SFC_FIFO_WORDS)
			return -EIO;

		while (words-- && len) {
			unsigned int count = min_t(unsigned int, len, sizeof(value));
			unsigned int i;

			/* Explicit little-endian packing also handles unaligned tails. */
			if (read) {
				value = zx_sfc_read(sfc, ZX_SFC_FIFO);
				for (i = 0; i < count; i++)
					rx[i] = value >> (8 * i);
				rx += count;
			} else {
				value = 0;
				for (i = 0; i < count; i++)
					value |= (u32)tx[i] << (8 * i);
				zx_sfc_write(sfc, ZX_SFC_FIFO, value);
				tx += count;
			}
			len -= count;
		}
	}

	return 0;
}

static bool zx_sfc_buswidth(u8 width)
{
	return width == 1 || width == 2 || width == 4;
}

static bool zx_sfc_supports_op(struct spi_slave *slave,
			       const struct spi_mem_op *op)
{
	struct zx_sfc *sfc = dev_get_priv(slave->dev->parent);

	if (!spi_mem_default_supports_op(slave, op))
		return false;
	if (spi_chip_select(slave->dev) != 0)
		return false;
	if (op->cmd.nbytes != 1 || op->cmd.buswidth != 1 ||
	    op->cmd.opcode > 0xff || op->data.ecc || op->data.swap16)
		return false;
	if (op->addr.nbytes > 4 ||
	    (op->addr.nbytes && !zx_sfc_buswidth(op->addr.buswidth)) ||
	    (op->dummy.nbytes && !zx_sfc_buswidth(op->dummy.buswidth)) ||
	    (op->data.nbytes && !zx_sfc_buswidth(op->data.buswidth)))
		return false;
	if (op->data.dir != SPI_MEM_NO_DATA &&
	    op->data.dir != SPI_MEM_DATA_IN && op->data.dir != SPI_MEM_DATA_OUT)
		return false;
	if (op->data.nbytes && op->data.dir == SPI_MEM_NO_DATA)
		return false;

	/* Address multi-lane enable uses the same lane selector as data. */
	if (op->addr.nbytes && op->addr.buswidth > 1 &&
	    op->addr.buswidth != op->data.buswidth)
		return false;

	/* Keep Linux's restriction on the reconstructed split-byte encoding. */
	if (op->dummy.nbytes && op->dummy.buswidth > 1 &&
	    op->dummy.nbytes >= op->dummy.buswidth)
		return false;
	if (op->max_freq && sfc->rate > op->max_freq)
		return false;

	return true;
}

static int zx_sfc_adjust_op_size(struct spi_slave *slave, struct spi_mem_op *op)
{
	/*
	 * Stream full pages (including OOB) through the FIFO under one command.
	 * A 64-byte cap would replay PROGRAM LOAD and could discard earlier data.
	 */
	return 0;
}

static int zx_sfc_exec_op(struct spi_slave *slave, const struct spi_mem_op *op)
{
	struct zx_sfc *sfc = dev_get_priv(slave->dev->parent);
	u32 format = 0, mode = 0, status;
	int ret, stop_ret;

	if (sfc->broken)
		return -EIO;
	if (!zx_sfc_supports_op(slave, op))
		return -EOPNOTSUPP;
	if (op->data.nbytes && !op->data.buf.in)
		return -EINVAL;

	ret = zx_sfc_wait_idle(sfc);
	if (ret) {
		zx_sfc_stop(sfc);
		goto out;
	}
	if (sfc->chipselect_map && !env_get_ulong("zx_skip_cs_map", 10, 0)) {
		u32 value;

		/*
		 * The route shares a register with SFC clocks and reset. U-Boot's
		 * regmap_update_bits() writes even if CS0 is already selected;
		 * avoid that redundant write immediately before each transfer.
		 */
		ret = regmap_read(sfc->chipselect_map, sfc->chipselect_offset,
				  &value);
		if (ret)
			goto out;
		if (value & sfc->chipselect_mask) {
			ret = regmap_write(sfc->chipselect_map,
					   sfc->chipselect_offset,
					   value & ~sfc->chipselect_mask);
			if (ret)
				goto out;
		}
	}
	zx_sfc_exp_delay("zx_pre_desc_ms");

	/* One command byte on one lane is encoded by zero, as in Linux. */
	if (op->addr.nbytes) {
		format |= (op->addr.nbytes - 1) << 5;
		mode |= ZX_SFC_MODE_ADDRESS;
		if (op->addr.buswidth >= 2)
			format |= BIT(4);
	}
	if (op->dummy.nbytes) {
		unsigned int width = op->dummy.buswidth;
		unsigned int whole = op->dummy.nbytes / width;
		unsigned int remainder = op->dummy.nbytes - whole;

		/* Deliberately preserve Linux's formula, including remainder. */
		mode |= ZX_SFC_MODE_DUMMY;
		format |= (whole << 12) | (((remainder << 3) / width) << 8);
	}
	if (op->data.buswidth == 2)
		format |= 4;
	else if (op->data.buswidth == 4)
		format |= 5;
	if (op->data.nbytes) {
		if (op->data.dir == SPI_MEM_DATA_IN)
			mode |= ZX_SFC_MODE_DATA_IN;
		else
			mode |= ZX_SFC_MODE_DATA_OUT;
	}

	/* Poll the same causes that complete the Linux driver's IRQ handler. */
	zx_sfc_write(sfc, ZX_SFC_IRQ_ENABLE, 0);
	zx_sfc_write(sfc, ZX_SFC_TRIGGER, 1);
	zx_sfc_write(sfc, ZX_SFC_COMMAND, op->cmd.opcode);
	zx_sfc_write(sfc, ZX_SFC_CFG, ZX_SFC_CFG_DEFAULT);
	zx_sfc_write(sfc, ZX_SFC_MODE, mode);
	zx_sfc_write(sfc, ZX_SFC_FORMAT, format);
	zx_sfc_write(sfc, ZX_SFC_ADDRESS, op->addr.val);
	zx_sfc_write(sfc, ZX_SFC_LENGTH, op->data.nbytes ? op->data.nbytes - 1 : 0);
	zx_sfc_write(sfc, ZX_SFC_IRQ_STATUS, 0xff);
	zx_sfc_write(sfc, ZX_SFC_IRQ_ENABLE, ZX_SFC_IRQ_ALL);
	zx_sfc_write(sfc, ZX_SFC_CTRL, ZX_SFC_CTRL_START);
	zx_sfc_exp_delay("zx_pre_pio_ms");

	ret = zx_sfc_pio(sfc, op);
	if (!ret)
		ret = readl_poll_sleep_timeout(sfc->base + ZX_SFC_IRQ_STATUS,
					       status, (status & ZX_SFC_IRQ_ALL) ||
					       zx_sfc_errors(sfc), 1,
					       ZX_SFC_DONE_TIMEOUT_US);

	zx_sfc_exp_delay("zx_pre_stop_ms");
	stop_ret = zx_sfc_stop(sfc);
	if (stop_ret)
		ret = stop_ret;
out:
	/* STOP reaching idle does not establish that the FIFO is empty. */
	if (ret)
		sfc->broken = true;
	return ret;
}

static int zx_sfc_set_speed(struct udevice *bus, uint hz)
{
	struct zx_sfc *sfc = dev_get_priv(bus);

	/* Check the provider's wire rate against the requested slave limit. */
	return !hz || sfc->rate > hz ? -ERANGE : 0;
}

static int zx_sfc_set_mode(struct udevice *bus, uint mode)
{
	u32 supported = SPI_TX_DUAL | SPI_TX_QUAD | SPI_RX_DUAL | SPI_RX_QUAD;

	return mode & ~supported ? -EOPNOTSUPP : 0;
}

static int zx_sfc_cs_info(struct udevice *bus, uint cs, struct spi_cs_info *info)
{
	return cs ? -EINVAL : 0;
}

static int zx_sfc_probe(struct udevice *dev)
{
	struct zx_sfc *sfc = dev_get_priv(dev);
	struct dm_spi_bus *bus = dev_get_uclass_priv(dev);
	struct ofnode_phandle_args args;
	struct clk *clk;
	ulong rate;
	u32 max_hz;
	int ret;

	sfc->base = dev_read_addr_ptr(dev);
	if (!sfc->base)
		return -EINVAL;

	/* Clock provider owns gates, divider and reset; use its actual rate. */
	clk = devm_clk_get(dev, "pclk");
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	ret = clk_enable(clk);
	if (ret)
		return ret;
	ret = dev_read_u32(dev, "spi-max-frequency", &max_hz);
	if (ret || !max_hz)
		return -EINVAL;
	clk = devm_clk_get(dev, "wclk");
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	ret = clk_enable(clk);
	if (ret)
		return ret;

	/* Stop at the inherited rate before changing the wire clock divider. */
	ret = zx_sfc_stop(sfc);
	/* -EIO reports inherited status after STOP has successfully reached idle. */
	if (ret && ret != -EIO)
		return ret;

	rate = clk_set_rate(clk, max_hz);
	if (IS_ERR_VALUE(rate))
		return (long)rate;
	rate = clk_get_rate(clk);
	if (IS_ERR_VALUE(rate))
		return (long)rate;
	if (!rate)
		return -EINVAL;
	sfc->rate = rate;

	if (rate > max_hz)
		return -ERANGE;
	bus->max_hz = max_hz;

	if (dev_read_bool(dev, "zte,spi-chipselect")) {
		if (dev_read_size(dev, "zte,spi-chipselect") != 3 * sizeof(u32))
			return -EINVAL;
		ret = dev_read_phandle_with_args(dev, "zte,spi-chipselect", NULL,
						 2, 0, &args);
		if (ret)
			return ret;
		sfc->chipselect_offset = args.args[0];
		sfc->chipselect_mask = args.args[1];
		if ((sfc->chipselect_offset & 3) || !sfc->chipselect_mask ||
		    (sfc->chipselect_mask & (sfc->chipselect_mask - 1)))
			return -EINVAL;
		sfc->chipselect_map = syscon_node_to_regmap(args.node);
		if (IS_ERR(sfc->chipselect_map))
			return PTR_ERR(sfc->chipselect_map);
	}

	dev_info(dev, "SPI-MEM at %lu Hz (64-byte FIFO, PIO)\n", rate);
	return 0;
}

static const struct spi_controller_mem_ops zx_sfc_mem_ops = {
	.adjust_op_size = zx_sfc_adjust_op_size,
	.supports_op = zx_sfc_supports_op,
	.exec_op = zx_sfc_exec_op,
};

static const struct dm_spi_ops zx_sfc_ops = {
	.mem_ops = &zx_sfc_mem_ops,
	.set_speed = zx_sfc_set_speed,
	.set_mode = zx_sfc_set_mode,
	.cs_info = zx_sfc_cs_info,
};

static const struct udevice_id zx_sfc_ids[] = {
	{ .compatible = "zte,zx279133-sfc" },
	{ }
};

U_BOOT_DRIVER(zx279133_sfc) = {
	.name = "zx279133_sfc",
	.id = UCLASS_SPI,
	.of_match = zx_sfc_ids,
	.ops = &zx_sfc_ops,
	.probe = zx_sfc_probe,
	.priv_auto = sizeof(struct zx_sfc),
};
