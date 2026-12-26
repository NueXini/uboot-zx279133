// SPDX-License-Identifier: GPL-2.0+
/*
 * P1-A tests for SK-D840N bad block error propagation and zxboot parsing.
 *
 * These tests run in the sandbox and exercise the real implementations in
 * drivers/mtd/nand/core.c, drivers/mtd/mtdpart.c, cmd/mtd.c and
 * board/zte/sk-d840n/zxboot_parse.c. Errors are injected through callbacks
 * and crafted inputs instead of corrupting production images.
 */

#include <asm/unaligned.h>
#include <command.h>
#include <image.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <linux/list.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/nand.h>
#include <linux/mtd/partitions.h>
#include <malloc.h>
#include <string.h>
#include <test/test.h>
#include <test/ut.h>
#include <u-boot/crc.h>

#include "../../board/zte/sk-d840n/zxboot.h"

/* Declare a new zx279133 test */
#define ZX_TEST(_name, _flags)	UNIT_TEST(_name, _flags, zx279133)

/* ------------------------------------------------------------------------- */
/* zxboot slot header and read path tests                                    */

static void zx_fix_header_crc(u8 *header)
{
	put_unaligned_le32(crc32(0, header + 0x14, 0xfc), header + 0x110);
}

static void zx_make_header(u8 *header, u32 fit_size, u32 total)
{
	static const u8 magic[] = {
		0x99, 0x99, 0x99, 0x99, 0x44, 0x44, 0x44, 0x44,
		0x55, 0x55, 0x55, 0x55, 0xaa, 0xaa, 0xaa, 0xaa
	};

	memset(header, 0, ZX_HEADER_SIZE);
	memcpy(header, magic, sizeof(magic));
	put_unaligned_le32(ZX_HEADER_SIZE, header + 0x5c);
	put_unaligned_le32(total, header + 0x54);
	put_unaligned_le32(fit_size, header + 0x58);
	put_unaligned_le32(total, header + 0x68);
	zx_fix_header_crc(header);
}

static int zx279133_test_header_valid(struct unit_test_state *uts)
{
	u8 header[ZX_HEADER_SIZE];
	u32 fit_size = sizeof(struct fdt_header);
	u32 total = ZX_HEADER_SIZE + ALIGN(fit_size, 16);
	u32 out_fit = 0, out_total = 0;

	zx_make_header(header, fit_size, total);
	ut_assertok(zx_check_header(header, total, &out_fit, &out_total));
	ut_asserteq(fit_size, out_fit);
	ut_asserteq(total, out_total);

	/* fit_size needs 16-byte alignment for the trailing padding. */
	fit_size++;
	total = ZX_HEADER_SIZE + ALIGN(fit_size, 16);
	zx_make_header(header, fit_size, total);
	ut_assertok(zx_check_header(header, total, &out_fit, &out_total));
	ut_asserteq(fit_size, out_fit);
	ut_asserteq(total, out_total);

	return 0;
}
ZX_TEST(zx279133_test_header_valid, 0);

static int zx279133_test_header_reject(struct unit_test_state *uts)
{
	u8 header[ZX_HEADER_SIZE];
	u32 fit_size = sizeof(struct fdt_header);
	u32 total = ZX_HEADER_SIZE + ALIGN(fit_size, 16);
	u32 out_fit, out_total;

	/* Bad magic. */
	zx_make_header(header, fit_size, total);
	header[0] ^= 0xff;
	ut_asserteq(-EINVAL, zx_check_header(header, total, &out_fit,
					     &out_total));

	/* Bad header CRC. */
	zx_make_header(header, fit_size, total);
	header[0x110] ^= 0xff;
	ut_asserteq(-EINVAL, zx_check_header(header, total, &out_fit,
					     &out_total));

	/* Bad header size field. */
	zx_make_header(header, fit_size, total);
	put_unaligned_le32(ZX_HEADER_SIZE - 1, header + 0x5c);
	zx_fix_header_crc(header);
	ut_asserteq(-EINVAL, zx_check_header(header, total, &out_fit,
					     &out_total));

	/* fit_size below the minimum FDT header size. */
	fit_size = sizeof(struct fdt_header) - 1;
	total = ZX_HEADER_SIZE + ALIGN(fit_size, 16);
	zx_make_header(header, fit_size, total);
	ut_asserteq(-EINVAL, zx_check_header(header, total, &out_fit,
					     &out_total));

	/* total must include the 16-byte aligned FIT size. */
	fit_size = sizeof(struct fdt_header);
	total = ZX_HEADER_SIZE + fit_size;
	zx_make_header(header, fit_size, total);
	ut_asserteq(-EINVAL, zx_check_header(header, total, &out_fit,
					     &out_total));

	/* The duplicate total field must match. */
	total = ZX_HEADER_SIZE + ALIGN(fit_size, 16);
	zx_make_header(header, fit_size, total);
	put_unaligned_le32(total + 16, header + 0x68);
	zx_fix_header_crc(header);
	ut_asserteq(-EINVAL, zx_check_header(header, total, &out_fit,
					     &out_total));

	/* A pure FIT slot must not describe a rootfs area. */
	zx_make_header(header, fit_size, total);
	put_unaligned_le32(1, header + 0x64);
	zx_fix_header_crc(header);
	ut_asserteq(-EINVAL, zx_check_header(header, total, &out_fit,
					     &out_total));

	zx_make_header(header, fit_size, total);
	put_unaligned_le32(1, header + 0x6c);
	zx_fix_header_crc(header);
	ut_asserteq(-EINVAL, zx_check_header(header, total, &out_fit,
					     &out_total));

	/* The slot must fit in the MTD partition. */
	zx_make_header(header, fit_size, total);
	ut_asserteq(-EINVAL, zx_check_header(header, total - 1, &out_fit,
					     &out_total));

	return 0;
}
ZX_TEST(zx279133_test_header_reject, 0);

static int zx279133_test_header_limits(struct unit_test_state *uts)
{
	u8 header[ZX_HEADER_SIZE];
	u32 max_fit = ZX_IMAGE_MAX - ZX_HEADER_SIZE;
	u32 total = ZX_HEADER_SIZE + ALIGN(max_fit, 16);
	u32 out_fit = 0, out_total = 0;

	/* Upper limit accepted. */
	zx_make_header(header, max_fit, total);
	ut_assertok(zx_check_header(header, ZX_IMAGE_MAX, &out_fit,
				    &out_total));
	ut_asserteq(max_fit, out_fit);
	ut_asserteq(ZX_IMAGE_MAX, out_total);

	/* Upper limit + 1 rejected even with unlimited MTD size. */
	zx_make_header(header, max_fit + 1,
		       ZX_HEADER_SIZE + ALIGN(max_fit + 1, 16));
	ut_asserteq(-EINVAL, zx_check_header(header, ~0ULL, &out_fit,
					     &out_total));

	return 0;
}
ZX_TEST(zx279133_test_header_limits, 0);

#define TEST_ERASEBLOCK	0x200
#define TEST_BLOCKS	4
#define TEST_MTD_SIZE	(TEST_ERASEBLOCK * TEST_BLOCKS)

struct slot_mtd_ctx {
	u8 data[TEST_MTD_SIZE];
	int bad[TEST_BLOCKS];
	int read_ret[TEST_BLOCKS];
	int short_read[TEST_BLOCKS];
	int isbad_calls;
	int read_calls;
};

static int slot_mtd_isbad(struct mtd_info *mtd, loff_t ofs)
{
	struct slot_mtd_ctx *ctx = mtd->priv;
	unsigned int blk = ofs / TEST_ERASEBLOCK;

	ctx->isbad_calls++;
	if (blk >= TEST_BLOCKS)
		return -EINVAL;

	return ctx->bad[blk];
}

static int slot_mtd_read(struct mtd_info *mtd, loff_t from, size_t len,
			 size_t *retlen, u_char *buf)
{
	struct slot_mtd_ctx *ctx = mtd->priv;
	unsigned int blk = from / TEST_ERASEBLOCK;
	size_t n;

	ctx->read_calls++;
	if (blk >= TEST_BLOCKS) {
		*retlen = 0;
		return -EIO;
	}

	if (ctx->read_ret[blk] < 0) {
		*retlen = 0;
		return ctx->read_ret[blk];
	}

	n = ctx->short_read[blk] ? (len > 1 ? len - 1 : 0) : len;
	memcpy(buf, &ctx->data[(size_t)from], n);
	*retlen = n;
	return ctx->read_ret[blk];
}

static void slot_mtd_init(struct mtd_info *mtd, struct slot_mtd_ctx *ctx)
{
	int i;

	memset(ctx, 0, sizeof(*ctx));
	for (i = 0; i < TEST_BLOCKS; i++)
		memset(ctx->data + i * TEST_ERASEBLOCK, 0x10 + i,
		       TEST_ERASEBLOCK);

	memset(mtd, 0, sizeof(*mtd));
	mtd->type = MTD_NANDFLASH;
	mtd->flags = MTD_CAP_NANDFLASH;
	mtd->size = TEST_MTD_SIZE;
	mtd->erasesize = TEST_ERASEBLOCK;
	mtd->writesize = 0x200;
	mtd->ecc_strength = 4;
	mtd->bitflip_threshold = 4;
	mtd->_block_isbad = slot_mtd_isbad;
	mtd->_read = slot_mtd_read;
	mtd->priv = ctx;
}

static int zx279133_test_read_slot_skip_bad(struct unit_test_state *uts)
{
	struct mtd_info mtd;
	struct slot_mtd_ctx ctx;
	u8 buf[2 * TEST_ERASEBLOCK];
	u8 expected[2 * TEST_ERASEBLOCK];

	slot_mtd_init(&mtd, &ctx);
	ctx.bad[0] = 1;
	ctx.bad[2] = 1;

	ut_assertok(zx_read_slot(&mtd, buf, sizeof(buf)));
	ut_asserteq(2, ctx.read_calls);
	ut_asserteq(4, ctx.isbad_calls);
	memcpy(expected, ctx.data + TEST_ERASEBLOCK, TEST_ERASEBLOCK);
	memcpy(expected + TEST_ERASEBLOCK,
	       ctx.data + 3 * TEST_ERASEBLOCK, TEST_ERASEBLOCK);
	ut_asserteq_mem(expected, buf, sizeof(buf));

	/* A bad marker read error is propagated, not treated as a bad block. */
	slot_mtd_init(&mtd, &ctx);
	ctx.bad[0] = -EIO;
	ut_asserteq(-EIO, zx_read_slot(&mtd, buf, 16));
	ut_asserteq(0, ctx.read_calls);

	return 0;
}
ZX_TEST(zx279133_test_read_slot_skip_bad, 0);

static int zx279133_test_read_slot_errors(struct unit_test_state *uts)
{
	struct mtd_info mtd;
	struct slot_mtd_ctx ctx;
	u8 buf[TEST_MTD_SIZE + 1];

	/* Short read is an I/O error. */
	slot_mtd_init(&mtd, &ctx);
	ctx.short_read[0] = 1;
	ut_asserteq(-EIO, zx_read_slot(&mtd, buf, 16));

	/* Uncorrectable ECC is propagated. */
	slot_mtd_init(&mtd, &ctx);
	ctx.read_ret[0] = -EBADMSG;
	ut_asserteq(-EBADMSG, zx_read_slot(&mtd, buf, 16));

	/* Corrected ECC (below threshold) succeeds. */
	slot_mtd_init(&mtd, &ctx);
	ctx.read_ret[0] = 2;
	ut_assertok(zx_read_slot(&mtd, buf, 16));
	ut_asserteq_mem(ctx.data, buf, 16);

	/* Corrected ECC at threshold becomes -EUCLEAN and is accepted. */
	slot_mtd_init(&mtd, &ctx);
	ctx.read_ret[0] = 4;
	ut_assertok(zx_read_slot(&mtd, buf, 16));
	ut_asserteq_mem(ctx.data, buf, 16);

	/* All blocks bad: exhaust the partition instead of overrunning it. */
	slot_mtd_init(&mtd, &ctx);
	ctx.bad[0] = ctx.bad[1] = ctx.bad[2] = ctx.bad[3] = 1;
	ut_asserteq(-ENOSPC, zx_read_slot(&mtd, buf, 16));
	ut_asserteq(0, ctx.read_calls);

	/* Requesting more data than the partition holds fails at the end. */
	slot_mtd_init(&mtd, &ctx);
	ut_asserteq(-ENOSPC, zx_read_slot(&mtd, buf, TEST_MTD_SIZE + 1));

	/* Truncated header read stops before the partition end. */
	slot_mtd_init(&mtd, &ctx);
	mtd.size = ZX_HEADER_SIZE - 1;
	ut_asserteq(-ENOSPC, zx_read_slot(&mtd, buf, ZX_HEADER_SIZE));
	ut_asserteq(0, ctx.read_calls);

	return 0;
}
ZX_TEST(zx279133_test_read_slot_errors, 0);

static int zx279133_test_payload_crc(struct unit_test_state *uts)
{
	u8 header[ZX_HEADER_SIZE];
	u8 payload[64];
	u32 fit_size = sizeof(payload);
	u32 total = ZX_HEADER_SIZE + ALIGN(fit_size, 16);

	memset(payload, 0x5a, sizeof(payload));
	zx_make_header(header, fit_size, total);
	put_unaligned_le32(crc32(0, payload, fit_size), header + 0x60);
	zx_fix_header_crc(header);

	ut_assertok(zx_check_payload(header, payload, fit_size));
	payload[0] ^= 1;
	ut_asserteq(-EBADMSG, zx_check_payload(header, payload, fit_size));

	return 0;
}
ZX_TEST(zx279133_test_payload_crc, 0);

/* ------------------------------------------------------------------------- */
/* zxboot FIT validation tests                                               */

#define FIT_EXTERNAL_OFFSET	(1 << 0)
#define FIT_EXTERNAL_POSITION	(1 << 1)
#define FIT_NO_DATA		(1 << 2)
#define FIT_ZERO_DATA		(1 << 3)
#define FIT_BAD_HASH		(1 << 4)
#define FIT_NO_HASH		(1 << 5)

static int build_fit(u8 *buf, size_t bufsz, unsigned int flags, size_t *size)
{
	static const u8 payload[] = "zx279133-fit-payload";
	u8 hash[4];
	u32 crc;
	int ret;

	crc = crc32(0, payload, sizeof(payload) - 1);
	if (flags & FIT_BAD_HASH)
		crc ^= 0xffffffff;
	crc = cpu_to_be32(crc);
	memcpy(hash, &crc, sizeof(hash));

	ret = fdt_create(buf, bufsz);
	if (ret)
		return ret;
	ret = fdt_finish_reservemap(buf);
	if (ret)
		return ret;
	ret = fdt_begin_node(buf, "");
	if (ret)
		return ret;
	ret = fdt_property_u32(buf, FIT_TIMESTAMP_PROP, 0);
	if (ret)
		return ret;
	ret = fdt_property_string(buf, FIT_DESC_PROP, "zx279133 test FIT");
	if (ret)
		return ret;
	ret = fdt_property_u32(buf, "#address-cells", 1);
	if (ret)
		return ret;
	ret = fdt_begin_node(buf, "images");
	if (ret)
		return ret;
	ret = fdt_begin_node(buf, "kernel-1");
	if (ret)
		return ret;
	ret = fdt_property_string(buf, FIT_TYPE_PROP, "kernel");
	if (ret)
		return ret;
	ret = fdt_property_string(buf, FIT_COMP_PROP, "none");
	if (ret)
		return ret;

	if (flags & FIT_EXTERNAL_OFFSET) {
		ret = fdt_property_u32(buf, FIT_DATA_OFFSET_PROP, 0);
	} else if (flags & FIT_EXTERNAL_POSITION) {
		ret = fdt_property_u32(buf, FIT_DATA_POSITION_PROP, 0);
	} else if (flags & FIT_NO_DATA) {
		ret = 0;
	} else if (flags & FIT_ZERO_DATA) {
		ret = fdt_property(buf, FIT_DATA_PROP, "", 0);
	} else {
		ret = fdt_property(buf, FIT_DATA_PROP, payload,
				   sizeof(payload) - 1);
	}
	if (ret)
		return ret;

	if (!(flags & FIT_NO_HASH)) {
		ret = fdt_begin_node(buf, FIT_HASH_NODENAME);
		if (ret)
			return ret;
		ret = fdt_property_string(buf, FIT_ALGO_PROP, "crc32");
		if (ret)
			return ret;
		ret = fdt_property(buf, FIT_VALUE_PROP, hash, sizeof(hash));
		if (ret)
			return ret;
		ret = fdt_end_node(buf);
		if (ret)
			return ret;
	}

	ret = fdt_end_node(buf); /* kernel-1 */
	if (ret)
		return ret;
	ret = fdt_end_node(buf); /* images */
	if (ret)
		return ret;
	ret = fdt_begin_node(buf, "configurations");
	if (ret)
		return ret;
	ret = fdt_property_string(buf, FIT_DEFAULT_PROP, "conf-1");
	if (ret)
		return ret;
	ret = fdt_begin_node(buf, "conf-1");
	if (ret)
		return ret;
	ret = fdt_property_string(buf, FIT_KERNEL_PROP, "kernel-1");
	if (ret)
		return ret;
	ret = fdt_end_node(buf);
	if (ret)
		return ret;
	ret = fdt_end_node(buf); /* configurations */
	if (ret)
		return ret;
	ret = fdt_end_node(buf); /* root */
	if (ret)
		return ret;
	ret = fdt_finish(buf);
	if (ret)
		return ret;

	*size = fdt_totalsize(buf);
	return 0;
}

static int zx279133_test_fit_embedded(struct unit_test_state *uts)
{
	u8 fit[4096] __aligned(8);
	size_t size;

	ut_assertok(build_fit(fit, sizeof(fit), 0, &size));
	ut_assertok(zx_check_fit(fit, size));

	return 0;
}
ZX_TEST(zx279133_test_fit_embedded, 0);

static int zx279133_test_fit_reject(struct unit_test_state *uts)
{
	u8 fit[4096] __aligned(8);
	size_t size;
	int ret;

	/* External data cannot be covered by the slot payload CRC. */
	ut_assertok(build_fit(fit, sizeof(fit), FIT_EXTERNAL_OFFSET, &size));
	ut_asserteq(-EINVAL, zx_check_fit(fit, size));

	ut_assertok(build_fit(fit, sizeof(fit), FIT_EXTERNAL_POSITION, &size));
	ut_asserteq(-EINVAL, zx_check_fit(fit, size));

	/* Missing or empty embedded data must be rejected. */
	ut_assertok(build_fit(fit, sizeof(fit), FIT_NO_DATA, &size));
	ut_asserteq(-EINVAL, zx_check_fit(fit, size));

	ut_assertok(build_fit(fit, sizeof(fit), FIT_ZERO_DATA, &size));
	ut_asserteq(-EINVAL, zx_check_fit(fit, size));

	/* A truncated FDT structure must fail the format check. */
	ut_assertok(build_fit(fit, sizeof(fit), 0, &size));
	ret = zx_check_fit(fit, size - 4);
	ut_assert(ret != 0);

	/* A corrupted FDT header is not a FIT at all. */
	ut_assertok(build_fit(fit, sizeof(fit), 0, &size));
	memset(fit, 0, sizeof(struct fdt_header));
	ut_asserteq(-ENOEXEC, zx_check_fit(fit, size));

	return 0;
}
ZX_TEST(zx279133_test_fit_reject, 0);

static int zx279133_test_fit_hash(struct unit_test_state *uts)
{
	u8 fit[4096] __aligned(8);
	size_t size;
	int images, node;

	/* zxboot delegates FIT hash verification to bootm. */
	ut_assertok(build_fit(fit, sizeof(fit), 0, &size));
	ut_assertok(zx_check_fit(fit, size));
	images = fdt_path_offset(fit, FIT_IMAGES_PATH);
	ut_assert(images >= 0);
	node = fdt_subnode_offset(fit, images, "kernel-1");
	ut_assert(node >= 0);
	ut_asserteq(1, fit_image_verify(fit, node));

	/* A bad hash passes slot/FIT structure checks but fails verification. */
	ut_assertok(build_fit(fit, sizeof(fit), FIT_BAD_HASH, &size));
	ut_assertok(zx_check_fit(fit, size));
	images = fdt_path_offset(fit, FIT_IMAGES_PATH);
	ut_assert(images >= 0);
	node = fdt_subnode_offset(fit, images, "kernel-1");
	ut_assert(node >= 0);
	ut_asserteq(0, fit_image_verify(fit, node));

	return 0;
}
ZX_TEST(zx279133_test_fit_hash, 0);

/* ------------------------------------------------------------------------- */
/* NAND core error propagation tests                                         */

struct nand_test_dev {
	struct nand_device nand;
	struct mtd_info mtd;
	struct {
		int isbad_values[8];
		int isbad_nr;
		int isbad_calls;
		int markbad_ret;
		int markbad_calls;
		int erase_ret;
		int erase_calls;
	} ctx;
};

static int nand_test_isbad_op(struct nand_device *nand,
			      const struct nand_pos *pos)
{
	struct nand_test_dev *t = container_of(nand, struct nand_test_dev, nand);
	int idx = t->ctx.isbad_calls++;

	(void)pos;
	if (idx < t->ctx.isbad_nr)
		return t->ctx.isbad_values[idx];

	return 0;
}

static int nand_test_markbad_op(struct nand_device *nand,
				const struct nand_pos *pos)
{
	struct nand_test_dev *t = container_of(nand, struct nand_test_dev, nand);

	(void)pos;
	t->ctx.markbad_calls++;
	return t->ctx.markbad_ret;
}

static int nand_test_erase_op(struct nand_device *nand,
			      const struct nand_pos *pos)
{
	struct nand_test_dev *t = container_of(nand, struct nand_test_dev, nand);

	(void)pos;
	t->ctx.erase_calls++;
	return t->ctx.erase_ret;
}

static const struct nand_ops nand_test_ops = {
	.erase = nand_test_erase_op,
	.markbad = nand_test_markbad_op,
	.isbad = nand_test_isbad_op,
};

static int nand_test_init(struct nand_test_dev *t)
{
	memset(t, 0, sizeof(*t));
	t->nand.mtd = &t->mtd;
	t->mtd.priv = &t->nand;
	t->nand.memorg.bits_per_cell = 1;
	t->nand.memorg.pagesize = 2048;
	t->nand.memorg.oobsize = 64;
	t->nand.memorg.pages_per_eraseblock = 64;
	t->nand.memorg.eraseblocks_per_lun = 4;
	t->nand.memorg.max_bad_eraseblocks_per_lun = 1;
	t->nand.memorg.planes_per_lun = 1;
	t->nand.memorg.luns_per_target = 1;
	t->nand.memorg.ntargets = 1;

	return nanddev_init(&t->nand, &nand_test_ops, NULL);
}

static int zx279133_test_nand_isbad_error(struct unit_test_state *uts)
{
	struct nand_test_dev t;
	struct nand_pos pos = { .eraseblock = 0 };
	unsigned int entry;
	int ret;

	ut_assertok(nand_test_init(&t));
	entry = nanddev_bbt_pos_to_entry(&t.nand, &pos);

	/* Failed marker read is propagated and leaves the BBT entry unknown. */
	t.ctx.isbad_values[0] = -EIO;
	t.ctx.isbad_nr = 1;
	ret = nanddev_isbad_checked(&t.nand, &pos);
	ut_asserteq(-EIO, ret);
	ut_asserteq(1, t.ctx.isbad_calls);
	ut_asserteq(NAND_BBT_BLOCK_STATUS_UNKNOWN,
		    nanddev_bbt_get_block_status(&t.nand, entry));

	/* A later successful read retries and caches the real verdict. */
	t.ctx.isbad_values[1] = 1;
	t.ctx.isbad_nr = 2;
	ret = nanddev_isbad_checked(&t.nand, &pos);
	ut_asserteq(1, ret);
	ut_asserteq(2, t.ctx.isbad_calls);
	ut_asserteq(NAND_BBT_BLOCK_FACTORY_BAD,
		    nanddev_bbt_get_block_status(&t.nand, entry));

	/* The cached verdict does not call the callback again. */
	ret = nanddev_isbad_checked(&t.nand, &pos);
	ut_asserteq(1, ret);
	ut_asserteq(2, t.ctx.isbad_calls);

	/* Boolean wrapper must not turn a read error into a bad block. */
	pos.eraseblock = 1;
	entry = nanddev_bbt_pos_to_entry(&t.nand, &pos);
	t.ctx.isbad_values[2] = -EIO;
	t.ctx.isbad_nr = 3;
	ut_assert(!nanddev_isbad(&t.nand, &pos));
	ut_asserteq(3, t.ctx.isbad_calls);
	ut_asserteq(NAND_BBT_BLOCK_STATUS_UNKNOWN,
		    nanddev_bbt_get_block_status(&t.nand, entry));

	t.ctx.isbad_values[3] = 0;
	t.ctx.isbad_nr = 4;
	ut_assert(!nanddev_isbad(&t.nand, &pos));
	ut_asserteq(4, t.ctx.isbad_calls);
	ut_asserteq(NAND_BBT_BLOCK_GOOD,
		    nanddev_bbt_get_block_status(&t.nand, entry));

	nanddev_cleanup(&t.nand);
	return 0;
}
ZX_TEST(zx279133_test_nand_isbad_error, 0);

static int zx279133_test_nand_markbad_erase(struct unit_test_state *uts)
{
	struct nand_test_dev t;
	struct nand_pos pos = { .eraseblock = 0 };
	struct erase_info einfo = { };
	loff_t block_size;
	int ret;

	ut_assertok(nand_test_init(&t));
	block_size = t.mtd.erasesize;

	/* markbad must propagate a marker read error and not mark the block. */
	t.ctx.isbad_values[0] = -EIO;
	t.ctx.isbad_nr = 1;
	ret = nanddev_markbad(&t.nand, &pos);
	ut_asserteq(-EIO, ret);
	ut_asserteq(0, t.ctx.markbad_calls);
	ut_asserteq(0, t.mtd.ecc_stats.badblocks);

	/* A successful markbad still updates the BBT and badblock count. */
	t.ctx.isbad_values[1] = 0;
	t.ctx.isbad_nr = 2;
	ret = nanddev_markbad(&t.nand, &pos);
	ut_assertok(ret);
	ut_asserteq(1, t.ctx.markbad_calls);
	ut_asserteq(1, t.mtd.ecc_stats.badblocks);
	ut_asserteq(NAND_BBT_BLOCK_WORN,
		    nanddev_bbt_get_block_status(&t.nand,
				nanddev_bbt_pos_to_entry(&t.nand, &pos)));

	/* Single block erase: read error propagates before ops->erase. */
	pos.eraseblock = 1;
	t.ctx.isbad_values[2] = -EIO;
	t.ctx.isbad_nr = 3;
	einfo.mtd = &t.mtd;
	einfo.addr = nanddev_pos_to_offs(&t.nand, &pos);
	einfo.len = block_size;
	ret = nanddev_mtd_erase(&t.mtd, &einfo);
	ut_asserteq(-EIO, ret);
	ut_asserteq_64(einfo.addr, einfo.fail_addr);
	ut_asserteq(0, t.ctx.erase_calls);

	/* Multi-block erase: good block erased, second read error stops. */
	t.ctx.isbad_values[3] = 0;
	t.ctx.isbad_values[4] = -EIO;
	t.ctx.isbad_nr = 5;
	einfo.addr = 2 * block_size;
	einfo.len = 2 * block_size;
	einfo.fail_addr = MTD_FAIL_ADDR_UNKNOWN;
	ret = nanddev_mtd_erase(&t.mtd, &einfo);
	ut_asserteq(-EIO, ret);
	ut_asserteq(1, t.ctx.erase_calls);
	ut_asserteq_64(3 * block_size, einfo.fail_addr);

	nanddev_cleanup(&t.nand);
	return 0;
}
ZX_TEST(zx279133_test_nand_markbad_erase, 0);

/* ------------------------------------------------------------------------- */
/* MTD partition and command error propagation tests                         */

static char test_part_master_name[] = "ut_mtd_master";
static char test_cmd_mtd_name[] = "ut_mtd";

struct part_test_master {
	struct mtd_info mtd;
	struct {
		int values[8];
		int nr;
		int calls;
	} ctx;
};

static int part_test_isbad(struct mtd_info *mtd, loff_t ofs)
{
	struct part_test_master *m = container_of(mtd, struct part_test_master,
						  mtd);
	int idx = m->ctx.calls++;

	(void)ofs;
	if (idx < m->ctx.nr)
		return m->ctx.values[idx];

	return 0;
}

static void part_test_init(struct part_test_master *m)
{
	memset(m, 0, sizeof(*m));
	m->mtd.name = test_part_master_name;
	m->mtd.type = MTD_NANDFLASH;
	m->mtd.flags = MTD_CAP_NANDFLASH;
	m->mtd.size = 4 * TEST_ERASEBLOCK;
	m->mtd.erasesize = TEST_ERASEBLOCK;
	m->mtd.writesize = 0x200;
	m->mtd._block_isbad = part_test_isbad;
	INIT_LIST_HEAD(&m->mtd.partitions);
}

static int zx279133_test_mtdpart_scan(struct unit_test_state *uts)
{
	struct part_test_master m;
	struct mtd_partition part = {
		.name = "ut_part",
		.offset = 0,
		.size = 4 * TEST_ERASEBLOCK,
	};
	struct mtd_info *slave;

	/* First marker read error: count zero bad blocks and stop scanning. */
	part_test_init(&m);
	m.ctx.values[0] = -EIO;
	m.ctx.nr = 1;
	ut_assertok(add_mtd_partitions(&m.mtd, &part, 1));
	slave = list_first_entry(&m.mtd.partitions, struct mtd_info, node);
	ut_assertnonnull(slave);
	ut_asserteq(0, slave->ecc_stats.badblocks);
	ut_asserteq(1, m.ctx.calls);
	ut_assertok(del_mtd_partitions(&m.mtd));

	/* Only positive results count; an error after a bad block stops. */
	part_test_init(&m);
	m.ctx.values[0] = 1;
	m.ctx.values[1] = -EIO;
	m.ctx.values[2] = 1;
	m.ctx.values[3] = 1;
	m.ctx.nr = 4;
	ut_assertok(add_mtd_partitions(&m.mtd, &part, 1));
	slave = list_first_entry(&m.mtd.partitions, struct mtd_info, node);
	ut_assertnonnull(slave);
	ut_asserteq(1, slave->ecc_stats.badblocks);
	ut_asserteq(2, m.ctx.calls);
	ut_assertok(del_mtd_partitions(&m.mtd));

	/* A complete scan counts every positive result. */
	part_test_init(&m);
	m.ctx.values[0] = 1;
	m.ctx.values[1] = 0;
	m.ctx.values[2] = 1;
	m.ctx.values[3] = 1;
	m.ctx.nr = 4;
	ut_assertok(add_mtd_partitions(&m.mtd, &part, 1));
	slave = list_first_entry(&m.mtd.partitions, struct mtd_info, node);
	ut_assertnonnull(slave);
	ut_asserteq(3, slave->ecc_stats.badblocks);
	ut_asserteq(4, m.ctx.calls);
	ut_assertok(del_mtd_partitions(&m.mtd));

	return 0;
}
ZX_TEST(zx279133_test_mtdpart_scan, 0);

struct cmd_mtd_dev {
	struct mtd_info mtd;
	struct {
		int isbad_ret;
		int isbad_calls;
		int erase_calls;
		int read_calls;
	} ctx;
};

static int cmd_mtd_isbad(struct mtd_info *mtd, loff_t ofs)
{
	struct cmd_mtd_dev *d = container_of(mtd, struct cmd_mtd_dev, mtd);

	(void)ofs;
	d->ctx.isbad_calls++;
	return d->ctx.isbad_ret;
}

static int cmd_mtd_erase(struct mtd_info *mtd, struct erase_info *instr)
{
	struct cmd_mtd_dev *d = container_of(mtd, struct cmd_mtd_dev, mtd);

	(void)instr;
	d->ctx.erase_calls++;
	return 0;
}

static int cmd_mtd_read(struct mtd_info *mtd, loff_t from, size_t len,
			size_t *retlen, u_char *buf)
{
	struct cmd_mtd_dev *d = container_of(mtd, struct cmd_mtd_dev, mtd);

	(void)from;
	(void)len;
	(void)buf;
	d->ctx.read_calls++;
	*retlen = 0;
	return -EIO;
}

static int zx279133_test_cmd_mtd_error(struct unit_test_state *uts)
{
	struct cmd_mtd_dev d;
	int ret;

	memset(&d, 0, sizeof(d));
	d.mtd.name = test_cmd_mtd_name;
	d.mtd.type = MTD_NANDFLASH;
	d.mtd.flags = MTD_CAP_NANDFLASH;
	d.mtd.size = 4 * TEST_ERASEBLOCK;
	d.mtd.erasesize = TEST_ERASEBLOCK;
	d.mtd.writesize = 0x200;
	d.mtd.ecc_strength = 4;
	d.mtd.bitflip_threshold = 4;
	d.mtd._block_isbad = cmd_mtd_isbad;
	d.mtd._erase = cmd_mtd_erase;
	d.mtd._read = cmd_mtd_read;
	d.ctx.isbad_ret = -EIO;
	ut_assertok(add_mtd_device(&d.mtd));

	/* mtd bad must report the read error instead of printing a bad block. */
	ret = run_commandf("mtd bad %s", d.mtd.name);
	ut_asserteq(CMD_RET_FAILURE, ret);
	ut_asserteq(1, d.ctx.isbad_calls);

	/* mtd erase must stop before calling the erase callback. */
	d.ctx.isbad_calls = 0;
	ret = run_commandf("mtd erase %s 0 0x%x", d.mtd.name,
			   TEST_ERASEBLOCK);
	ut_asserteq(CMD_RET_FAILURE, ret);
	ut_asserteq(1, d.ctx.isbad_calls);
	ut_asserteq(0, d.ctx.erase_calls);

	/* mtd dump must fail on the marker error without reading data. */
	d.ctx.isbad_calls = 0;
	ret = run_commandf("mtd dump %s 0 0x200", d.mtd.name);
	ut_asserteq(CMD_RET_FAILURE, ret);
	ut_asserteq(1, d.ctx.isbad_calls);
	ut_asserteq(0, d.ctx.read_calls);

	ut_assertok(del_mtd_device(&d.mtd));
	return 0;
}
ZX_TEST(zx279133_test_cmd_mtd_error, 0);
