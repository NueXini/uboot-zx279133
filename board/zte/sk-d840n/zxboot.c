// SPDX-License-Identifier: GPL-2.0+
/* Read the ZWRT SK-D840N kernel slot without modifying vendor metadata. */
#include <command.h>
#include <image.h>
#include <mapmem.h>
#include <mtd.h>
#include <asm/unaligned.h>
#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/mtd/mtd.h>
#include <u-boot/crc.h>

#define ZX_HEADER_SIZE 0x1e0
#define ZX_IMAGE_MAX 0x1f80000
#define ZX_LOAD_ADDR 0x84000000UL

static const u8 zx_magic[] = {
	0x99, 0x99, 0x99, 0x99, 0x44, 0x44, 0x44, 0x44,
	0x55, 0x55, 0x55, 0x55, 0xaa, 0xaa, 0xaa, 0xaa
};

/* Each read starts at logical offset zero and skips bad eraseblocks. */
static int zx_read_slot(struct mtd_info *mtd, void *buffer, size_t len)
{
	loff_t off = 0;
	u8 *buf = buffer;
	size_t chunk, done;
	int ret;

	while (len) {
		if (off >= mtd->size)
			return -ENOSPC;
		ret = mtd_block_isbad(mtd, off);
		if (ret < 0)
			return ret;
		if (ret) {
			off += mtd->erasesize;
			continue;
		}
		chunk = min_t(size_t, len, mtd->erasesize);
		if (chunk > mtd->size - off)
			return -ENOSPC;
		ret = mtd_read(mtd, off, chunk, &done, buf);
		if (ret && !mtd_is_bitflip(ret))
			return ret;
		if (done != chunk)
			return -EIO;
		buf += chunk;
		len -= chunk;
		off += chunk;
	}
	return 0;
}

/* The ZWRT recipe embeds each image in the CRC-checked FDT buffer. */
static int zx_check_fit(const void *fit, size_t size)
{
	int images, node, len, ret;

	ret = fit_check_format(fit, size);
	if (ret)
		return ret;

	images = fdt_path_offset(fit, FIT_IMAGES_PATH);
	if (images < 0)
		return -EINVAL;

	fdt_for_each_subnode(node, fit, images) {
		if (fdt_getprop(fit, node, FIT_DATA_POSITION_PROP, NULL) ||
		    fdt_getprop(fit, node, FIT_DATA_OFFSET_PROP, NULL) ||
		    !fdt_getprop(fit, node, FIT_DATA_PROP, &len) || len <= 0) {
			puts("Expected embedded FIT data inside the kernel slot\n");
			return -EINVAL;
		}
	}

	return 0;
}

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
	if (memcmp(header, zx_magic, sizeof(zx_magic)) ||
	    get_unaligned_le32(header + 0x5c) != ZX_HEADER_SIZE ||
	    crc32(0, header + 0x14, 0xfc) !=
	    get_unaligned_le32(header + 0x110)) {
		puts("Invalid ZTE kernel header or header CRC\n");
		ret = -EINVAL;
		goto out;
	}

	fit_size = get_unaligned_le32(header + 0x58);
	total = get_unaligned_le32(header + 0x54);
	/* Reject corrupt lengths before addition/alignment or any large read. */
	if (fit_size < sizeof(struct fdt_header) ||
	    fit_size > ZX_IMAGE_MAX - ZX_HEADER_SIZE ||
	    total != ZX_HEADER_SIZE + ALIGN(fit_size, 16) ||
	    total > ZX_IMAGE_MAX || total > mtd->size ||
	    get_unaligned_le32(header + 0x68) != total ||
	    get_unaligned_le32(header + 0x64) ||
	    get_unaligned_le32(header + 0x6c)) {
		puts("Unsupported kernel slot size/layout (expected pure FIT)\n");
		ret = -EINVAL;
		goto out;
	}

	image = map_sysmem(ZX_LOAD_ADDR, total);
	fit = (u8 *)image + ZX_HEADER_SIZE;
	ret = zx_read_slot(mtd, image, total);
	if (!ret && crc32(0, fit, fit_size) !=
	    get_unaligned_le32(header + 0x60))
		ret = -EBADMSG;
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
