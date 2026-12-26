// SPDX-License-Identifier: GPL-2.0+
/* ZWRT SK-D840N kernel slot parsing and validation. */
#include <image.h>
#include <linux/err.h>
#include <linux/kernel.h>
#include <linux/mtd/mtd.h>
#include <asm/unaligned.h>
#include <stdio.h>
#include <u-boot/crc.h>
#include "zxboot.h"

static const u8 zx_magic[] = {
	0x99, 0x99, 0x99, 0x99, 0x44, 0x44, 0x44, 0x44,
	0x55, 0x55, 0x55, 0x55, 0xaa, 0xaa, 0xaa, 0xaa
};

/* Each read starts at logical offset zero and skips bad eraseblocks. */
int zx_read_slot(struct mtd_info *mtd, void *buffer, size_t len)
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

int zx_check_header(const u8 *header, u64 available,
		    u32 *fit_size, u32 *total)
{
	u32 size, total_len;

	if (memcmp(header, zx_magic, sizeof(zx_magic)) ||
	    get_unaligned_le32(header + 0x5c) != ZX_HEADER_SIZE ||
	    crc32(0, header + 0x14, 0xfc) !=
	    get_unaligned_le32(header + 0x110)) {
		puts("Invalid ZTE kernel header or header CRC\n");
		return -EINVAL;
	}

	size = get_unaligned_le32(header + 0x58);
	total_len = get_unaligned_le32(header + 0x54);
	/* Reject corrupt lengths before addition/alignment or any large read. */
	if (size < sizeof(struct fdt_header) ||
	    size > ZX_IMAGE_MAX - ZX_HEADER_SIZE ||
	    total_len != ZX_HEADER_SIZE + ALIGN(size, 16) ||
	    total_len > ZX_IMAGE_MAX || total_len > available ||
	    get_unaligned_le32(header + 0x68) != total_len ||
	    get_unaligned_le32(header + 0x64) ||
	    get_unaligned_le32(header + 0x6c)) {
		puts("Unsupported kernel slot size/layout (expected pure FIT)\n");
		return -EINVAL;
	}

	if (fit_size)
		*fit_size = size;
	if (total)
		*total = total_len;

	return 0;
}

int zx_check_payload(const u8 *header, const void *payload, u32 fit_size)
{
	if (crc32(0, payload, fit_size) !=
	    get_unaligned_le32(header + 0x60))
		return -EBADMSG;

	return 0;
}

/* The ZWRT recipe embeds each image in the CRC-checked FDT buffer. */
int zx_check_fit(const void *fit, size_t size)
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
