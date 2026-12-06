/* SPDX-License-Identifier: GPL-2.0+ */
/*
 * SMC calls to the monitor above us, arm64.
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

/*
 * unsigned long zx_smc_call(unsigned long fn, unsigned long a1,
 *			     unsigned long a2, unsigned long a3)
 *
 * The four C arguments arrive in x0-x3, which is exactly the SMCCC argument
 * block, so nothing has to be shuffled.  x4-x7 are zeroed: the PSCI calls used
 * here ignore them, and an SMC32 call carrying garbage there is the kind of
 * thing a vendor monitor may refuse.
 *
 * A separate assembly object cannot tell the C compiler that the monitor may
 * clobber x0-x17, so x8-x17 are saved around the trap; without that, a pointer
 * the caller kept in one of them would silently change under us.  Only x0 is
 * returned, which is all PSCI gives back for the version, feature and reset
 * calls.
 */
ENTRY(zx_smc_call)
	stp	x8, x9, [sp, #-16]!
	stp	x10, x11, [sp, #-16]!
	stp	x12, x13, [sp, #-16]!
	stp	x14, x15, [sp, #-16]!
	stp	x16, x17, [sp, #-16]!
	mov	x4, #0
	mov	x5, #0
	mov	x6, #0
	mov	x7, #0
	smc	#0
	ldp	x16, x17, [sp], #16
	ldp	x14, x15, [sp], #16
	ldp	x12, x13, [sp], #16
	ldp	x10, x11, [sp], #16
	ldp	x8, x9, [sp], #16
	ret
ENDPROC(zx_smc_call)
