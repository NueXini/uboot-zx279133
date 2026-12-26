// SPDX-License-Identifier: GPL-2.0+
/* Read the ZWRT SK-D840N kernel slot without modifying vendor metadata. */
#include <command.h>
#include <mapmem.h>
#include <mtd.h>
#include <linux/err.h>
#include <stdio.h>
#include "zxboot.h"

#define ZX_LOAD_ADDR 0x84000000UL

static int do_zxboot(struct cmd_tbl *cmdtp, int flag, int argc,
		     char *const argv[])
{
	struct mtd_info *mtd;
	u8 header[ZX_HEADER_SIZE];
	u32 fit_size, total;
	void *image, *fit;
	int ret;

	ret = mtd_probe_devices();
	if (ret)
		return CMD_RET_FAILURE;
	mtd = get_mtd_device_nm("kernel1");
	if (IS_ERR(mtd)) {
		puts("kernel1 partition unavailable\n");
		return CMD_RET_FAILURE;
	}

	ret = zx_read_slot(mtd, header, sizeof(header));
	if (ret)
		goto out;
	ret = zx_check_header(header, mtd->size, &fit_size, &total);
	if (ret)
		goto out;

	image = map_sysmem(ZX_LOAD_ADDR, total);
	fit = (u8 *)image + ZX_HEADER_SIZE;
	ret = zx_read_slot(mtd, image, total);
	if (!ret)
		ret = zx_check_payload(header, fit, fit_size);
	if (!ret)
		ret = zx_check_fit(fit, fit_size);
	unmap_sysmem(image);
out:
	put_mtd_device(mtd);
	if (ret) {
		printf("kernel1 read/validation failed: %d\n", ret);
		return CMD_RET_FAILURE;
	}
	return run_commandf("bootm %lx#conf@133", ZX_LOAD_ADDR + ZX_HEADER_SIZE);
}

U_BOOT_CMD(zxboot, 1, 0, do_zxboot,
	   "boot the validated ZWRT pure-FIT image from kernel1", "");
