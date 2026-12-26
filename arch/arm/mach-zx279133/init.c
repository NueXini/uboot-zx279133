// SPDX-License-Identifier: GPL-2.0+
/* Second stage: vendor firmware owns DDR training, PLLs and PSCI. */
#include <cpu_func.h>
#include <fdtdec.h>
#include <init.h>
#include <asm/armv8/mmu.h>
#include <asm/global_data.h>
#include <asm/io.h>
#include <linux/sizes.h>

DECLARE_GLOBAL_DATA_PTR;

/* Only the lower 128 MiB is used by U-Boot; leave vendor DMA/EL3 RAM alone. */
#define ZX279133_UBOOT_RAM_SIZE SZ_128M

static struct mm_region zx279133_mem_map[] = {
	{
		.virt = 0,
		.phys = 0,
		.size = SZ_512M,
		.attrs = PTE_BLOCK_MEMTYPE(MT_DEVICE_NGNRNE) |
			 PTE_BLOCK_NON_SHARE | PTE_BLOCK_PXN | PTE_BLOCK_UXN,
	}, {
		.virt = 0x80000000UL,
		.phys = 0x80000000UL,
		.size = ZX279133_UBOOT_RAM_SIZE,
		.attrs = PTE_BLOCK_MEMTYPE(MT_NORMAL) | PTE_BLOCK_INNER_SHARE,
	}, {
		/*
		 * NPPT BMU (0x88000000) and SE hash (0x89000000) backing
		 * windows, reserved in the DTS and driven as non-cacheable
		 * device memory by drivers/net/zx279133_eth.c.
		 */
		.virt = 0x88000000UL,
		.phys = 0x88000000UL,
		.size = SZ_32M,
		.attrs = PTE_BLOCK_MEMTYPE(MT_DEVICE_NGNRNE) |
			 PTE_BLOCK_NON_SHARE | PTE_BLOCK_PXN | PTE_BLOCK_UXN,
	}, {
		/*
		 * Vendor np_init's NP window (idm_ddr_base 0xb0000000, beyond
		 * this 512 MiB DRAM) folds onto CPU DRAM at 0x90000000. The LAN
		 * driver reads and refills the vendor free ring 0 through that
		 * CPU alias (drivers/net/zx279133_eth.c zx_bp_locate_vendor and
		 * zx_bp_refresh), so map it non-cacheable device memory; the
		 * pages themselves are DRAM the vendor BMU also writes.
		 */
		.virt = 0x90000000UL,
		.phys = 0x90000000UL,
		.size = SZ_16M,
		.attrs = PTE_BLOCK_MEMTYPE(MT_DEVICE_NGNRNE) |
			 PTE_BLOCK_NON_SHARE | PTE_BLOCK_PXN | PTE_BLOCK_UXN,
	}, { }
};

struct mm_region *mem_map = zx279133_mem_map;

int dram_init(void)
{
	/* Do not probe DDR by writing it: the secure monitor is resident. */
	gd->ram_base = CFG_SYS_SDRAM_BASE;
	gd->ram_size = SZ_512M;
	return 0;
}

int dram_init_banksize(void)
{
	gd->bd->bi_dram[0].start = gd->ram_base;
	gd->bd->bi_dram[0].size = gd->ram_size;
	return 0;
}

phys_addr_t board_get_usable_ram_top(phys_size_t total_size)
{
	return CFG_SYS_SDRAM_BASE + ZX279133_UBOOT_RAM_SIZE;
}

int arch_cpu_init(void)
{
	/* Same stop protocol as the ZWRT watchdog driver; no PLL changes. */
	writel(0x12340000, (void __iomem *)0x14f0901c);
	readl((void __iomem *)0x14f0901c);
	icache_enable();
	return 0;
}

void enable_caches(void)
{
	dcache_enable();
}

int print_cpuinfo(void)
{
	puts("CPU:   ZTE ZX279133 (vendor-initialized second stage)\n");
	return 0;
}
