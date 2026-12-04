// SPDX-License-Identifier: GPL-2.0+
/*
 * Skyworth SK-D840N (ZTE ZX279133), RAM second stage.
 *
 * The Linux device tree does not come from this file: zxboot boots the FIT
 * configuration conf@133, which carries its own fdt@133 image. So the PSCI
 * policy of this board is not expressed in our DTS. It is expressed as
 *  1. a boot-time report of the exception level we were started at and of the
 *     PSCI version an EL3 monitor below us reports (if any), and
 *  2. a fixup of the FIT device tree that removes every PSCI dependency when no
 *     such monitor exists and this build cannot provide PSCI itself.
 * See doc/sk-d840n-psci-strategy.md for the evidence behind both.
 */
#include <fdt_support.h>
#include <init.h>
#include <asm/global_data.h>
#include <asm/system.h>
#include <linux/kconfig.h>
#include <linux/libfdt.h>
#include <linux/psci.h>
#include <linux/string.h>

DECLARE_GLOBAL_DATA_PTR;

/*
 * All three hooks below are optional in U-Boot and are dropped from the init
 * sequence / boot path when their Kconfig symbol is unset:
 *   board_init()       common/board_r.c,  "#if CONFIG_IS_ENABLED(BOARD_INIT)"
 *   board_late_init()  common/board_r.c,  "#if CONFIG_IS_ENABLED(BOARD_LATE_INIT)"
 *   ft_board_setup()   boot/image-fdt.c,  "if (IS_ENABLED(CONFIG_OF_BOARD_SETUP))"
 * With them unset this file still compiles and links, the board still boots,
 * and the whole PSCI policy silently does nothing -- which is what the first
 * RAM bring-up did: no exception level was reported and the Linux device tree
 * kept a /psci node with no provider behind it. Fail the build instead.
 */
#if !IS_ENABLED(CONFIG_BOARD_INIT)
#error "board_init() would never be called: set CONFIG_BOARD_INIT=y"
#endif
#if !IS_ENABLED(CONFIG_BOARD_LATE_INIT)
#error "board_late_init() would never be called: set CONFIG_BOARD_LATE_INIT=y"
#endif
#if !IS_ENABLED(CONFIG_OF_BOARD_SETUP)
#error "ft_board_setup() would never be called: set CONFIG_OF_BOARD_SETUP=y"
#endif

/* Set once in board_late_init(): no monitor below us, or it has no PSCI. */
static bool zx_psci_unusable;

/* smc.S: PSCI_VERSION over SMC, arm64 only. */
unsigned long zx_smc_version(unsigned long fn);

int board_init(void)
{
	gd->bd->bi_boot_params = CFG_SYS_SDRAM_BASE + 0x100;
	return 0;
}

int board_late_init(void)
{
	unsigned int el = current_el();
	unsigned long version;

	printf("ZX279133: started at EL%u\n", el);

	if (el >= 3) {
		/*
		 * We are the highest exception level, so no firmware below us can
		 * answer PSCI calls. The stock firmware was itself the EL3 PSCI
		 * provider: its own banner prints "el=3", and the stock kernel
		 * logs "PSCIv1.0 detected in firmware". That is exactly the stage
		 * this build replaces.
		 */
		zx_psci_unusable = !IS_ENABLED(CONFIG_ARMV8_PSCI);
		printf("ZX279133: no EL3 monitor below%s\n",
		       zx_psci_unusable ? ", Linux gets one CPU" : "");
		return 0;
	}

	/*
	 * A lower EL means something is resident above us, and PSCI_VERSION
	 * answers both questions at once: whether it is reachable and which
	 * revision it implements. The line goes out before the SMC so that a
	 * board with nothing at EL3 shows where it stopped instead of going
	 * silent on a trapped instruction.
	 */
	printf("ZX279133: probing PSCI_VERSION via SMC\n");
	version = zx_smc_version(PSCI_0_2_FN_PSCI_VERSION);

	/* SMCCC NOT_SUPPORTED, or a PSCI 0.1 monitor that has no such call. */
	if (!version || (version & 0xffff0000) == 0xffff0000) {
		zx_psci_unusable = true;
		printf("ZX279133: no PSCI above us, Linux gets one CPU\n");
		return 0;
	}

	/* Reached only when a monitor is still resident, e.g. chain-loaded by it. */
	printf("ZX279133: PSCI v%lu.%lu above us\n",
	       (version >> 16) & 0xffff, version & 0xffff);
	return 0;
}

/*
 * Called by bootm for the Linux device tree, i.e. for the FIT fdt@133 image.
 * Dropping /psci alone is not enough: the vendor tree also wires idle states and
 * per-CPU enable methods to it, and a PSCI client that finds no provider never
 * brings up the secondary core. Node deletions invalidate the offsets of later
 * nodes, so they happen last, from the deepest path outwards.
 */
int ft_board_setup(void *blob, struct bd_info *bd)
{
	const fdt32_t *reg;
	const char *type;
	int cpus, node, len;

	(void)bd;
	if (!zx_psci_unusable)
		return 0;

	cpus = fdt_path_offset(blob, "/cpus");
	if (cpus >= 0) {
		fdt_for_each_subnode(node, blob, cpus) {
			type = fdt_getprop(blob, node, "device_type", NULL);
			if (!type || strcmp(type, "cpu"))
				continue;

			fdt_delprop(blob, node, "cpu-idle-states");
			fdt_delprop(blob, node, "enable-method");

			reg = fdt_getprop(blob, node, "reg", &len);
			if (reg && len >= 8 && fdt32_to_cpu(reg[1]))
				fdt_setprop_string(blob, node, "status",
						   "disabled");
		}
	}

	node = fdt_path_offset(blob, "/cpus/idle-states");
	if (node >= 0)
		fdt_del_node(blob, node);

	node = fdt_path_offset(blob, "/psci");
	if (node >= 0)
		fdt_del_node(blob, node);

	printf("PSCI: stripped /psci from the Linux DT, leaving cpu@0\n");
	return 0;
}
