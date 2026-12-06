// SPDX-License-Identifier: GPL-2.0-only
/*
 * ZTE ZX279133 system reset through watchdog 0.
 *
 * The SoC exposes no "reset now" register that a second-stage U-Boot can
 * poke directly: the vendor firmware resets by giving WDT0 a short timeout
 * and letting it expire.  Register offsets, the key prefix and the reset
 * routing mask come from the vendor driver in ZWRT
 * (target/linux/zte/patches-7.3/140-watchdog-zx279133.patch).
 *
 * Probe only enables the WDT0 clock gates and its reset route, and stops any
 * counter the vendor firmware left running.  The counter is armed solely on a
 * reset request, so a long vendor read can never be interrupted by it.
 */

#include <dm.h>
#include <dm/device_compat.h>
#include <dm/read.h>
#include <env.h>
#include <errno.h>
#include <regmap.h>
#include <spi.h>
#include <spi-mem.h>
#include <sysreset.h>
#include <syscon.h>
#include <vsprintf.h>
#include <asm/io.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/iopoll.h>
#include <linux/mtd/spinand.h>
#include <linux/psci.h>
#include <linux/string.h>

#define ZX_WDT_CONFIG			0x04
#define ZX_WDT_LOAD			0x08
#define ZX_WDT_STATUS			0x10
#define ZX_WDT_FEED			0x18
#define ZX_WDT_LOCK			0x1c

#define ZX_WDT_KEY			0x12340000
#define ZX_WDT_CONFIG_VALUE		(ZX_WDT_KEY | 0x1f00)
#define ZX_WDT_FEED_MASK		0x3c
#define ZX_WDT_LOCKED			BIT(0)
#define ZX_WDT_READY			BIT(1)

/*
 * The count clock is the 32768 Hz oscillator divided down.  The device reports
 * "zxwdt[0]: heartbeat 8 sec, clock 2048" from the vendor kernel, i.e. a
 * divider of 16.  The ZWRT patch models 32; if the firmware actually inherited
 * 32, the same reload value takes twice as long, which is why the wait below
 * is longer than the timeout.
 */
#define ZX_WDT_INPUT_RATE		32768
#define ZX_WDT_DIVIDER			16
#define ZX_WDT_RESET_TIMEOUT_S		1
#define ZX_WDT_RESET_TICKS \
	(ZX_WDT_INPUT_RATE / ZX_WDT_DIVIDER * ZX_WDT_RESET_TIMEOUT_S - 1)
#define ZX_WDT_READY_TIMEOUT_US		10000
/*
 * The vendor driver waits 1500 ms for a one second timeout.  The divider
 * inherited from the vendor firmware is not rewritten here, so the count rate
 * may be half the assumed one; stretch the wait instead of reporting a reset
 * that is merely late.
 */
#define ZX_WDT_RESET_WAIT_MS		5000

/* LSP1 clock controller: WDT0 gate bits, from the ZWRT clock driver. */
#define ZX_WDT_CLK_CTRL			0x34
#define ZX_WDT_PCLK_GATE		BIT(0)
#define ZX_WDT_WCLK_GATE		BIT(1)

/**
 * struct zx_wdt_priv - WDT0 state
 *
 * @base:	WDT0 register block (0x14f09000)
 * @clk:	LSP1 clock controller, used for the two WDT0 gates
 * @rst:	TOPCRM register block holding the WDT0 reset route
 * @rst_offset:	reset route register offset inside @rst
 * @rst_mask:	bit enabling the WDT0 reset output
 */
struct zx_wdt_priv {
	void __iomem *base;
	struct regmap *clk;
	struct regmap *rst;
	u32 rst_offset;
	u32 rst_mask;
};

/*
 * Feeding is a read/xor/write of the low bits under the key prefix, so the
 * reload value the hardware keeps internally cannot be reconstructed here.
 */
static void zx_wdt_feed(struct zx_wdt_priv *priv)
{
	u32 value = readl(priv->base + ZX_WDT_FEED);

	writel(ZX_WDT_KEY | (value ^ ZX_WDT_FEED_MASK),
	       priv->base + ZX_WDT_FEED);
}

/*
 * Releasing the lock stops the counter; the vendor driver relies on the same
 * write for its stop and restart paths.
 */
static void zx_wdt_halt(struct zx_wdt_priv *priv)
{
	writel(ZX_WDT_KEY, priv->base + ZX_WDT_LOCK);
	readl(priv->base + ZX_WDT_LOCK);
}

/**
 * zx_wdt_arm() - load a timeout and start counting
 *
 * @dev:	WDT0 device
 * @ticks:	reload value in 1/1024 s ticks
 * Return: 0 if the counter reports ready, -ENOSYS if the count clock is not
 * running (its gate is then closed by the vendor firmware).
 */
static int zx_wdt_arm(struct udevice *dev, u32 ticks)
{
	struct zx_wdt_priv *priv = dev_get_priv(dev);
	u32 status = 0;
	int ret;

	zx_wdt_halt(priv);
	writel(ZX_WDT_CONFIG_VALUE, priv->base + ZX_WDT_CONFIG);
	writel(ZX_WDT_KEY | ticks, priv->base + ZX_WDT_LOAD);
	zx_wdt_feed(priv);

	ret = readl_poll_timeout(priv->base + ZX_WDT_STATUS, status,
				 status & ZX_WDT_READY,
				 ZX_WDT_READY_TIMEOUT_US);
	if (ret) {
		zx_wdt_halt(priv);
		dev_err(dev, "watchdog never became ready (status %#x)\n",
			status);
		return -ENOSYS;
	}

	writel(ZX_WDT_KEY | ZX_WDT_LOCKED, priv->base + ZX_WDT_LOCK);

	return 0;
}

/*
 * Put the SPI-NAND die back into its power-on state.
 *
 * The die keeps a few settings across a watchdog reset: the block protection
 * feature register, the continuous-read mode and the OTP mode.  Stock U-Boot
 * resets without ever touching the chip, so the ROM stage always finds a die
 * that has not been talked to since power-up; this stage instead hands it
 * whatever mode the last `mtd` command selected.  A software reset (0xff) is
 * the only command that clears all of them at once.
 *
 * Errors are reported but never abort a reset attempt: a chip that cannot be
 * reached must not keep the SoC running.
 */
static void zx_nand_soft_reset(struct udevice *dev)
{
	struct spi_mem_op op = SPINAND_RESET_1S_0_0_OP;
	struct spi_slave *slave;
	struct udevice *flash;
	int ret;

	ret = uclass_first_device_err(UCLASS_SPI_FLASH, &flash);
	if (ret) {
		printf("ZX279133: no SPI-NAND device to reset (%d)\n", ret);
		return;
	}

	slave = dev_get_parent_priv(flash);
	if (!slave) {
		printf("ZX279133: SPI-NAND device has no SPI slave\n");
		return;
	}

	ret = spi_mem_exec_op(slave, &op);
	if (ret) {
		printf("ZX279133: SPI-NAND soft reset failed (%d)\n", ret);
		return;
	}

	/* tRST is 500 us in the worst case, and the die ignores everything. */
	mdelay(1);

	printf("ZX279133: SPI-NAND soft reset sent\n");
}

/*
 * Reset through the firmware above us, bypassing WDT0 entirely.
 *
 * This separates "the watchdog reset leaves something behind" from "the SoC
 * needs a firmware-level reset": if PSCI brings the board back at 1000 MHz,
 * the fault is in what WDT0 does not reset, not in what this stage touched.
 * psci_sys_reset() does not return unless the call failed.
 */
static int zx_psci_reset(enum sysreset_t type)
{
#if IS_ENABLED(CONFIG_ARM_PSCI_FW)
	printf("ZX279133: reset through PSCI\n");
	psci_sys_reset(type);
	printf("ZX279133: PSCI reset returned without resetting\n");
#else
	printf("ZX279133: PSCI reset unavailable, CONFIG_ARM_PSCI_FW is off\n");
#endif

	return -ENOSYS;
}

enum zx_reset_method {
	ZX_RESET_WDT,
	ZX_RESET_NAND,
	ZX_RESET_PSCI,
};

static const char *const zx_reset_method_names[] = {
	[ZX_RESET_WDT] = "wdt",
	[ZX_RESET_NAND] = "nand",
	[ZX_RESET_PSCI] = "psci",
};

/*
 * reset_method picks the reset path at runtime so that a single build can run
 * the whole experiment matrix:
 *
 *   wdt   (default) the vendor path: WDT0 expires and resets the SoC
 *   nand  the same, after putting the SPI-NAND die back to power-on state
 *   psci  ask the firmware above us, never arming WDT0
 *
 * Nothing here changes the default, so a board without the variable set keeps
 * behaving exactly as before.
 */
static enum zx_reset_method zx_reset_method(void)
{
	const char *name = env_get("reset_method");
	unsigned int i;

	if (!name)
		return ZX_RESET_WDT;

	for (i = 0; i < ARRAY_SIZE(zx_reset_method_names); i++)
		if (!strcmp(name, zx_reset_method_names[i]))
			return i;

	printf("ZX279133: unknown reset_method \"%s\", using wdt\n", name);

	return ZX_RESET_WDT;
}

static int zx_wdt_request(struct udevice *dev, enum sysreset_t type)
{
	enum zx_reset_method method;
	int ret;

	/*
	 * `reset` asks for a cold reset and reset_cpu() for a warm one; a
	 * watchdog reset resets the whole SoC either way.  A true cold reset
	 * would have to involve the PMIC, which this stage does not talk to.
	 */
	if (type != SYSRESET_COLD && type != SYSRESET_WARM)
		return -EPROTONOSUPPORT;

	method = zx_reset_method();

	if (method == ZX_RESET_PSCI)
		return zx_psci_reset(type);

	printf("ZX279133: reset through WDT0 (%s)\n",
	       zx_reset_method_names[method]);

	if (method == ZX_RESET_NAND)
		zx_nand_soft_reset(dev);

	ret = zx_wdt_arm(dev, ZX_WDT_RESET_TICKS);
	if (ret)
		return ret;

	mdelay(ZX_WDT_RESET_WAIT_MS);

	dev_err(dev, "watchdog reached zero without resetting the SoC\n");

	return -ENOSYS;
}

static int zx_wdt_get_status(struct udevice *dev, char *buf, int size)
{
	snprintf(buf, size, "ZX279133 WDT0");

	return 0;
}

static int zx_wdt_probe(struct udevice *dev)
{
	struct zx_wdt_priv *priv = dev_get_priv(dev);
	u32 value;
	int ret;

	priv->base = dev_read_addr_ptr(dev);
	if (!priv->base)
		return -EINVAL;

	priv->clk = syscon_regmap_lookup_by_phandle(dev, "zte,lsp1-clock");
	if (IS_ERR(priv->clk)) {
		dev_err(dev, "missing zte,lsp1-clock\n");
		return -ENOENT;
	}

	ret = regmap_update_bits(priv->clk, ZX_WDT_CLK_CTRL,
				 ZX_WDT_PCLK_GATE | ZX_WDT_WCLK_GATE,
				 ZX_WDT_PCLK_GATE | ZX_WDT_WCLK_GATE);
	if (ret) {
		dev_err(dev, "cannot open the WDT0 clock gates (%d)\n", ret);
		return ret;
	}

	priv->rst = syscon_regmap_lookup_by_phandle(dev,
						    "zte,reset-controller");
	if (IS_ERR(priv->rst)) {
		dev_err(dev, "missing zte,reset-controller\n");
		return -ENOENT;
	}

	ret = dev_read_u32(dev, "zte,reset-offset", &priv->rst_offset);
	if (ret) {
		dev_err(dev, "missing zte,reset-offset\n");
		return -EINVAL;
	}

	ret = dev_read_u32(dev, "zte,reset-mask", &priv->rst_mask);
	if (ret || !priv->rst_mask) {
		dev_err(dev, "missing or empty zte,reset-mask\n");
		return -EINVAL;
	}

	ret = regmap_update_bits(priv->rst, priv->rst_offset, priv->rst_mask,
				 priv->rst_mask);
	if (ret) {
		dev_err(dev, "cannot enable the reset route (%d)\n", ret);
		return ret;
	}

	ret = regmap_read(priv->rst, priv->rst_offset, &value);
	if (ret) {
		dev_err(dev, "cannot read the reset route (%d)\n", ret);
		return ret;
	}
	if ((value & priv->rst_mask) != priv->rst_mask) {
		dev_err(dev, "reset route did not latch (%#x)\n", value);
		return -EIO;
	}

	zx_wdt_halt(priv);

	/*
	 * dev_info() is compiled out at CONFIG_LOGLEVEL=6: include/dm/device_compat.h
	 * compares the level against the config, so 6 < 6 is false and the call
	 * disappears.  This line is the only evidence that the reset route was
	 * found, so print it unconditionally, in the same "ZX279133:" style as the
	 * board hooks in board/zte/sk-d840n/sk-d840n.c.
	 */
	printf("ZX279133: reset route %#x:%#x, %d s\n", priv->rst_offset,
	       priv->rst_mask, ZX_WDT_RESET_TIMEOUT_S);

	return 0;
}

static struct sysreset_ops zx_wdt_ops = {
	.request = zx_wdt_request,
	.get_status = zx_wdt_get_status,
};

static const struct udevice_id zx_wdt_ids[] = {
	{ .compatible = "zte,zx279133-watchdog" },
	{ /* sentinel */ }
};

U_BOOT_DRIVER(zx279133_sysreset) = {
	.name = "zx279133_sysreset",
	.id = UCLASS_SYSRESET,
	.of_match = zx_wdt_ids,
	.probe = zx_wdt_probe,
	.priv_auto = sizeof(struct zx_wdt_priv),
	.ops = &zx_wdt_ops,
};
