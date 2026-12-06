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

#include <command.h>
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
#include <linux/arm-smccc.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/iopoll.h>
#include <linux/mtd/spinand.h>
#include <linux/psci.h>
#include <linux/string.h>

/* drivers/mtd/nand/spi/core.c, selected by CONFIG_MTD_SPI_NAND. */
extern U_BOOT_DRIVER(spinand);

/*
 * board/zte/sk-d840n/smc.S: a bare SMC with the four arguments already in
 * x0-x3.  Used instead of invoke_psci_fn(), which dispatches on a psci_method
 * global that only an "arm,psci" DT node ever sets -- a node this build does
 * not have on purpose.
 */
extern unsigned long zx_smc_call(unsigned long fn, unsigned long a1,
				 unsigned long a2, unsigned long a3);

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
static struct spinand_device *zx_spinand(void)
{
	struct udevice *flash;
	int ret;

	/*
	 * The spinand driver registers an MTD device (driver name "spi_nand"),
	 * not a SPI flash device, so asking for UCLASS_SPI_FLASH can never find
	 * it.  That is what made the run 5 `nand` branch report -96 and fall
	 * back to a plain watchdog reset: the 880 MHz it produced says nothing
	 * about the die.
	 *
	 * Probing here is deliberate.  The registers are only reachable through
	 * this device, and `mtd list` probes it anyway.
	 */
	ret = uclass_get_device_by_driver(UCLASS_MTD, DM_DRIVER_GET(spinand),
					  &flash);
	if (ret) {
		printf("ZX279133: no SPI-NAND device (%d)\n", ret);
		return NULL;
	}

	return dev_get_priv(flash);
}

/* The volatile registers that survive a SoC reset, in read order. */
static const u8 zx_nand_regs[] = { REG_BLOCK_LOCK, REG_CFG, REG_STATUS };

static int zx_nand_read_regs(struct spinand_device *spinand, u8 *regs)
{
	unsigned int i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(zx_nand_regs); i++) {
		ret = spinand_read_reg_op(spinand, zx_nand_regs[i], &regs[i]);
		if (ret)
			return ret;
	}

	return 0;
}

static void zx_nand_print_regs(const char *when, const u8 *regs)
{
	printf("ZX279133: SPI-NAND regs %s: lock 0x%02x cfg 0x%02x status 0x%02x\n",
	       when, regs[0], regs[1], regs[2]);
}

static void zx_nand_soft_reset(void)
{
	struct spi_mem_op op = SPINAND_RESET_1S_0_0_OP;
	struct spinand_device *spinand = zx_spinand();
	u8 regs[ARRAY_SIZE(zx_nand_regs)];
	int ret;

	if (!spinand)
		return;

	ret = spi_mem_exec_op(spinand->slave, &op);
	if (ret) {
		printf("ZX279133: SPI-NAND soft reset failed (%d)\n", ret);
		return;
	}

	/* tRST is 500 us in the worst case, and the die ignores everything. */
	mdelay(1);

	printf("ZX279133: SPI-NAND soft reset sent\n");

	ret = zx_nand_read_regs(spinand, regs);
	if (ret)
		printf("ZX279133: SPI-NAND registers unreadable (%d)\n", ret);
	else
		zx_nand_print_regs("after 0xff", regs);
}

/*
 * `zx nandfeat` is the read-only half of the same experiment: it shows what
 * the die was left in and can put it back without resetting the SoC.  The
 * registers are printed rather than just compared, because the interesting
 * values are the ones no datasheet default predicts, e.g. whether the probe
 * turned the block lock or the OTP bit on.
 */
static u8 zx_nand_saved[ARRAY_SIZE(zx_nand_regs)];
static bool zx_nand_saved_valid;

static int do_zx_nandfeat(struct cmd_tbl *cmdtp, int flag, int argc,
			  char *const argv[])
{
	struct spinand_device *spinand = zx_spinand();
	const char *what = argc > 1 ? argv[1] : "show";
	u8 regs[ARRAY_SIZE(zx_nand_regs)];
	int ret;

	if (!spinand)
		return CMD_RET_FAILURE;

	if (!strcmp(what, "show")) {
		ret = zx_nand_read_regs(spinand, regs);
		if (ret)
			goto fail;
		zx_nand_print_regs("now", regs);
		return CMD_RET_SUCCESS;
	}

	if (!strcmp(what, "save")) {
		ret = zx_nand_read_regs(spinand, zx_nand_saved);
		if (ret)
			goto fail;
		zx_nand_saved_valid = true;
		zx_nand_print_regs("saved", zx_nand_saved);
		return CMD_RET_SUCCESS;
	}

	if (!strcmp(what, "restore")) {
		if (!zx_nand_saved_valid) {
			printf("ZX279133: nothing saved, run `zx nandfeat save` first\n");
			return CMD_RET_FAILURE;
		}

		/* The status register is read-only; lock and config go back. */
		ret = spinand_write_reg_op(spinand, REG_BLOCK_LOCK,
					   zx_nand_saved[0]);
		if (!ret)
			ret = spinand_write_reg_op(spinand, REG_CFG,
						   zx_nand_saved[1]);
		if (ret)
			goto fail;

		ret = zx_nand_read_regs(spinand, regs);
		if (ret)
			goto fail;
		zx_nand_print_regs("restored", regs);
		return CMD_RET_SUCCESS;
	}

	if (!strcmp(what, "reset")) {
		zx_nand_soft_reset();
		return CMD_RET_SUCCESS;
	}

	return CMD_RET_USAGE;

fail:
	printf("ZX279133: SPI-NAND register access failed (%d)\n", ret);
	return CMD_RET_FAILURE;
}

/*
 * Answers are always printed raw next to the decoded PSCI return code: the
 * unexpected ones are the whole point of these experiments, and the name is
 * what makes "0xfffffffffffffff8" readable as DISABLED.
 */
static const char *zx_psci_ret_name(unsigned long ret)
{
	switch ((long)ret) {
	case 0:
		return "SUCCESS";
	case -1:
		return "NOT_SUPPORTED";
	case -2:
		return "INVALID_PARAMS";
	case -3:
		return "DENIED";
	case -4:
		return "ALREADY_ON";
	case -5:
		return "ON_PENDING";
	case -6:
		return "INTERNAL_FAILURE";
	case -7:
		return "NOT_PRESENT";
	case -8:
		return "DISABLED";
	case -9:
		return "INVALID_ADDRESS";
	default:
		return "unknown";
	}
}

static void zx_psci_report(const char *what, unsigned long ret)
{
	printf("ZX279133: %s returned 0x%016lx (%ld, %s)\n", what, ret,
	       (long)ret, zx_psci_ret_name(ret));
}

/*
 * `zx psci` only asks questions, it never resets.  It exists to tell whether
 * the monitor still answers after this stage has talked to the SPI-NAND: run it
 * before and after `mtd list` in the same session and compare.  A monitor that
 * stops answering is a second, independent symptom of whatever `mtd list`
 * leaves behind, and one that costs no reset to observe.
 */
static int do_zx_psci(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	zx_psci_report("SMCCC_VERSION",
		       zx_smc_call(ARM_SMCCC_VERSION, 0, 0, 0));
	zx_psci_report("PSCI_VERSION",
		       zx_smc_call(PSCI_0_2_FN_PSCI_VERSION, 0, 0, 0));
	zx_psci_report("PSCI_FEATURES(SYSTEM_RESET)",
		       zx_smc_call(PSCI_1_0_FN_PSCI_FEATURES,
				   PSCI_0_2_FN_SYSTEM_RESET, 0, 0));
	zx_psci_report("PSCI_FEATURES(SYSTEM_RESET2)",
		       zx_smc_call(PSCI_1_0_FN_PSCI_FEATURES,
				   PSCI_1_1_FN_SYSTEM_RESET2, 0, 0));

	return CMD_RET_SUCCESS;
}

U_BOOT_LONGHELP(zx,
	"nandfeat [show|save|restore|reset] - inspect or clean the SPI-NAND die\n"
	"    show     print block lock (0xa0), config (0xb0), status (0xc0)\n"
	"    save     remember the three registers\n"
	"    restore  write the remembered block lock and config back\n"
	"    reset    send a soft reset (0xff) and print the registers again\n"
	"psci - ask the monitor above us without resetting anything\n"
	"    prints SMCCC_VERSION, PSCI_VERSION and both reset feature bits\n");

U_BOOT_CMD_WITH_SUBCMDS(zx, "ZX279133 board commands", zx_help_text,
			U_BOOT_SUBCMD_MKENT(nandfeat, 2, 0, do_zx_nandfeat),
			U_BOOT_SUBCMD_MKENT(psci, 1, 0, do_zx_psci));

/*
 * Reset through the firmware above us, bypassing WDT0 entirely.
 *
 * This separates "the watchdog reset leaves something behind" from "the SoC
 * needs a firmware-level reset": if PSCI brings the board back at 1000 MHz,
 * the fault is in what WDT0 does not reset, not in what this stage touched.
 *
 * Run 6 lesson: invoke_psci_fn() cannot be used here.  It dispatches on the
 * global psci_method, which only psci_probe() sets from an "arm,psci" DT node,
 * and this build has no such node on purpose.  psci_method then stays 0 while
 * PSCI_METHOD_SMC is 2, so every call returned PSCI_RET_DISABLED (-8) without
 * issuing an SMC at all: five identical -8 lines that said nothing about the
 * monitor.  zx_smc_call() is the same bare SMC the boot-time probe uses, and it
 * depends on neither Kconfig nor the device model.
 *
 * Every raw return value is printed.  A "returned" line is proof that no reset
 * happened, and the board then says which call, if any, the monitor implements.
 */
static int zx_psci_reset(enum sysreset_t type)
{
	printf("ZX279133: reset through PSCI (sysreset type %d)\n", type);

	zx_psci_report("SMCCC_VERSION",
		       zx_smc_call(ARM_SMCCC_VERSION, 0, 0, 0));
	zx_psci_report("PSCI_VERSION",
		       zx_smc_call(PSCI_0_2_FN_PSCI_VERSION, 0, 0, 0));
	zx_psci_report("PSCI_FEATURES(SYSTEM_RESET)",
		       zx_smc_call(PSCI_1_0_FN_PSCI_FEATURES,
				   PSCI_0_2_FN_SYSTEM_RESET, 0, 0));
	zx_psci_report("PSCI_FEATURES(SYSTEM_RESET2)",
		       zx_smc_call(PSCI_1_0_FN_PSCI_FEATURES,
				   PSCI_1_1_FN_SYSTEM_RESET2, 0, 0));

	printf("ZX279133: calling PSCI SYSTEM_RESET\n");
	zx_psci_report("PSCI SYSTEM_RESET",
		       zx_smc_call(PSCI_0_2_FN_SYSTEM_RESET, 0, 0, 0));

	/* reset_type[31] = 0 (architectural), [30:0] = 1 (SYSTEM_COLD_RESET) */
	printf("ZX279133: calling PSCI SYSTEM_RESET2 (cold)\n");
	zx_psci_report("PSCI SYSTEM_RESET2(cold)",
		       zx_smc_call(PSCI_1_1_FN_SYSTEM_RESET2, 1, 0, 0));

	printf("ZX279133: calling PSCI SYSTEM_RESET2 (warm)\n");
	zx_psci_report("PSCI SYSTEM_RESET2(warm)",
		       zx_smc_call(PSCI_1_1_FN_SYSTEM_RESET2, 0, 0, 0));

	printf("ZX279133: PSCI reset unavailable, the monitor answered every call\n");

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
		zx_nand_soft_reset();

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
