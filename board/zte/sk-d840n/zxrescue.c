// SPDX-License-Identifier: GPL-2.0+
/* Validate serial/HTTP recovery FITs and boot Linux entirely from RAM. */
#include <command.h>
#include <cpu_func.h>
#include <env.h>
#include <image.h>
#include <irq_func.h>
#include <lmb.h>
#include <malloc.h>
#include <mapmem.h>
#include <net.h>
#include <net/httpd.h>
#include <xyzModem.h>
#include <asm/cache.h>
#include <linux/build_bug.h>
#include <linux/errno.h>
#include <linux/kernel.h>
#include <u-boot/sha256.h>

#define ZX_RAM_BASE		0x80000000UL
#define ZX_RESCUE_ADDR		0x84000000UL
#define ZX_RESCUE_END		0x86000000UL
#define ZX_RESCUE_MAX		(ZX_RESCUE_END - ZX_RESCUE_ADDR)
#define ZX_KERNEL_ADDR		0x80200000UL
#define ZX_RESCUE_CONF		"conf@133"

#if !IS_ENABLED(CONFIG_CMD_LOADB) || !IS_ENABLED(CONFIG_LMB) || \
	!IS_ENABLED(CONFIG_FIT) || !IS_ENABLED(CONFIG_SHA1) || \
	!IS_ENABLED(CONFIG_SHA256) || !IS_ENABLED(CONFIG_GZIP) || \
	!IS_ENABLED(CONFIG_CMD_BOOTI) || !IS_ENABLED(CONFIG_SUPPORT_RAW_INITRD)
#error "zxrescue requires FIT hashes, GZIP, CMD_LOADB, LMB and raw-initrd booti"
#endif

/* Never allow decompression to reach the received FIT or second-stage image. */
static_assert(ZX_KERNEL_ADDR + CONFIG_SYS_BOOTM_LEN <= ZX_RESCUE_ADDR);
#if IS_ENABLED(CONFIG_HTTPD_RAM_BOOT_ONLY)
static_assert(CONFIG_HTTPD_RAM_BOOT_ADDR == ZX_RESCUE_ADDR);
static_assert(CONFIG_HTTPD_RAM_BOOT_MAX_SIZE <= ZX_RESCUE_MAX);
#endif

struct zx_rescue_payload {
	const void *kernel;
	size_t kernel_size;
	const void *fdt;
	size_t fdt_size;
	void *fdt_alloc;
	const void *ramdisk;
	size_t ramdisk_size;
	u8 compression;
};

static int zx_rescue_image(const void *fit, int conf, const char *prop,
			   u8 type, const void **data, size_t *size)
{
	u8 digest[SHA256_SUM_LEN], *expected;
	const char *algo;
	bool have_digest = false;
	u8 actual, arch;
	int node, hash, len, digest_len;

	if (fit_conf_get_prop_node_count(fit, conf, prop) != 1) {
		printf("zxrescue: %s: config node count != 1\n", prop);
		return -EINVAL;
	}
	node = fit_conf_get_prop_node(fit, conf, prop, IH_PHASE_NONE);
	if (node < 0 || fit_image_get_type(fit, node, &actual) || actual != type ||
	    fit_image_get_arch(fit, node, &arch) || arch != IH_ARCH_ARM64) {
		printf("zxrescue: %s: node/type/arch mismatch (node=%d type=%u arch=%u)\n",
		       prop, node, actual, arch);
		return -EINVAL;
	}
	if (type != IH_TYPE_FLATDT &&
	    !fit_image_check_os(fit, node, IH_OS_LINUX)) {
		printf("zxrescue: %s: os is not Linux\n", prop);
		return -EINVAL;
	}

	/* External data and arbitrary auxiliary load addresses are unsupported. */
	if (fdt_getprop(fit, node, FIT_DATA_POSITION_PROP, NULL) ||
	    fdt_getprop(fit, node, FIT_DATA_OFFSET_PROP, NULL) ||
	    (type != IH_TYPE_KERNEL &&
	     fdt_getprop(fit, node, FIT_LOAD_PROP, NULL))) {
		printf("zxrescue: %s: external data or unsupported load props\n", prop);
		return -EINVAL;
	}
	*data = fdt_getprop(fit, node, FIT_DATA_PROP, &len);
	if (!*data || len <= 0) {
		printf("zxrescue: %s: missing/empty data (len=%d)\n", prop, len);
		return -EINVAL;
	}
	*size = len;

	/* Verify hashes regardless of verify=no or a hash's ignore property. */
	fdt_for_each_subnode(hash, fit, node) {
		const char *name = fit_get_name(fit, hash, NULL);
		bool is_sha1, is_sha256;

		if (strncmp(name, FIT_HASH_NODENAME, strlen(FIT_HASH_NODENAME)))
			continue;
		algo = fdt_getprop(fit, hash, FIT_ALGO_PROP, &len);
		if (!algo) {
			printf("zxrescue: %s: hash node without algo\n", prop);
			return -EINVAL;
		}
		is_sha1 = len == sizeof("sha1") &&
			  !memcmp(algo, "sha1", sizeof("sha1"));
		is_sha256 = len == sizeof("sha256") &&
			    !memcmp(algo, "sha256", sizeof("sha256"));
		if (!is_sha1 && !is_sha256 &&
		    (len != sizeof("crc32") || memcmp(algo, "crc32", sizeof("crc32")))) {
			printf("zxrescue: %s: unsupported hash algo '%s'\n", prop, algo);
			return -EOPNOTSUPP;
		}
		if (fit_image_hash_get_value(fit, hash, &expected, &len) ||
		    len <= 0 || len > sizeof(digest) ||
		    calculate_hash(*data, *size, algo, digest, &digest_len) ||
		    digest_len != len || memcmp(digest, expected, len)) {
			printf("zxrescue: %s: hash %s failed (len=%d calc=%d)\n",
			       prop, algo, len, digest_len);
			return -EBADMSG;
		}
		have_digest |= is_sha1 || is_sha256;
	}

	/* ZWRT emits CRC32/SHA1 by default; SHA256 is also accepted. */
	return have_digest ? node : -EBADMSG;
}

static int zx_rescue_check(const void *fit, ulong size,
			   struct zx_rescue_payload *payload)
{
	ulong load, entry;
	u8 comp;
	int conf, node;

	if (size < sizeof(struct fdt_header) || fdt_check_full(fit, size) ||
	    fdt_totalsize(fit) != size || fit_check_format(fit, size)) {
		printf("zxrescue: FIT format check failed (size=%lu total=%u)\n",
		       size, fdt_totalsize(fit));
		return -ENOEXEC;
	}
	conf = fit_conf_get_node(fit, ZX_RESCUE_CONF);
	if (conf < 0 || fdt_getprop(fit, conf, FIT_LOADABLE_PROP, NULL)) {
		printf("zxrescue: config node missing or has loadables (conf=%d)\n", conf);
		return -EINVAL;
	}

	node = zx_rescue_image(fit, conf, FIT_KERNEL_PROP, IH_TYPE_KERNEL,
			       &payload->kernel, &payload->kernel_size);
	if (node < 0)
		return node;
	if (fit_image_get_load(fit, node, &load) || load != ZX_KERNEL_ADDR ||
	    fit_image_get_entry(fit, node, &entry) || entry != ZX_KERNEL_ADDR ||
	    fit_image_get_comp(fit, node, &payload->compression) ||
	    (payload->compression != IH_COMP_NONE &&
	     payload->compression != IH_COMP_GZIP)) {
		printf("zxrescue: kernel load/entry/comp invalid (load=%lx entry=%lx comp=%u)\n",
		       load, entry, payload->compression);
		return -EINVAL;
	}

	node = zx_rescue_image(fit, conf, FIT_FDT_PROP, IH_TYPE_FLATDT,
			       &payload->fdt, &payload->fdt_size);
	if (node < 0)
		return node;

	/* libfdt requires the blob itself to be 8-byte aligned; FIT pads the
	 * fdt data property to only 4 bytes, so copy misaligned blobs. */
	if (!IS_ALIGNED((uintptr_t)payload->fdt, 8)) {
		const void *src = payload->fdt;
		void *raw = malloc(payload->fdt_size + 8);
		void *aligned;

		if (!raw) {
			printf("zxrescue: no memory for aligned FDT (%lu bytes)\n",
			       (unsigned long)payload->fdt_size);
			return -ENOMEM;
		}
		aligned = (void *)ALIGN((uintptr_t)raw, 8);
		memcpy(aligned, src, payload->fdt_size);
		payload->fdt_alloc = raw;
		payload->fdt = aligned;
	}
	if (fit_image_get_comp(fit, node, &comp) || comp != IH_COMP_NONE ||
	    payload->fdt_size < sizeof(struct fdt_header) ||
	    fdt_check_full(payload->fdt, payload->fdt_size) ||
	    fdt_node_check_compatible(payload->fdt, 0, "skyworth,sk-d840n")) {
		printf("zxrescue: fdt invalid (comp=%u size=%lu compat=%d)\n",
		       comp, (unsigned long)payload->fdt_size,
		       fdt_node_check_compatible(payload->fdt, 0, "skyworth,sk-d840n"));
		return -EINVAL;
	}

	/* ZWRT also supports an initramfs built directly into the kernel. */
	if (fdt_getprop(fit, conf, FIT_RAMDISK_PROP, NULL)) {
		node = zx_rescue_image(fit, conf, FIT_RAMDISK_PROP, IH_TYPE_RAMDISK,
				       &payload->ramdisk, &payload->ramdisk_size);
		if (node < 0)
			return node;
	}

	return 0;
}

static int zx_rescue_prepare(const struct zx_rescue_payload *payload)
{
	phys_addr_t base = ZX_KERNEL_ADDR;
	ulong end, relocated, image_size;
	void *kernel;
	int ret;

	/* Ordinary bootm resets on decompression errors; validate before boot. */
	ret = lmb_alloc_mem(LMB_MEM_ALLOC_ADDR, 0, &base, CONFIG_SYS_BOOTM_LEN,
			    LMB_NOOVERWRITE);
	if (ret) {
		printf("zxrescue: cannot reserve kernel buffer at 0x%lx (%d)\n",
		       ZX_KERNEL_ADDR, ret);
		return ret;
	}
	kernel = map_sysmem(ZX_KERNEL_ADDR, CONFIG_SYS_BOOTM_LEN);
	ret = image_decomp(payload->compression, ZX_KERNEL_ADDR,
			   map_to_sysmem(payload->kernel), IH_TYPE_KERNEL,
			   kernel, (void *)payload->kernel, payload->kernel_size,
			   CONFIG_SYS_BOOTM_LEN, &end);
	if (ret) {
		printf("zxrescue: decompression failed (%d, src=%lu)\n",
		       ret, (unsigned long)payload->kernel_size);
		goto out;
	}
	if (end - ZX_KERNEL_ADDR < 64) {
		printf("zxrescue: decompressed image too small (%lu)\n",
		       end - ZX_KERNEL_ADDR);
		ret = -ENOEXEC;
		goto out;
	}

	/* booti derives these from the ARM64 Image header, not FIT metadata. */
	ret = booti_setup(ZX_KERNEL_ADDR, &relocated, &image_size, false);
	if (!ret && (relocated < ZX_RAM_BASE || relocated >= ZX_RESCUE_ADDR ||
		     !IS_ALIGNED(relocated, 4) || image_size < 64 ||
		     image_size > CONFIG_SYS_BOOTM_LEN ||
		     image_size > ZX_RESCUE_ADDR - relocated)) {
		printf("zxrescue: Image header rejected (reloc=0x%lx size=0x%lx end=0x%lx)\n",
		       relocated, image_size, end);
		ret = -EINVAL;
	}
	if (ret)
		printf("zxrescue: booti_setup failed (%d)\n", ret);
	if (!ret)
		flush_cache(ZX_KERNEL_ADDR, ALIGN(end - ZX_KERNEL_ADDR,
						ARCH_DMA_MINALIGN));
out:
	unmap_sysmem(kernel);
	lmb_free(base, CONFIG_SYS_BOOTM_LEN, LMB_NOOVERWRITE);
	if (ret)
		return ret;

	/* The Image header may relocate below the FIT's load address. */
	base = relocated;
	ret = lmb_alloc_mem(LMB_MEM_ALLOC_ADDR, 0, &base, image_size,
			    LMB_NOOVERWRITE);
	if (ret)
		printf("zxrescue: cannot reserve final image (%d)\n", ret);
	else
		lmb_free(base, image_size, LMB_NOOVERWRITE);
	return ret;
}

static int zx_rescue_boot(const struct zx_rescue_payload *payload)
{
	char low[2 * sizeof(ulong) + 1];
	char size[2 * sizeof(ulong) + 1];
	char high[2 * sizeof(ulong) + 1];
	struct {
		const char *name;
		const char *value;
		char *saved;
	} vars[] = {
		{ "bootm_low", low, NULL },
		{ "bootm_size", size, NULL },
		{ "bootm_mapsize", size, NULL },
		{ "initrd_high", high, NULL },
		{ "fdt_high", high, NULL },
	};
	const char *value;
	int i, iflag, ret = -ENOMEM;

	snprintf(low, sizeof(low), "%lx", ZX_RAM_BASE);
	snprintf(size, sizeof(size), "%lx", ZX_RESCUE_END - ZX_RAM_BASE);
	snprintf(high, sizeof(high), "%lx", ZX_RESCUE_END);

	/* Keep recovery relocation below the original second-stage load address. */
	for (i = 0; i < ARRAY_SIZE(vars); i++) {
		value = env_get(vars[i].name);
		if (value) {
			vars[i].saved = strdup(value);
			if (!vars[i].saved)
				goto out;
		}
	}
	for (i = 0; i < ARRAY_SIZE(vars); i++) {
		ret = env_set(vars[i].name, vars[i].value);
		if (ret)
			goto restore;
	}

	/* booti disables interrupts itself; preserve their state on failure. */
	iflag = disable_interrupts();
	if (iflag)
		enable_interrupts();
	if (payload->ramdisk)
		ret = run_commandf("booti %lx %lx:%lx %lx", ZX_KERNEL_ADDR,
				   map_to_sysmem(payload->ramdisk),
				   (ulong)payload->ramdisk_size,
				   map_to_sysmem(payload->fdt));
	else
		ret = run_commandf("booti %lx - %lx", ZX_KERNEL_ADDR,
				   map_to_sysmem(payload->fdt));
	if (iflag)
		enable_interrupts();
restore:
	for (i = 0; i < ARRAY_SIZE(vars); i++) {
		if (env_set(vars[i].name, vars[i].saved)) {
			printf("Cannot restore %s\n", vars[i].name);
			ret = -EIO;
		}
	}
out:
	for (i = 0; i < ARRAY_SIZE(vars); i++)
		free(vars[i].saved);
	return ret;
}

static int zx_rescue_run(ulong addr, ulong size, bool from_http)
{
	struct zx_rescue_payload payload = {};
	struct lmb *lmb = lmb_get();
	struct alist saved;
	phys_addr_t base = addr;
#if IS_ENABLED(CONFIG_CMD_HTTPD)
	struct udevice *network_dev = NULL;
#endif
	void *fit;
	int ret;

	/* Serial and HTTP recovery share one fixed, bounded staging area. */
	if (addr != ZX_RESCUE_ADDR || !size || size > ZX_RESCUE_MAX)
		return -EINVAL;

	fit = map_sysmem(addr, size);

	/* Hashing can yield; protect the FIT before validating any of its data. */
	if (lmb_get_free_size(addr) < size) {
		ret = -EBUSY;
		goto unmap;
	}
	ret = lmb_alloc_mem(LMB_MEM_ALLOC_ADDR, 0, &base, size, LMB_NONE);
	if (ret)
		goto unmap;
	ret = zx_rescue_check(fit, size, &payload);
	if (ret) {
		printf("zxrescue: FIT validation failed (%d)\n", ret);
		goto release_fit;
	}

#if IS_ENABLED(CONFIG_CMD_HTTPD)
	/* Stop DMA before boot preparation, retaining lwIP's netif and refcount. */
	if (from_http) {
		struct udevice *dev = eth_get_dev();

		if (!dev || !eth_is_active(dev)) {
			ret = -ENETDOWN;
			goto release_fit;
		}
		eth_halt();
		network_dev = dev;
	}
#endif

	/* Snapshot after stop, so restoring it cannot resurrect a DMA allocation. */
	if (!alist_init(&saved, sizeof(struct lmb_region), lmb->used_mem.count)) {
		ret = -ENOMEM;
		goto release_fit;
	}
	saved.count = lmb->used_mem.count;
	if (saved.count)
		memcpy(saved.data, lmb->used_mem.data,
		       saved.count * sizeof(struct lmb_region));
	ret = zx_rescue_prepare(&payload);
	if (!ret) {
		puts("Recovery FIT validated; starting Linux from RAM...\n");
		ret = zx_rescue_boot(&payload);
	}
	alist_uninit(&lmb->used_mem);
	lmb->used_mem = saved;
release_fit:
	/* The saved list includes this reservation; return it before networking. */
	if (lmb_free(base, size, LMB_NONE)) {
		puts("Cannot release the recovery FIT reservation\n");
		if (!ret)
			ret = -EIO;
	}
unmap:
	if (payload.fdt_alloc)
		free(payload.fdt_alloc);
	unmap_sysmem(fit);
#if IS_ENABLED(CONFIG_CMD_HTTPD)
	if (network_dev) {
		int net_ret;

		/* eth_init() may rotate devices or mask a driver's start failure. */
		eth_set_dev(network_dev);
		net_ret = eth_start_udev(network_dev);
		if (net_ret < 0 || eth_get_dev() != network_dev ||
		    !eth_is_active(network_dev)) {
			if (net_ret >= 0)
				net_ret = -ENETDOWN;
			printf("Cannot restart recovery Ethernet: %d\n", net_ret);
			if (!ret)
				ret = net_ret;
		}
	}
#endif
	return ret;
}

#if IS_ENABLED(CONFIG_CMD_HTTPD)
int board_httpd_boot_uploaded(ulong addr, size_t size)
{
	int ret = zx_rescue_run(addr, size, true);

	if (ret)
		printf("Web recovery failed: %d; upload another initramfs FIT\n", ret);
	return ret;
}
#endif

static int do_zxrescue(struct cmd_tbl *cmdtp, int flag, int argc,
		       char *const argv[])
{
	ulong size, maxsize = ZX_RESCUE_MAX;
	phys_size_t free_size;
	int ret;

	puts("Serial recovery: send the SK-D840N ZWRT initramfs .itb.\n"
	     "Linux will boot from RAM; flash is not modified by this command.\n");
	free_size = lmb_get_free_size(ZX_RESCUE_ADDR);
	if (free_size < maxsize)
		maxsize = ALIGN_DOWN(free_size, ARCH_DMA_MINALIGN);
	if (!maxsize) {
		printf("Serial recovery failed: no free RAM at 0x%lx\n",
		       ZX_RESCUE_ADDR);
		return CMD_RET_FAILURE;
	}
	ret = ymodem_receive(ZX_RESCUE_ADDR, maxsize, &size);
	if (!ret)
		ret = zx_rescue_run(ZX_RESCUE_ADDR, size, false);
	if (!ret)
		return CMD_RET_SUCCESS;
	image_load_addr = 0;
	env_set_hex("filesize", 0);
	printf("Serial recovery failed: %d; returning to the console\n", ret);
	return CMD_RET_FAILURE;
}

U_BOOT_CMD(zxrescue, 1, 0, do_zxrescue,
	   "receive and RAM-boot a validated SK-D840N recovery FIT over YMODEM",
	   "\nSend the ZWRT initramfs .itb using YMODEM at the current baudrate.\n"
	   "The receive address and limit are printed before transfer.\n"
	   "Both built-in initramfs and a FIT ramdisk are supported.");
