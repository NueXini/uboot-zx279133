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

#include <clk.h>
#include <command.h>
#include <dm.h>
#include <dm/device_compat.h>
#include <dm/ofnode.h>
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
#include <linux/libfdt.h>
#include <linux/mtd/spinand.h>
#include <linux/psci.h>
#include <linux/string.h>

/* drivers/mtd/nand/spi/core.c, selected by CONFIG_MTD_SPI_NAND. */
extern U_BOOT_DRIVER(spinand);

/* drivers/clk/clk_zx279133.c, the provider behind the SFC "pclk"/"wclk". */
extern U_BOOT_DRIVER(zx279133_sfc_clk);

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

/*
 * The run 8 bisection.
 *
 * Runs 5 to 7 agree on the symptom and on nothing else: once this stage has
 * talked to the SPI-NAND, the next reset comes back at 880 MHz, and it does so
 * through WDT0, through a 0xff die reset and through PSCI SYSTEM_RESET alike,
 * while a cold boot or a reset without `mtd list` comes back at 1000 MHz.
 * What is left to find is which step leaves the state BL1 trips over, so these
 * subcommands perform one step at a time and never call the spinand probe:
 *
 *   zx sfc clk on              the two gate writes and the wire clock divider
 *   zx sfc bus                 everything zx_sfc_probe() does, no die traffic
 *   zx nand readid             one 0x9f, nothing else
 *   zx nand page <n>           one 0x13 and one cache read, nothing else
 *   zx sfc save|diff|restore   the three register windows of session D
 *
 * The windows are reached through the clock provider's syscons and the SFC
 * node's base address, so a snapshot can be taken before anything has probed
 * the controller.  `restore` writes back only the registers that differ from
 * the snapshot and never writes the SFC window: its trigger and FIFO registers
 * are write-sensitive.
 */
#define ZX_LSP0_DWORDS		64	/* 0x10d00000 .. 0x10d000ff */
#define ZX_SFC_DWORDS		256	/* 0x10d0f000 .. 0x10d0f3ff */
#define ZX_TOPCRM_DWORDS	128	/* 0x10e10000 .. 0x10e101ff */
#define ZX_SNAPSHOT_DWORDS \
	(ZX_LSP0_DWORDS + ZX_SFC_DWORDS + ZX_TOPCRM_DWORDS)
#define ZX_SFC_WIRE_HZ		50000000
#define ZX_SFC_REG_CTRL		0x04
#define ZX_SFC_REG_STATUS	0x2c
#define ZX_LSP0_SFC_CTRL	0x2c
#define ZX_NAND_PAGE_MAX	4096
#define ZX_SFC_CTRL_START	BIT(0)

struct zx_window {
	const char *name;
	struct regmap *map;	/* syscon windows */
	void __iomem *base;	/* the SFC window */
	u32 dwords;
	bool writable;
};

static struct zx_window zx_windows[3];
static u32 zx_snapshot[ZX_SNAPSHOT_DWORDS];
static bool zx_snapshot_valid;

static int zx_sfc_clk_dev(struct udevice **devp)
{
	return uclass_get_device_by_driver(UCLASS_CLK,
					   DM_DRIVER_GET(zx279133_sfc_clk), devp);
}

static int zx_sfc_bus(struct udevice **busp)
{
	int ret;

	ret = uclass_get_device_by_seq(UCLASS_SPI, 0, busp);
	if (ret)
		ret = uclass_first_device_err(UCLASS_SPI, busp);
	if (ret)
		printf("ZX279133: no SPI bus (%d)\n", ret);

	return ret;
}

static void __iomem *zx_sfc_base(void)
{
	ofnode node = ofnode_by_compatible(ofnode_null(), "zte,zx279133-sfc");
	fdt_addr_t addr;

	if (!ofnode_valid(node))
		return NULL;

	addr = ofnode_get_addr(node);
	if (addr == FDT_ADDR_T_NONE)
		return NULL;

	return (void __iomem *)(ulong)addr;
}

/* After every hand-driven transfer: the controller has to be idle again. */
static void zx_sfc_report_ctrl(void)
{
	void __iomem *base = zx_sfc_base();
	u32 ctrl, status;

	if (!base)
		return;

	ctrl = readl(base + ZX_SFC_REG_CTRL);
	status = readl(base + ZX_SFC_REG_STATUS);
	printf("ZX279133: SFC CTRL %#08x (%s), status %#08x\n", ctrl,
	       (ctrl & ZX_SFC_CTRL_START) ? "busy" : "idle", status);
}

static int zx_windows_setup(void)
{
	struct udevice *clkdev;
	unsigned int i;
	int ret;

	ret = zx_sfc_clk_dev(&clkdev);
	if (ret) {
		printf("ZX279133: no SFC clock provider (%d)\n", ret);
		return ret;
	}

	zx_windows[0].name = "lsp0";
	zx_windows[0].map = syscon_regmap_lookup_by_phandle(clkdev, "zte,lsp0");
	zx_windows[0].dwords = ZX_LSP0_DWORDS;
	zx_windows[0].writable = true;

	zx_windows[1].name = "sfc";
	zx_windows[1].base = zx_sfc_base();
	zx_windows[1].dwords = ZX_SFC_DWORDS;
	zx_windows[1].writable = false;

	zx_windows[2].name = "topcrm";
	zx_windows[2].map = syscon_regmap_lookup_by_phandle(clkdev,
							    "zte,topcrm");
	zx_windows[2].dwords = ZX_TOPCRM_DWORDS;
	zx_windows[2].writable = true;

	if (IS_ERR(zx_windows[0].map) || IS_ERR(zx_windows[2].map) ||
	    !zx_windows[1].base) {
		printf("ZX279133: cannot reach the register windows\n");
		return -ENOENT;
	}

	/*
	 * A syscon regmap rejects every offset outside its DT range by returning
	 * -ERANGE, which is easy to miss because it carries no message of its
	 * own.  Run 8's `zx sfc save` printed nothing at all and left the
	 * snapshot invalid for exactly that reason: the topcrm node covered
	 * 0x60 bytes while this command walks 0x200.  Clamp to what the DT
	 * actually maps, and say so, instead of dying 344 dwords in.
	 */
	for (i = 0; i < ARRAY_SIZE(zx_windows); i++) {
		struct zx_window *w = &zx_windows[i];
		unsigned int mapped;

		if (!w->map)
			continue;

		mapped = w->map->ranges[0].size / sizeof(u32);
		if (mapped >= w->dwords)
			continue;

		printf("ZX279133: %s window is %u dwords in the DT, expected %u\n",
		       w->name, mapped, w->dwords);
		w->dwords = mapped;
	}

	return 0;
}

static int zx_window_read(const struct zx_window *w, u32 off, u32 *val)
{
	int ret;

	if (w->map) {
		ret = regmap_read(w->map, off, val);
	} else {
		*val = readl(w->base + off);
		ret = 0;
	}

	if (ret)
		printf("ZX279133: %s+%#04x unreadable (%d)\n", w->name, off, ret);

	return ret;
}

static int zx_window_write(const struct zx_window *w, u32 off, u32 val)
{
	if (!w->writable) {
		printf("ZX279133: %s+%#04x is write-sensitive, not touched\n",
		       w->name, off);
		return -EPERM;
	}

	return regmap_write(w->map, off, val);
}

static int zx_windows_dump(void)
{
	unsigned int i, d;
	u32 val;
	int ret;

	for (i = 0; i < ARRAY_SIZE(zx_windows); i++) {
		const struct zx_window *w = &zx_windows[i];

		for (d = 0; d < w->dwords; d++) {
			ret = zx_window_read(w, d * 4, &val);
			if (ret)
				return ret;

			if (!(d % 4))
				printf("ZX279133: %s+%04x:", w->name, d * 4);
			printf(" %08x", val);
			if ((d % 4) == 3)
				printf("\n");
		}

		if (w->dwords % 4)
			printf("\n");
	}

	return 0;
}

static int zx_windows_save(void)
{
	unsigned int i, d, n = 0;
	u32 val;
	int ret;

	for (i = 0; i < ARRAY_SIZE(zx_windows); i++) {
		const struct zx_window *w = &zx_windows[i];

		for (d = 0; d < w->dwords; d++) {
			ret = zx_window_read(w, d * 4, &val);
			if (ret) {
				printf("ZX279133: snapshot aborted after %u dwords\n",
				       n);
				return ret;
			}
			zx_snapshot[n++] = val;
		}
	}

	zx_snapshot_valid = true;
	printf("ZX279133: snapshot saved, %u dwords\n", n);

	return 0;
}

static int zx_windows_diff(void)
{
	unsigned int i, d, n = 0, changed = 0;
	u32 val;
	int ret;

	if (!zx_snapshot_valid) {
		printf("ZX279133: nothing saved, run `zx sfc save` first\n");
		return -EINVAL;
	}

	for (i = 0; i < ARRAY_SIZE(zx_windows); i++) {
		const struct zx_window *w = &zx_windows[i];

		for (d = 0; d < w->dwords; d++, n++) {
			ret = zx_window_read(w, d * 4, &val);
			if (ret)
				return ret;
			if (val == zx_snapshot[n])
				continue;

			printf("ZX279133: %s+%#04x: saved %08x, now %08x\n",
			       w->name, d * 4, zx_snapshot[n], val);
			changed++;
		}
	}

	printf("ZX279133: %u of %u dwords differ from the snapshot\n",
	       changed, n);

	return 0;
}

static int zx_windows_restore(void)
{
	unsigned int i, d, n = 0, written = 0, skipped = 0;
	u32 val, now;
	int ret;

	if (!zx_snapshot_valid) {
		printf("ZX279133: nothing saved, run `zx sfc save` first\n");
		return -EINVAL;
	}

	for (i = 0; i < ARRAY_SIZE(zx_windows); i++) {
		const struct zx_window *w = &zx_windows[i];

		for (d = 0; d < w->dwords; d++, n++) {
			ret = zx_window_read(w, d * 4, &val);
			if (ret)
				return ret;
			if (val == zx_snapshot[n])
				continue;

			ret = zx_window_write(w, d * 4, zx_snapshot[n]);
			if (ret) {
				skipped++;
				continue;
			}

			ret = zx_window_read(w, d * 4, &now);
			if (ret)
				return ret;

			printf("ZX279133: %s+%#04x: %08x -> %08x (read back %08x)\n",
			       w->name, d * 4, val, zx_snapshot[n], now);
			written++;
		}
	}

	printf("ZX279133: restore wrote %u registers, skipped %u\n",
	       written, skipped);

	return 0;
}

/* Rung A: what zx_sfc_probe() does to the clocks, and nothing else. */
static int zx_sfc_clocks_on(void)
{
	struct udevice *clkdev;
	struct regmap *lsp;
	struct clk pclk = { 0 };
	struct clk wclk = { 0 };
	ofnode node;
	u32 hz = ZX_SFC_WIRE_HZ;
	u32 value;
	ulong rate;
	int ret;

	ret = zx_sfc_clk_dev(&clkdev);
	if (ret) {
		printf("ZX279133: no SFC clock provider (%d)\n", ret);
		return ret;
	}

	node = ofnode_by_compatible(ofnode_null(), "zte,zx279133-sfc");
	if (ofnode_valid(node))
		ofnode_read_u32(node, "spi-max-frequency", &hz);

	pclk.dev = clkdev;
	pclk.id = 0;
	wclk.dev = clkdev;
	wclk.id = 1;

	ret = clk_enable(&pclk);
	if (ret) {
		printf("ZX279133: pclk gate failed (%d)\n", ret);
		return ret;
	}

	ret = clk_enable(&wclk);
	if (ret) {
		printf("ZX279133: wclk gate failed (%d)\n", ret);
		return ret;
	}

	rate = clk_set_rate(&wclk, hz);
	if (IS_ERR_VALUE(rate)) {
		printf("ZX279133: wire clock divider failed (%ld)\n",
		       (long)rate);
		return (long)rate;
	}

	printf("ZX279133: SFC gates open, wire clock %lu Hz\n", rate);

	/* Gates, divider, controller reset and chip select all live here. */
	lsp = syscon_regmap_lookup_by_phandle(clkdev, "zte,lsp0");
	if (!IS_ERR(lsp) && !regmap_read(lsp, ZX_LSP0_SFC_CTRL, &value))
		printf("ZX279133: lsp0+%#04x = %#08x\n", ZX_LSP0_SFC_CTRL,
		       value);

	return 0;
}

/* Rung A2: the whole controller probe, still without any die traffic. */
static int zx_sfc_bus_probe(void)
{
	struct udevice *bus;
	int ret;

	ret = zx_sfc_bus(&bus);
	if (ret)
		return ret;

	printf("ZX279133: SFC bus probed, no die traffic\n");

	return 0;
}

/*
 * spi_mem_exec_op() claims the bus through the child device, which needs the
 * parent priv spi_child_pre_probe() would have filled in.  Fill it in by hand
 * so the die can be talked to without probing the spinand driver: that probe
 * is exactly the step these experiments are meant to leave out.
 */
/*
 * Raw die access is off until the operator asks for it.  Every 'zx nand' op is
 * die traffic, and the whole point of the ladder is to add one step at a time,
 * so a stray command must never talk to the chip by accident.  The flag lives in
 * .data, not in the environment, because the environment is not kept across a
 * reset and the next session must start from the same state.
 */
static bool zx_nand_raw;

static int zx_nand_slave(struct spi_slave *fake)
{
	struct dm_spi_slave_plat *plat;
	struct spi_slave *real;
	struct udevice *bus, *child;
	int ret;

	ret = zx_sfc_bus(&bus);
	if (ret)
		return ret;

	ret = device_first_child_err(bus, &child);
	if (ret) {
		printf("ZX279133: no SPI-NAND child on the bus (%d)\n", ret);
		return ret;
	}

	plat = dev_get_parent_plat(child);
	real = dev_get_parent_priv(child);
	if (!plat || !real) {
		printf("ZX279133: SPI-NAND child has no parent data\n");
		return -ENOENT;
	}

	/* The controller only drives chip select 0. */
	if (spi_chip_select(child) != 0) {
		printf("ZX279133: SPI-NAND child is not on chip select 0\n");
		return -EINVAL;
	}

	real->dev = child;
	real->max_hz = plat->max_hz;
	real->mode = plat->mode;
	real->wordlen = plat->wordlen;

	memset(fake, 0, sizeof(*fake));
	fake->dev = child;

	printf("ZX279133: SFC bus probed, raw access at %u Hz\n",
	       plat->max_hz);

	return 0;
}

static int zx_nand_get_feature(struct spi_slave *slave, u8 reg, u8 *val)
{
	struct spi_mem_op op = SPINAND_GET_FEATURE_1S_1S_1S_OP(reg, val);

	return spi_mem_exec_op(slave, &op);
}

static int zx_nand_set_feature(struct spi_slave *slave, u8 reg, u8 val)
{
	struct spi_mem_op op = SPINAND_SET_FEATURE_1S_1S_1S_OP(reg, &val);

	return spi_mem_exec_op(slave, &op);
}

static int zx_nand_poll_status(struct spi_slave *slave, const char *what)
{
	unsigned int i;
	u8 status = 0;
	int ret;

	for (i = 0; i < 100; i++) {
		ret = zx_nand_get_feature(slave, REG_STATUS, &status);
		if (ret) {
			printf("ZX279133: %s status read failed (%d)\n",
			       what, ret);
			return ret;
		}

		if (!(status & STATUS_BUSY)) {
			printf("ZX279133: %s done, status 0x%02x\n", what,
			       status);
			return 0;
		}

		mdelay(1);
	}

	printf("ZX279133: %s still busy, status 0x%02x\n", what, status);

	return -ETIMEDOUT;
}

static int zx_nand_op_reset(struct spi_slave *slave)
{
	struct spi_mem_op op = SPINAND_RESET_1S_0_0_OP;
	int ret;

	ret = spi_mem_exec_op(slave, &op);
	if (ret) {
		printf("ZX279133: 0xff failed (%d)\n", ret);
		return ret;
	}

	/* tRST is 500 us in the worst case, and the die ignores everything. */
	mdelay(1);

	return zx_nand_poll_status(slave, "0xff");
}

static int zx_nand_op_readid(struct spi_slave *slave, int mode)
{
	u8 id[SPINAND_MAX_ID_LEN];
	unsigned int i;
	int ret = 0;
	int m;

	if (mode > 2) {
		printf("ZX279133: readid mode %d does not exist\n", mode);
		return -EINVAL;
	}

	for (m = 0; m < 3; m++) {
		if (mode >= 0 && mode != m)
			continue;

		memset(id, 0, sizeof(id));

		if (m == 0) {
			struct spi_mem_op op = SPINAND_READID_1S_1S_1S_OP(
				0, 0, id, SPINAND_MAX_ID_LEN);

			ret = spi_mem_exec_op(slave, &op);
		} else if (m == 1) {
			struct spi_mem_op op = SPINAND_READID_1S_1S_1S_OP(
				1, 0, id, SPINAND_MAX_ID_LEN);

			ret = spi_mem_exec_op(slave, &op);
		} else {
			struct spi_mem_op op = SPINAND_READID_1S_1S_1S_OP(
				0, 1, id, SPINAND_MAX_ID_LEN);

			ret = spi_mem_exec_op(slave, &op);
		}

		if (ret) {
			printf("ZX279133: 0x9f mode %d failed (%d)\n", m, ret);
			return ret;
		}

		printf("ZX279133: 0x9f mode %d:", m);
		for (i = 0; i < SPINAND_MAX_ID_LEN; i++)
			printf(" %02x", id[i]);
		printf("\n");
	}

	return 0;
}

static int zx_nand_op_feat(struct spi_slave *slave, int reg)
{
	static const u8 regs[] = { REG_BLOCK_LOCK, REG_CFG, REG_STATUS };
	unsigned int i;
	u8 val;
	int ret;

	if (reg > 0xff) {
		printf("ZX279133: feature register %#x does not exist\n", reg);
		return -EINVAL;
	}

	if (reg >= 0) {
		ret = zx_nand_get_feature(slave, reg, &val);
		if (ret) {
			printf("ZX279133: 0x0f %#x failed (%d)\n", reg, ret);
			return ret;
		}

		printf("ZX279133: feature %#x = 0x%02x\n", reg, val);

		return 0;
	}

	for (i = 0; i < ARRAY_SIZE(regs); i++) {
		ret = zx_nand_get_feature(slave, regs[i], &val);
		if (ret) {
			printf("ZX279133: 0x0f %#x failed (%d)\n", regs[i],
			       ret);
			return ret;
		}

		printf("ZX279133: feature %#x = 0x%02x\n", regs[i], val);
	}

	return 0;
}

static int zx_nand_op_setfeat(struct spi_slave *slave, u8 reg, u8 val)
{
	u8 now;
	int ret;

	ret = zx_nand_set_feature(slave, reg, val);
	if (ret) {
		printf("ZX279133: 0x1f %#x failed (%d)\n", reg, ret);
		return ret;
	}

	ret = zx_nand_get_feature(slave, reg, &now);
	if (ret) {
		printf("ZX279133: 0x0f %#x failed (%d)\n", reg, ret);
		return ret;
	}

	printf("ZX279133: feature %#x = 0x%02x (wrote 0x%02x)\n", reg, now,
	       val);

	return 0;
}

static int zx_nand_op_page(struct spi_slave *slave, u32 page, u32 len)
{
	static u8 buf[ZX_NAND_PAGE_MAX];
	struct spi_mem_op op = SPINAND_PAGE_READ_1S_1S_0_OP(page);
	unsigned int i;
	int ret;

	if (!len)
		len = 2048;
	if (len > ZX_NAND_PAGE_MAX)
		len = ZX_NAND_PAGE_MAX;

	ret = spi_mem_exec_op(slave, &op);
	if (ret) {
		printf("ZX279133: 0x13 page %u failed (%d)\n", page, ret);
		return ret;
	}

	ret = zx_nand_poll_status(slave, "0x13");
	if (ret)
		return ret;

	{
		struct spi_mem_op rd = SPINAND_PAGE_READ_FROM_CACHE_1S_1S_1S_OP(
			0, 1, buf, len, 0);

		ret = spi_mem_exec_op(slave, &rd);
	}

	if (ret) {
		printf("ZX279133: 0x03 cache read failed (%d)\n", ret);
		return ret;
	}

	printf("ZX279133: page %u, %u bytes:", page, len);
	for (i = 0; i < 32 && i < len; i++)
		printf(" %02x", buf[i]);
	printf("\n");

	return 0;
}

/* Decimal by default, 0x or any a-f digit taken as hexadecimal. */
static u32 zx_arg_u32(const char *s)
{
	if (strchr(s, 'x') || strchr(s, 'X') || strpbrk(s, "abcdefABCDEF"))
		return hextoul(s, NULL);

	return dectoul(s, NULL);
}

static int do_zx_nand(struct cmd_tbl *cmdtp, int flag, int argc,
		      char *const argv[])
{
	const char *what = argc > 1 ? argv[1] : "";
	struct spi_slave slave;
	int ret;

	if (!strcmp(what, "raw")) {
		if (argc > 2) {
			if (!strcmp(argv[2], "on"))
				zx_nand_raw = true;
			else if (!strcmp(argv[2], "off"))
				zx_nand_raw = false;
			else
				return CMD_RET_USAGE;
		}

		printf("ZX279133: raw NAND access %s\n",
		       zx_nand_raw ? "on" : "off");

		return CMD_RET_SUCCESS;
	}

	if (strcmp(what, "reset") && strcmp(what, "readid") &&
	    strcmp(what, "feat") && strcmp(what, "setfeat") &&
	    strcmp(what, "page"))
		return CMD_RET_USAGE;

	if (!zx_nand_raw) {
		printf("ZX279133: raw NAND access is off, run 'zx nand raw on' first\n");
		return CMD_RET_FAILURE;
	}

	if (!strcmp(what, "setfeat") && argc < 4)
		return CMD_RET_USAGE;
	if (!strcmp(what, "page") && argc < 3)
		return CMD_RET_USAGE;
	if (!strcmp(what, "setfeat") &&
	    (zx_arg_u32(argv[2]) > 0xff || zx_arg_u32(argv[3]) > 0xff)) {
		printf("ZX279133: feature register and value must fit one byte\n");
		return CMD_RET_USAGE;
	}

	ret = zx_nand_slave(&slave);
	if (ret)
		return CMD_RET_FAILURE;

	if (!strcmp(what, "reset")) {
		ret = zx_nand_op_reset(&slave);
	} else if (!strcmp(what, "readid")) {
		ret = zx_nand_op_readid(&slave,
					argc > 2 ? (int)zx_arg_u32(argv[2]) : -1);
	} else if (!strcmp(what, "feat")) {
		ret = zx_nand_op_feat(&slave,
				      argc > 2 ? (int)zx_arg_u32(argv[2]) : -1);
	} else if (!strcmp(what, "setfeat")) {
		ret = zx_nand_op_setfeat(&slave, (u8)zx_arg_u32(argv[2]),
					 (u8)zx_arg_u32(argv[3]));
	} else {
		ret = zx_nand_op_page(&slave, zx_arg_u32(argv[2]),
				      argc > 3 ? zx_arg_u32(argv[3]) : 0);
	}

	zx_sfc_report_ctrl();

	return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
}

static int do_zx_sfc(struct cmd_tbl *cmdtp, int flag, int argc,
		     char *const argv[])
{
	const char *what = argc > 1 ? argv[1] : "";
	int ret;

	if (!strcmp(what, "clk")) {
		if (argc < 3 || strcmp(argv[2], "on"))
			return CMD_RET_USAGE;

		return zx_sfc_clocks_on() ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
	}

	if (!strcmp(what, "bus"))
		return zx_sfc_bus_probe() ? CMD_RET_FAILURE : CMD_RET_SUCCESS;

	if (strcmp(what, "dump") && strcmp(what, "save") &&
	    strcmp(what, "diff") && strcmp(what, "restore"))
		return CMD_RET_USAGE;

	ret = zx_windows_setup();
	if (ret)
		return CMD_RET_FAILURE;

	if (!strcmp(what, "dump"))
		ret = zx_windows_dump();
	else if (!strcmp(what, "save"))
		ret = zx_windows_save();
	else if (!strcmp(what, "diff"))
		ret = zx_windows_diff();
	else
		ret = zx_windows_restore();

	return ret ? CMD_RET_FAILURE : CMD_RET_SUCCESS;
}

U_BOOT_LONGHELP(zx,
	"nandfeat [show|save|restore|reset] - inspect or clean the SPI-NAND die\n"
	"    show     print block lock (0xa0), config (0xb0), status (0xc0)\n"
	"    save     remember the three registers\n"
	"    restore  write the remembered block lock and config back\n"
	"    reset    send a soft reset (0xff) and print the registers again\n"
	"psci - ask the monitor above us without resetting anything\n"
	"    prints SMCCC_VERSION, PSCI_VERSION and both reset feature bits\n"
	"sfc <clk on|bus|dump|save|diff|restore> - one SFC step at a time\n"
	"    clk on   only the two clock gate writes and the wire divider\n"
	"    bus      everything zx_sfc_probe() does, no die traffic\n"
	"    dump     print the lsp0, sfc and topcrm windows\n"
	"    save     snapshot the three windows, before anything has run\n"
	"    diff     print the registers that differ from the snapshot\n"
	"    restore  write the snapshot back, never the sfc window\n"
	"nand <raw|reset|readid|feat|setfeat|page> - raw die commands, no probe\n"
	"    raw on|off        arm raw access, off again after every reset\n"
	"    reset             0xff\n"
	"    readid [mode]     0x9f, mode 0..2, default all three\n"
	"    feat [reg]        0x0f, default 0xa0, 0xb0 and 0xc0\n"
	"    setfeat reg val   0x1f\n"
	"    page n [len]      0x13 then 0x03, len defaults to 2048\n"
	"    every op probes the SFC bus first, which is rung A and A2 by itself\n");

U_BOOT_CMD_WITH_SUBCMDS(zx, "ZX279133 board commands", zx_help_text,
			U_BOOT_SUBCMD_MKENT(nandfeat, 2, 0, do_zx_nandfeat),
			U_BOOT_SUBCMD_MKENT(psci, 1, 0, do_zx_psci),
			U_BOOT_SUBCMD_MKENT(sfc, 3, 0, do_zx_sfc),
			U_BOOT_SUBCMD_MKENT(nand, 4, 0, do_zx_nand));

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
