/*
 * p3spl: minimal P3 first-stage (SPL) skeleton for SK-D840N / ZX279133.
 *
 * OFFLINE SKELETON ONLY. It is built and statically checked in CI, never
 * written to NAND: the BootROM's extra header validation rules are unknown.
 *
 * Register sequences are transcribed from the stock SPL disassembly
 * (docs/SK-D840N/sk-d840n-p3-admission.md):
 *   - SFC/NAND path (5.12): instruction-level faithful
 *   - PLL field-write 0x4d24 / 0x24a8 (5.8, 5.9): instruction-level faithful
 *   - DDR3 reset 0x92ec (5.8): documented writes only (see TODO)
 *   - DDR PHY 0x7c60 five stages (5.13): documented register-level sequence
 *     (TODO: bit-exact transcription of 0x7c60-0x81a4 from the CI artifact)
 *   - jump to the stock second stage at 0x88000000, matching the stock
 *     non-secure path (0x4bb0 -> 0x1fb0/0x1fa0: plain br x0)
 */

typedef unsigned char       u8;
typedef unsigned int        u32;
typedef unsigned long long  u64;

#define STRAP_REG           0x10e10170u
#define SFC_BASE            0x10d0f000u
#define SFC_CLK_0C          0x10e2000cu
#define SFC_CLK_10          0x10e20010u

#define STAGE2_NAND_OFFSET  0x20000u
#define STAGE2_LOAD_ADDR    0x88000000u
#define STAGE2_LENGTH       0x180000u

static inline u32 rd32(u32 addr)
{
    return *(volatile u32 *)(u64)addr;
}

static inline void wr32(u32 addr, u32 val)
{
    *(volatile u32 *)(u64)addr = val;
}

static inline void or32(u32 addr, u32 val)
{
    wr32(addr, rd32(addr) | val);
}

static inline void and32(u32 addr, u32 val)
{
    wr32(addr, rd32(addr) & val);
}

static void delay_ms(u32 ms)
{
    u64 freq, start, now, ticks;

    __asm__ volatile ("mrs %0, cntfrq_el0" : "=r"(freq));
    if (freq == 0)
        freq = 25000000ull;             /* stock blob uses 25 MHz */
    ticks = (freq / 1000ull) * ms;
    __asm__ volatile ("mrs %0, cntpct_el0" : "=r"(start));
    do {
        __asm__ volatile ("mrs %0, cntpct_el0" : "=r"(now));
    } while ((now - start) < ticks);
}

static void __attribute__((noreturn)) halt(void)
{
    for (;;)
        __asm__ volatile ("wfi");
}

static void __attribute__((noreturn)) jump_to(u32 addr)
{
    __asm__ volatile ("br %0" :: "r"((u64)addr));
    __builtin_unreachable();
}

/* ------------------------------------------------------------------ */
/* SFC / NAND read path (stock 0x1a8c-0x1e98, section 5.12)           */
/* ------------------------------------------------------------------ */

/* Command table at stock 0x9b80: 6 bytes per entry. */
static const u8 sfc_cmd_table[4][6] = {
    { 0x03, 0x01, 0x01, 0x01, 0x01, 0x01 },     /* op0: read from cache */
    { 0x13, 0x01, 0x02, 0x00, 0x00, 0x00 },     /* op1: page read       */
    { 0x0f, 0x01, 0x00, 0x01, 0x00, 0x00 },     /* op2: read status     */
    { 0xff, 0x00, 0x00, 0x00, 0x00, 0x00 },     /* op3: reset           */
};

#define SFC_CMD_RD_CACHE    0u
#define SFC_CMD_PAGE_RD     1u
#define SFC_CMD_STATUS      2u
#define SFC_CMD_RESET       3u

static void sfc_cmd(u32 op, void *buf, u32 addr, u32 nbytes)
{
    const u8 *e = sfc_cmd_table[op];

    if (!(rd32(SFC_BASE + 0x08) & 0x2u))
        or32(SFC_BASE + 0x08, 0x1u);

    wr32(SFC_BASE + 0x14, ((u32)e[2] << 5) | ((u32)e[5] << 12));
    wr32(SFC_BASE + 0x18, nbytes ? nbytes - 1u : 0u);
    wr32(SFC_BASE + 0x1c, addr);
    wr32(SFC_BASE + 0x20, (u32)e[0]);
    wr32(SFC_BASE + 0x10, ((u32)e[4] << 2) | ((u32)e[1] << 4) |
                          ((u32)e[3] << 1));
    or32(SFC_BASE + 0x0c, 0x1c000u);

    while (rd32(SFC_BASE + 0x34) & 0x1f00u)
        ;

    wr32(SFC_BASE + 0x30, 0x3fu);
    or32(SFC_BASE + 0x04, 0x1u);

    if (buf) {
        u32 words = (nbytes >> 2) + ((nbytes & 3u) ? 1u : 0u);
        u32 *p = (u32 *)buf;
        u32 i;

        for (i = 0; i < words; i++) {
            while (!(rd32(SFC_BASE + 0x34) & 0x1f00u))
                ;
            p[i] = rd32(SFC_BASE + 0x38);
        }
    }

    while (!(rd32(SFC_BASE + 0x2c) & 0x1u))
        ;
}

static void sfc_poll(void)
{
    u32 st = 0x0f;
    u32 tries = 0x186a1u;

    do {
        sfc_cmd(SFC_CMD_STATUS, &st, 0xc0u, 1u);
        delay_ms(10);
        if (--tries == 0)
            break;
    } while (st & 0x1u);
}

static void sfc_init(void)
{
    or32(SFC_BASE + 0x08, 0x1u);
    while (!(rd32(SFC_BASE + 0x08) & 0x2u))
        ;
    and32(SFC_BASE + 0x24, ~0x30000u);
    or32(SFC_BASE + 0x24, 0x10000u);
    sfc_cmd(SFC_CMD_RESET, 0, 0, 0);
    sfc_poll();
}

static void sfc_clk_enable(void)
{
    wr32(SFC_CLK_0C, (rd32(SFC_CLK_0C) & 0xffffffu) | 0x55000000u);
    wr32(SFC_CLK_10, (rd32(SFC_CLK_10) & ~0xfu) | 0x5u);
}

struct nand_ctx {
    u32 col_mode;       /* ctx[0]: column offset mode (forced 1 at 2 KiB) */
    u32 block_pages;    /* ctx[4]: pages per block (0x40) */
    u32 shift;          /* ctx[8]: log2(page size) */
    u32 page_size;      /* ctx[12]: page size in bytes */
};

static void nand_read_page(const struct nand_ctx *c, u32 page, void *buf)
{
    u32 col = 0;

    sfc_cmd(SFC_CMD_PAGE_RD, 0, page, 0);
    sfc_poll();
    if (c->col_mode && (((page >> 6) & 1u) != 0))   /* odd block: col 0x1000 */
        col = 0x1000u;
    sfc_cmd(SFC_CMD_RD_CACHE, buf, col, c->page_size);
}

static void nand_read_spare_byte(const struct nand_ctx *c, u32 page, u32 *out)
{
    u32 col = c->page_size;

    sfc_cmd(SFC_CMD_PAGE_RD, 0, page, 0);
    sfc_poll();
    if (c->col_mode) {
        u32 blk = page >> 6;
        col = ((blk & 1u) == 0) ? c->page_size : (c->page_size | 0x1000u);
    }
    *out = 0;
    sfc_cmd(SFC_CMD_RD_CACHE, out, col, 1u);
}

static int nand_is_bad_block(const struct nand_ctx *c, u32 page)
{
    u32 b = 0;

    nand_read_spare_byte(c, page, &b);
    if ((b & 0xffu) != 0xffu)
        return 1;
    b = 0;
    nand_read_spare_byte(c, page + 1u, &b);
    return ((b & 0xffu) != 0xffu) ? 1 : 0;
}

static void nand_read_seq(const struct nand_ctx *c, u32 page, u32 len, void *buf)
{
    u32 count = len >> c->shift;
    u8 *p = (u8 *)buf;
    u32 copied = 0;

    while (copied < count) {
        if ((page & (c->block_pages - 1u)) == 0) {
            if (nand_is_bad_block(c, page)) {
                page += c->block_pages;     /* skip bad block, no data */
                continue;
            }
        }
        nand_read_page(c, page, p);
        page++;
        copied++;
        p += c->page_size;
    }
}

/* stock 0x1e98: offset, buf, len */
static void nand_read(u32 offset, void *buf, u32 len)
{
    struct nand_ctx c;
    u32 strap = rd32(STRAP_REG);
    u32 b = (strap >> 4) & 0x3u;

    c.col_mode = (strap >> 12) & 0x1u;
    c.block_pages = 0x40u;
    c.shift = b ? (b + 0xau) : 9u;
    c.page_size = 0x200u << (c.shift - 9u);

    if (len & (c.page_size - 1u))
        len = (len + c.page_size) & ~(c.page_size - 1u);

    sfc_init();

    if (c.page_size == 0x800u)
        c.col_mode = 1u;

    nand_read_seq(&c, offset >> c.shift, len, buf);
}

/* ------------------------------------------------------------------ */
/* PLL (stock 0x4d24 / 0x24a8 / 0x9428 / 0x7c44, sections 5.8-5.9)    */
/* ------------------------------------------------------------------ */

/* stock 0x4d24: field write on a PLL register pair (base, base+4). */
static void pll_field_write(u32 base, u32 w1, u32 w2, u32 w3, u32 w4)
{
    volatile u32 *r = (volatile u32 *)(u64)base;

    r[1] |= 0x10000000u;
    r[0] |= 0x20000000u;
    r[0] &= 0xefffffffu;
    r[0] = (r[0] & 0xfc0fffffu) | (w1 << 20);
    r[0] = (r[0] & 0xfff000ffu) | (w2 << 8);
    if (w3)
        r[0] = (r[0] & 0xffffff8fu) | (w3 << 4);
    if (w4)
        r[0] = (r[0] & 0xfffffff8u) | w4;
    r[1] &= ~0x04000000u;
    r[1] &= ~0x02000000u;
    r[1] &= ~0x01000000u;
    r[1] &= 0xff000000u;
    r[1] &= 0xefffffffu;
    while (!(r[0] & 0x40000000u))
        ;
}

/* stock 0x24a8: CRPM/PLL control block. */
static void crpm_control(void)
{
    or32(0x10e10000u, 0x3u);

    or32(0x10e10004u, 0x70u);
    or32(0x10e10004u, 0x7u);

    or32(0x10e10008u, 0x3000u);
    or32(0x10e10008u, 0x700u);
    or32(0x10e10008u, 0x10u);
    or32(0x10e10008u, 0x1u);

    and32(0x10e1000cu, ~0x10000000u);
    or32(0x10e1000cu, 0x7000000u);
    or32(0x10e1000cu, 0x700000u);
    or32(0x10e1000cu, 0x10000u);
    or32(0x10e1000cu, 0x2000u);
    or32(0x10e1000cu, 0x1000u);
    and32(0x10e1000cu, ~0x200u);
    or32(0x10e1000cu, 0x100u);
    or32(0x10e1000cu, 0x70u);
    or32(0x10e1000cu, 0x7u);

    and32(0x10e10010u, ~0x30u);
    or32(0x10e10010u, 0x1u);
}

/* stock 0x9428 (also reached via 0x952c): 1000 MHz CPU PLL. */
static void pll_init(void)
{
    pll_field_write(0x10e10080u, 1u, 0x50u, 2u, 1u);

    and32(0x10e10080u, ~0x10000000u);
    and32(0x10e10090u, ~0x10000000u);
    and32(0x10e100a0u, ~0x10000000u);
    and32(0x10e100b0u, ~0x10000000u);
    and32(0x10e100c0u, ~0x10000000u);

    while (!(rd32(0x10e10080u) & 0x40000000u))
        ;
    while (!(rd32(0x10e10090u) & 0x40000000u))
        ;
    while (!(rd32(0x10e100a0u) & 0x40000000u))
        ;
    while (!(rd32(0x10e100b0u) & 0x40000000u))
        ;
    while (!(rd32(0x10e100c0u) & 0x40000000u))
        ;

    crpm_control();

    /* stock 0x94dc..0x9520: repeat the key CRPM enables after 0x24a8 */
    or32(0x10e10000u, 0x3u);
    or32(0x10e10004u, 0x70u);
    or32(0x10e10004u, 0x7u);
    or32(0x10e10008u, 0x700u);
    or32(0x10e10008u, 0x3000u);
}

/* stock 0x91c8, DDR3-1600 case (table value 0x640). */
static void ddr3_pll_1600(void)
{
    pll_field_write(0x10e100b0u, 1u, 0x30u, 3u, 1u);
}

/* ------------------------------------------------------------------ */
/* DDR3 reset / PHY (stock 0x92ec, 0x7c60, sections 5.8 + 5.13)       */
/* ------------------------------------------------------------------ */

/* stock 0x92ec: documented reset writes. TODO: full 0x92ec sequence. */
static void ddr3_reset(void)
{
    wr32(0x0900a110u, 0xc0000000u);
    wr32(0x09008110u, 0xc0000000u);
    wr32(0x09009110u, 0xc0000000u);

    wr32(0x0900a114u, 0xffffffffu);
    wr32(0x09008114u, 0xffffffffu);
    wr32(0x09009114u, 0xffffffffu);

    wr32(0x0900a008u, 0xfu);
    wr32(0x09008008u, 0xfu);
    wr32(0x09009008u, 0xfu);

    wr32(0x14f0901cu, 0x12340000u);
    wr32(0x14f0a01cu, 0x12340000u);
    wr32(0x14f0b01cu, 0x12340000u);
    wr32(0x14f0c01cu, 0x12340000u);
}

/* stock 0x7c60: DDR PHY configuration + training, five stages.
 * Timeout in stock is 50000 * ~1 ms. Returns 0 on success, -1 on timeout. */
static int phy_wait(u32 addr, u32 mask, u32 expect)
{
    u32 n = 50000u;

    while (n--) {
        if ((rd32(addr) & mask) == expect)
            return 0;
        delay_ms(1);
    }
    return -1;
}

static const u32 ddr3_phy_tab[10] = {
    0x46u, 0x1fu, 0x1fu, 1u, 1u, 1u, 0x17u, 0x17u, 6u, 0x640u
};

#define PHY_CTRL        0x09002004u
#define PHY_MISC_B0     0x090020b0u
#define PHY_MISC_B8     0x090020b8u
#define PHY_MISC_A4     0x090020a4u
#define PHY_CFG_2258    0x09002258u
#define PHY_CFG_2358    0x09002358u
#define PHY_CFG_23f8    0x090023f8u
#define PHY_CFG_24f8    0x090024f8u
#define PHY_STAT_174    0x09002174u
#define PHY_STAT_158    0x09002158u
#define PHY_STAT_1c4    0x090021c4u

static int ddr_phy_init(u32 flags)
{
    const u32 *tab = ddr3_phy_tab;
    u32 hi = 0x40000000u;

    /* Stage 1: configuration load */
    wr32(PHY_CTRL, (rd32(PHY_CTRL) & 0xff8000ffu) | (tab[0] << 8));
    wr32(PHY_CFG_2258, (rd32(PHY_CFG_2258) & 0x80ffffffu) | (tab[1] << 24));
    wr32(PHY_CFG_2358, (rd32(PHY_CFG_2358) & 0x80ffffffu) | (tab[2] << 24));
    and32(PHY_MISC_B0, ~0x1u);

    and32(PHY_CTRL, ~0xc0u);
    or32(PHY_CTRL, 0x80u);
    if ((tab[3] & 1u) != 0)
        hi |= 0x00040000u;
    if ((tab[3] & 2u) != 0)
        hi |= 0x00400000u;
    if ((tab[3] & 4u) != 0)
        hi |= 0x02000000u;
    wr32(PHY_CTRL, (rd32(PHY_CTRL) & ~0x024c0000u) | hi);
    or32(PHY_CTRL, 0x10u);
    if (phy_wait(PHY_STAT_174, 0xffff0000u,
                 (flags & 0x8u) ? 0x00010000u : 0x00030000u) < 0)
        return -1;
    if (((rd32(PHY_STAT_174) >> 16) != 1u) &&
        ((rd32(PHY_STAT_174) >> 16) != 3u))
        return -1;

    /* Stage 2: PHY reset / release */
    and32(PHY_CTRL, ~0x10u);
    and32(PHY_CTRL, ~0xc0u);
    or32(PHY_MISC_B8, 0x1u);
    wr32(PHY_CTRL, (rd32(PHY_CTRL) & ~0x0cu) | 0x8u);
    or32(PHY_CTRL, 0x1u);
    if (phy_wait(PHY_STAT_174, 0x400u, 0x400u) < 0)
        return -1;
    {
        u32 want = (flags & 0x8u) ? 1u : 3u;
        u32 st = rd32(PHY_STAT_174);
        if ((st & 0xffu) != want || (st & 0x200u) != 0)
            return -1;
    }

    /* Stage 3: training parameters */
    and32(PHY_CTRL, ~0x1u);
    and32(PHY_MISC_B8, ~0x1u);
    wr32(PHY_MISC_A4, (rd32(PHY_MISC_A4) & ~0x300u) | 0x200u);
    or32(PHY_MISC_B8, 0x1u);
    wr32(PHY_CFG_23f8, (rd32(PHY_CFG_23f8) & 0x00ffffffu) | (0x1fu << 24));
    if (flags & 0x10u)
        wr32(PHY_CFG_24f8, (rd32(PHY_CFG_24f8) & 0x00ffffffu) | (0x1fu << 24));
    or32(PHY_MISC_A4, 0x1u);
    if (phy_wait(PHY_STAT_158, 0x1u, 0x1u) < 0)
        return -1;
    if ((rd32(PHY_STAT_1c4) & 0x7fc0000u) != 0)
        return -1;

    /* Stage 4: training start */
    and32(PHY_MISC_A4, ~0x301u);
    and32(PHY_MISC_B8, ~0x1u);
    or32(PHY_MISC_B0, 0x100u);
    wr32(PHY_MISC_B0, (rd32(PHY_MISC_B0) & ~0xc0u) | 0x80u);
    and32(PHY_MISC_B0, ~0x10u);
    or32(PHY_MISC_B0, 0x1u);
    or32(PHY_MISC_B0, 0x2000000u);
    or32(PHY_MISC_B0, 0x2u);
    if (phy_wait(PHY_STAT_158, 0x40u, 0x40u) < 0)
        return -1;
    if (phy_wait(PHY_STAT_158, 0x80u, 0x80u) < 0)
        return -1;
    if ((rd32(PHY_STAT_158) & 0x0eu) != 0)
        return -1;

    /* Stage 5: finish */
    and32(PHY_MISC_B0, ~0x2u);
    and32(PHY_MISC_B0, ~0x10u);
    and32(PHY_MISC_B0, ~0xc0u);
    and32(PHY_MISC_B8, ~0x1u);
    return 0;
}

/* ------------------------------------------------------------------ */
/* Entry                                                              */
/* ------------------------------------------------------------------ */

void spl_main(void)
{
    u32 strap = rd32(STRAP_REG);
    u32 mode = strap & 0x3u;

    switch (mode) {
    case 1:
    case 3:
        break;      /* load path; this board is mode 3 (strap 0x00010013) */
    case 0:
        /* stock: debug / XMODEM recovery path (0x2ea0) - not in skeleton */
        halt();
    default:
        /* stock: prints "bootloader err!!!" and enters debug path */
        halt();
    }

    pll_init();
    ddr3_reset();
    ddr3_pll_1600();
    if (ddr_phy_init(0) != 0)
        halt();

    sfc_clk_enable();
    nand_read(STAGE2_NAND_OFFSET, (void *)(u64)STAGE2_LOAD_ADDR,
              STAGE2_LENGTH);

    jump_to(STAGE2_LOAD_ADDR);
}
