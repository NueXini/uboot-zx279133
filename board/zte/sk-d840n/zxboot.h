/* SPDX-License-Identifier: GPL-2.0+ */
#ifndef __ZXBOOT_H
#define __ZXBOOT_H

#include <linux/types.h>

struct mtd_info;

#define ZX_HEADER_SIZE	0x1e0
#define ZX_IMAGE_MAX	0x1f80000

int zx_read_slot(struct mtd_info *mtd, void *buffer, size_t len);
int zx_check_header(const u8 *header, u64 available,
		    u32 *fit_size, u32 *total);
int zx_check_payload(const u8 *header, const void *payload, u32 fit_size);
int zx_check_fit(const void *fit, size_t size);

#endif /* __ZXBOOT_H */
