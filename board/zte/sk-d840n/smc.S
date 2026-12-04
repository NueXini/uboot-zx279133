/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * PSCI_VERSION over SMC, arm64.
 *
 * Written in assembly rather than inline asm with fixed registers: this build
 * is position independent (-fpic for PIE), where pinning general purpose
 * registers to C variables is not something the compiler guarantees. SMCCC
 * only defines x0-x17 across the call and leaves x18-x30, SP and the SIMD
 * state to the caller, so a bare "smc #0" is enough for PSCI_VERSION.
 */
#include <linux/linkage.h>

	.text
ENTRY(zx_smc_version)
	smc	#0
	ret
ENDPROC(zx_smc_version)
