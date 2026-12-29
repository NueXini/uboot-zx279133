/*
 * p3spl: minimal P3 first-stage (SPL) for SK-D840N / ZX279133.
 *
 * OFFLINE ONLY. It is built and statically checked in CI, never written to
 * NAND: the BootROM's extra header validation rules are unknown.
 *
 * Register sequences are transcribed bit-exactly from the stock SPL
 * disassembly (docs/SK-D840N/sk-d840n-p3-admission.md):
 *   - SFC/NAND path (5.12): instruction-level faithful
 *   - PLL field-write 0x4d24 / 0x4ed8 / 0x24a8 / 0x9428 (5.8, 5.9):
 *     instruction-level faithful
 *   - DDR3 reset 0x92ec (5.8): instruction-level faithful
 *   - DDR3 PLL dispatch 0x91c8 with all six modes (5.9): faithful
 *   - DDR PHY 0x7c60 five stages (5.13): instruction-level faithful
 *   - DDR training 0x81a4 (5.13, 5.15): instruction-level faithful
 *   - entry 0x936c: ddr3_init(width) then ddr3_reset()
 *   - jump to the stock second stage at 0x88000000, matching the stock
 *     non-secure path (0x4bb0 -> 0x1fb0/0x1fa0: plain br x0)
 */

typedef unsigned char       u8;
typedef unsigned short      u16;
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
/* PLL (stock 0x4d24 / 0x4ed8 / 0x24a8 / 0x9428, sections 5.8-5.9)    */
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

/* stock 0x4ed8: field write with 24-bit fractional field in base+4. */
static void pll_field_write_frac(u32 base, u32 w1, u32 w2, u32 w3,
                                 u32 w4, u32 w5)
{
    volatile u32 *r = (volatile u32 *)(u64)base;

    r[1] |= 0x10000000u;
    r[0] &= 0xdfffffffu;
    r[0] &= 0xefffffffu;
    r[0] = (r[0] & 0xfc0fffffu) | (w1 << 20);
    r[0] = (r[0] & 0xfff000ffu) | (w2 << 8);
    r[0] = (r[0] & 0xffffff8fu) | (w4 << 4);
    r[0] = (r[0] & 0xfffffff8u) | w5;
    r[1] &= ~0x04000000u;
    r[1] &= ~0x02000000u;
    r[1] &= ~0x01000000u;
    r[1] &= 0xff000000u;
    r[1] |= w3;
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

/* ------------------------------------------------------------------ */
/* DDR3 reset / PHY (stock 0x92ec, 0x7c60, sections 5.8 + 5.13)       */
/* ------------------------------------------------------------------ */

/* stock 0x92ec: DDR3 controller reset writes. */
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

/* Wait until (rd32(addr) & mask) == expect; stock uses 50000 * 1 ms. */
static int phy_wait(u32 addr, u32 mask, u32 expect)
{
    u32 n = 0;

    for (;;) {
        if ((rd32(addr) & mask) == expect)
            return 0;
        delay_ms(1);
        n++;
        if (n > 50000u)
            return -1;
    }
}

/* Stock 0x9bc4 table. Writable because 0x81a4 bumps [0] by 0x20 on retry. */
static u32 ddr3_phy_tab[10] = {
    0x46u, 0x1fu, 0x1fu, 1u, 1u, 1u, 0x17u, 0x17u, 6u, 0x640u
};

#define PHY_CTRL        0x09002004u
#define PHY_MISC_A4     0x090020a4u
#define PHY_MISC_B0     0x090020b0u
#define PHY_MISC_B8     0x090020b8u
#define PHY_STAT_158    0x09002158u
#define PHY_STAT_174    0x09002174u
#define PHY_STAT_1c4    0x090021c4u
#define PHY_CFG_2258    0x09002258u
#define PHY_CFG_2358    0x09002358u

/* stock 0x7c60: DDR PHY configuration + training, five stages.
 * Returns 0 on success, -1 on timeout / check failure. */
static int ddr_phy_init(u32 flags)
{
    u32 *tab = ddr3_phy_tab;

    /* Stage 1: configuration load */
    wr32(PHY_CTRL, (rd32(PHY_CTRL) & 0xff8000ffu) | (tab[0] << 8));
    wr32(PHY_CFG_2258, (rd32(PHY_CFG_2258) & 0x80ffffffu) | (tab[1] << 24));
    wr32(PHY_CFG_2358, (rd32(PHY_CFG_2358) & 0x80ffffffu) | (tab[2] << 24));
    and32(PHY_MISC_B0, ~0x1u);

    wr32(PHY_CTRL, (rd32(PHY_CTRL) & 0xffffff3fu) | 0x80u);
    switch (tab[3]) {
    case 0:
        wr32(PHY_CTRL, (rd32(PHY_CTRL) & 0xffffu) | 0x40000000u);
        break;
    case 1:
        wr32(PHY_CTRL, (rd32(PHY_CTRL) & 0xffffu) | 0x40040000u);
        break;
    case 2:
        wr32(PHY_CTRL, (rd32(PHY_CTRL) & 0xffffu) | 0x40400000u);
        break;
    case 3:
        wr32(PHY_CTRL, (rd32(PHY_CTRL) & 0xffffu) | 0x40440000u);
        break;
    case 4:
        wr32(PHY_CTRL, (rd32(PHY_CTRL) & 0xffffu) | 0x42000000u);
        break;
    case 5:
        wr32(PHY_CTRL, (rd32(PHY_CTRL) & 0xffffu) | 0x42040000u);
        break;
    default:
        break;
    }
    or32(PHY_CTRL, 0x10u);
    if (phy_wait(PHY_STAT_174, 0x01ff0000u,
                 (flags & 0x8u) ? (1u << 16) : (3u << 16)) < 0)
        return -1;

    /* Stage 2: PHY reset / release */
    and32(PHY_CTRL, ~0x10u);
    and32(PHY_CTRL, ~0xc0u);
    or32(PHY_MISC_B8, 0x1u);
    wr32(PHY_CTRL, (rd32(PHY_CTRL) & ~0xcu) | 0x8u);
    or32(PHY_CTRL, 0x1u);
    if (phy_wait(PHY_STAT_174, 0x400u, 0x400u) < 0)
        return -1;
    if (phy_wait(PHY_STAT_174, 0xffu, (flags & 0x8u) ? 1u : 3u) < 0)
        return -1;
    if (rd32(PHY_STAT_174) & 0x200u)
        return -1;

    /* Stage 3: training parameters */
    and32(PHY_CTRL, ~0x1u);
    and32(PHY_MISC_B8, ~0x1u);
    wr32(PHY_MISC_A4, (rd32(PHY_MISC_A4) & 0xfffffcffu) | 0x200u);
    or32(PHY_MISC_B8, 0x1u);
    wr32(PHY_CFG_2258, (rd32(PHY_CFG_2258) & 0x80ffffffu) | 0x1f000000u);
    if (flags & 0x10u)
        wr32(PHY_CFG_2358, (rd32(PHY_CFG_2358) & 0x80ffffffu) | 0x1f000000u);
    or32(PHY_MISC_A4, 0x1u);
    if (phy_wait(PHY_STAT_158, 0x1u, 0x1u) < 0)
        return -1;
    if (rd32(PHY_STAT_1c4) & 0x7fc0000u)
        return -1;

    /* Stage 4: training start */
    and32(PHY_MISC_A4, ~0x1u);
    and32(PHY_MISC_A4, ~0x40u);
    and32(PHY_MISC_A4, ~0x300u);
    and32(PHY_MISC_B8, ~0x1u);
    or32(PHY_MISC_B0, 0x100u);
    wr32(PHY_MISC_B0, (rd32(PHY_MISC_B0) & 0xffffff3fu) | 0x80u);
    or32(PHY_MISC_B8, 0x1u);
    and32(PHY_MISC_B0, ~0x10u);
    or32(PHY_MISC_B0, 0x1u);
    or32(PHY_MISC_B0, 0x2000000u);
    or32(PHY_MISC_B0, 0x2u);
    if (phy_wait(PHY_STAT_158, 0x40u, 0x40u) < 0)
        return -1;
    if (phy_wait(PHY_STAT_158, 0x80u, 0x80u) < 0)
        return -1;
    if (rd32(PHY_STAT_158) & 0x0eu)
        return -1;

    /* Stage 5: finish */
    and32(PHY_MISC_B0, ~0x2u);
    and32(PHY_MISC_B0, ~0x10u);
    and32(PHY_MISC_B0, ~0xc0u);
    and32(PHY_MISC_B8, ~0x1u);
    return 0;
}

/* ------------------------------------------------------------------ */
/* DDR training (stock 0x81a4, section 5.13)                          */
/* ------------------------------------------------------------------ */

/*
 * Stock 0x81a4 keeps its register values in a 384-byte stack frame and
 * writes them to 0x0900xxxx in a fixed order at the end. cfg[] mirrors
 * that frame by byte offset: cfg[off / 4] == *(u32 *)(x29 + off).
 */
static int ddr_train(u32 mode, u32 flags)
{
    static const struct { u16 off; u32 reg; } regmap[] = {
        { 104, 0x09000000u }, { 108, 0x09000010u }, { 112, 0x09000014u },
        { 116, 0x09000030u }, { 120, 0x09000034u }, { 124, 0x09000038u },
        { 128, 0x09000050u }, { 132, 0x09000060u }, { 136, 0x09000064u },
        { 140, 0x090000d0u }, { 144, 0x090000d4u }, { 148, 0x090000dcu },
        { 152, 0x090000e0u }, { 156, 0x090000e4u }, { 160, 0x09000100u },
        { 164, 0x09000104u }, { 168, 0x09000108u }, { 172, 0x0900010cu },
        { 176, 0x09000110u }, { 180, 0x09000114u }, { 184, 0x09000120u },
        { 188, 0x09000180u }, { 192, 0x09000184u }, { 196, 0x09000190u },
        { 200, 0x09000194u }, { 204, 0x09000198u }, { 208, 0x090001a0u },
        { 212, 0x090001a4u }, { 216, 0x090001a8u }, { 220, 0x090001b0u },
        { 224, 0x09000204u }, { 228, 0x09000208u }, { 232, 0x0900020cu },
        { 236, 0x09000210u }, { 240, 0x09000214u }, { 244, 0x09000218u },
        { 248, 0x09000240u }, { 252, 0x09000244u }, { 256, 0x09000250u },
        { 260, 0x09000254u }, { 264, 0x0900025cu }, { 268, 0x09000264u },
        { 272, 0x0900026cu }, { 276, 0x09000300u }, { 280, 0x09000304u },
        { 284, 0x0900030cu }, { 288, 0x09000320u }, { 292, 0x09000400u },
        { 296, 0x09000404u }, { 300, 0x090004b4u }, { 304, 0x09000564u },
        { 308, 0x09000408u }, { 312, 0x090004b8u }, { 316, 0x09000568u },
        { 320, 0x09000490u }, { 324, 0x09000540u }, { 328, 0x090005f0u },
        { 332, 0x09000494u }, { 336, 0x09000544u }, { 340, 0x090005f4u },
        { 344, 0x09000498u }, { 348, 0x09000548u }, { 352, 0x090005f8u },
        { 356, 0x0900049cu }, { 360, 0x0900054cu }, { 364, 0x090005fcu },
        { 368, 0x090004a0u }, { 372, 0x09000550u }, { 376, 0x09000600u },
    };
    u32 cfg[96];
    u32 i;
    u32 tab4, tab5, tab6, tab7, tab8;

#define C(off) cfg[(off) >> 2]

    for (i = 0; i < 96u; i++)
        cfg[i] = 0u;

    and32(0x10e10060u, ~1u);
    delay_ms(5);
    or32(0x10e10060u, 1u);
    or32(0x09004000u, 1u);

    C(104) = (flags & 0x8u) ? 0x41041401u : 0x81040401u;
    C(108) = 0x10u;
    C(120) = 0x400010u;
    C(124) = 3u;
    C(128) = 0x210000u;
    C(204) = 0x07000000u;
    C(208) = 0x80400003u;
    C(216) = 0x80000000u;
    if (flags & 0x8u) {
        C(224) = 0x00070707u;
        C(232) = 0x1f000000u;
        C(236) = 0x1f1fu;
        C(240) = 0x06060606u;
        C(244) = 0x06060606u;
    } else {
        C(224) = 0x00080808u;
        C(236) = 0x1f1fu;
        C(240) = 0x07070707u;
        C(244) = 0x07070707u;
    }
    C(264) = 0x0f000001u;
    C(268) = 0x0f00007fu;
    C(272) = 0x0f00007fu;
    C(292) = 1u;
    C(296) = 0x00f01020u;
    C(300) = 0x00f01020u;
    C(304) = 0x00f01020u;
    C(308) = 0x1020u;
    C(312) = 0x1020u;
    C(316) = 0x1020u;
    C(320) = 1u;
    C(324) = 1u;
    C(328) = 1u;

    switch (mode) {
    case 0x855:
        C(88) = 3u; C(92) = 0xau; C(96) = 0xeu;
        C(136) = 0x007c008du; C(140) = 0x00020107u; C(144) = 0x006a0000u;
        C(148) = 0x01240000u; C(152) = 0x00280000u; C(156) = 0x00100000u;
        C(160) = 0x0f131b12u; C(164) = 0x000d0419u; C(168) = 0x0507050bu;
        C(172) = 0x2008u; C(176) = 0x07020407u; C(180) = 0x06060403u;
        C(184) = 0x807u; C(188) = 0x00ab002bu;
        C(192) = 0x100u; C(196) = 0x06050003u; C(200) = 0x00030404u;
        C(248) = 0x06000610u; C(252) = 1u; C(256) = 0x1f05u; C(260) = 0x80u;
        break;
    case 0x74a:
        C(88) = 3u; C(92) = 9u; C(96) = 0xdu;
        C(136) = 0x006d007bu; C(140) = 0x000200e7u; C(144) = 0x005c0000u;
        C(148) = 0x0f140000u; C(152) = 0x00200000u; C(156) = 0x00100000u;
        C(160) = 0x0e111b10u; C(164) = 0x000c0417u; C(168) = 0x0507050bu;
        C(172) = 0x2007u; C(176) = 0x07020307u; C(180) = 0x05050303u;
        C(184) = 0x806u; C(188) = 0x00960026u;
        C(192) = 0x100u; C(196) = 0x06050003u; C(200) = 0x00030404u;
        C(248) = 0x06000610u; C(252) = 1u; C(256) = 0x1f05u; C(260) = 0x80u;
        break;
    case 0x640:
        C(88) = 3u; C(92) = 8u; C(96) = 0xbu;
        C(136) = 0x005d006au; C(140) = 0x000200c6u; C(144) = 0x00500000u;
        C(148) = 0x0d700000u; C(152) = 0x00180000u; C(156) = 0x00100000u;
        C(160) = 0x0c101b0eu; C(164) = 0x000a0314u; C(168) = 0x0406050au;
        C(172) = 0x2006u; C(176) = 0x06020306u; C(180) = 0x04040302u;
        C(184) = 0x805u; C(188) = 0x00800020u;
        C(192) = 0x100u; C(196) = 0x06040002u; C(200) = 0x00030404u;
        C(248) = 0x0600060cu; C(252) = 1u; C(256) = 0x1f05u; C(260) = 0x80u;
        break;
    case 0x535:
        C(92) = 7u; C(96) = 9u;
        C(136) = 0x004e0058u; C(140) = 0x000200a5u; C(144) = 0x00420000u;
        C(148) = 0x0b500000u; C(152) = 0x00100000u; C(156) = 0x00100000u;
        C(160) = 0x0b0f1b0cu; C(164) = 0x00080311u; C(168) = 0x0405040au;
        C(172) = 0x2006u; C(176) = 0x05020305u; C(180) = 0x04040302u;
        C(184) = 0x804u; C(188) = 0x00800020u;
        C(192) = 0x100u; C(196) = 0x06030002u; C(200) = 0x00030404u;
        C(248) = 0x06000608u; C(252) = 1u; C(256) = 0x1f05u; C(260) = 0x80u;
        break;
    case 0x42a:
        C(92) = 6u; C(96) = 7u;
        C(136) = 0x003e0047u; C(140) = 0x00020084u; C(144) = 0x00360000u;
        C(148) = 0x09300000u; C(152) = 0x00080000u; C(156) = 0x00100000u;
        C(160) = 0x090e1b0au; C(164) = 0x0007020eu; C(168) = 0x03040409u;
        C(172) = 0x2007u; C(176) = 0x04020304u; C(180) = 0x03030202u;
        C(184) = 0x804u; C(188) = 0x00800020u;
        C(192) = 0x100u; C(196) = 0x06020001u; C(200) = 0x00030404u;
        C(248) = 0x06000604u; C(252) = 1u; C(256) = 0x1f05u; C(260) = 0x80u;
        break;
    case 0x320:
        C(92) = 5u; C(96) = 6u;
        C(136) = 0x002e0035u; C(140) = 0x00020063u; C(144) = 0x00280000u;
        C(148) = 0x05200000u; C(156) = 0x00100000u;
        C(160) = 0x080a1b08u; C(164) = 0x0005020bu; C(168) = 0x0303040au;
        C(172) = 0x2006u; C(176) = 0x03020203u; C(180) = 0x03030202u;
        C(184) = 0x803u; C(188) = 0x00800020u;
        C(192) = 0x100u; C(196) = 0x06010001u; C(200) = 0x00030404u;
        C(248) = 0x06000604u; C(252) = 1u; C(256) = 0x1f05u; C(260) = 0x80u;
        break;
    default:
        break;
    }

    C(332) = C(336) = C(340) = 0x01100f03u;
    C(344) = C(348) = C(352) = 0x3ffu;
    C(356) = C(360) = C(364) = 0x01100f03u;
    C(368) = C(372) = C(376) = 0x3ffu;

    tab4 = ddr3_phy_tab[4];
    tab5 = ddr3_phy_tab[5];
    tab6 = ddr3_phy_tab[6];
    tab7 = ddr3_phy_tab[7];
    tab8 = ddr3_phy_tab[8];

    /*
     * Stock reads bss global at 0xa310 (runtime 0x20a310); it is zero in
     * the stock SPL boot path, so the (bss << 1) term is modelled as 0.
     */
    switch (tab4) {
    case 0: break;
    case 1: C(148) |= 0x4u;    break;
    case 2: C(148) |= 0x40u;   break;
    case 3: C(148) |= 0x44u;   break;
    case 4: C(148) |= 0x200u;  break;
    case 5: C(148) |= 0x204u;  break;
    default: break;
    }
    C(152) |= tab5 << 25;

    wr32(0x090020c8u, (rd32(0x090020c8u) & 0xe0ffffffu) | (tab6 << 24));
    wr32(0x090020c8u, (rd32(0x090020c8u) & 0xffe0ffffu) | (tab6 << 16));
    wr32(0x090020c8u, (rd32(0x090020c8u) & 0xffffe0ffu) | (tab6 << 8));
    wr32(0x090020c8u, (rd32(0x090020c8u) & 0xffffffe0u) | tab6);

    wr32(0x09002204u, (rd32(0x09002204u) & 0xe0ffffffu) | (tab7 << 24));
    wr32(0x09002204u, (rd32(0x09002204u) & 0xffe0ffffu) | (tab7 << 16));
    wr32(0x09002204u, (rd32(0x09002204u) & 0xffffe0ffu) | (tab8 << 8));
    if (!(flags & 0x8u)) {
        wr32(0x09002204u, (rd32(0x09002204u) & 0xffffffe0u) | tab8);
        wr32(0x09002304u, (rd32(0x09002304u) & 0xe0ffffffu) | (tab7 << 24));
        wr32(0x09002304u, (rd32(0x09002304u) & 0xffe0ffffu) | (tab7 << 16));
        wr32(0x09002304u, (rd32(0x09002304u) & 0xffffe0ffu) | (tab8 << 8));
        wr32(0x09002304u, (rd32(0x09002304u) & 0xffffffe0u) | tab8);
    } else {
        wr32(0x09002204u, (rd32(0x09002204u) & 0xffffffe0u) | tab8);
    }

    wr32(0x0900201cu, (rd32(0x0900201cu) & 0x87ffffffu) | (C(88) << 27));
    wr32(0x0900201cu, (rd32(0x0900201cu) & 0xff87ffffu) | (C(88) << 19));
    wr32(0x0900201cu, (rd32(0x0900201cu) & 0xffff87ffu) | (C(88) << 11));
    wr32(0x0900201cu, (rd32(0x0900201cu) & 0xffffff87u) | (C(88) << 3));

    wr32(0x09002084u, (rd32(0x09002084u) & 0xfe00ffffu) | 0x10000u);
    wr32(0x09002084u, (rd32(0x09002084u) & 0xfffffe0fu) | 0x10u);
    and32(0x0900208cu, ~0x20u);
    and32(0x0900208cu, ~0x40000u);
    wr32(0x09002000u, (rd32(0x09002000u) & 0xfffe00ffu) |
                      ((flags & 0x8u) ? 0x100u : 0x300u));
    or32(0x09002020u, 0x04000000u);
    wr32(0x09002010u, (rd32(0x09002010u) & 0xc0ffffffu) | (C(92) << 24));
    wr32(0x0900200cu, (rd32(0x0900200cu) & 0xc0ffffffu) | (C(96) << 24));
    wr32(0x09002008u, (rd32(0x09002008u) & 0xc0ffffffu) | (C(100) << 24));

    wr32(0x090020b8u, (rd32(0x090020b8u) & 0xfe0000ffu) | 0xbd00u);
    switch (mode) {
    case 0x855:
        wr32(0x090020b8u, (rd32(0x090020b8u) & 0x3ffffu) | 0x3e7c0000u);
        break;
    case 0x74a:
        wr32(0x090020b8u, (rd32(0x090020b8u) & 0x3ffffu) | 0x36a80000u);
        break;
    case 0x640:
        wr32(0x090020b8u, (rd32(0x090020b8u) & 0x3ffffu) | 0x2ee00000u);
        break;
    case 0x535:
        wr32(0x090020b8u, (rd32(0x090020b8u) & 0x3ffffu) | 0x270c0000u);
        break;
    case 0x42a:
        wr32(0x090020b8u, (rd32(0x090020b8u) & 0x3ffffu) | 0x1f380000u);
        break;
    case 0x320:
        wr32(0x090020b8u, (rd32(0x090020b8u) & 0x3ffffu) | 0x17700000u);
        break;
    default:
        break;
    }

    wr32(0x09002000u, (rd32(0x09002000u) & 0xffffff8fu) | 0x20u);
    or32(0x09004000u, 2u);
    and32(0x09002210u, ~0x800000u);
    if (!(flags & 0x8u))
        and32(0x09002310u, ~0x800000u);
    or32(0x090001b0u, 0x20u);

    if (phy_wait(0x09004004u, 0x01000000u, 0x01000000u) < 0)
        return -1;

    for (i = 0; i < sizeof(regmap) / sizeof(regmap[0]); i++)
        wr32(regmap[i].reg, cfg[regmap[i].off >> 2]);

    delay_ms(20);
    or32(0x09000180u, 0x80000000u);
    or32(0x09004000u, 4u);
    or32(0x09004000u, 0x38u);
    wr32(0x09000320u, 0u);
    wr32(0x090001b0u, 1u);

    if (phy_wait(0x09000004u, 7u, 1u) < 0)
        return -1;

    {
        int r = -1;

        ddr3_phy_tab[0] = 0x46u;
        while (ddr3_phy_tab[0] <= 0xbfu) {
            r = ddr_phy_init(flags);
            if (r == 0)
                break;
            ddr3_phy_tab[0] += 0x20u;
        }
        ddr3_phy_tab[0] = 0x46u;
        and32(0x09000180u, ~0x80000000u);
        wr32(0x09000030u, 0u);
        return r;
    }

#undef C
}

/* ------------------------------------------------------------------ */
/* DDR3 entry (stock 0x91c8 / 0x936c)                                 */
/* ------------------------------------------------------------------ */

/* stock 0x91c8: PLL write for mode, then ddr_train; 2 attempts. */
static int ddr3_init(u32 mode, u32 flags)
{
    int attempt = 1;

    for (;;) {
        switch (mode) {
        case 0x320:
            pll_field_write(0x10e100b0u, 1u, 0x28u, 5u, 1u);
            break;
        case 0x42a:
            pll_field_write_frac(0x10e100b0u, 1u, 0x2au, 0x8f5c28u, 4u, 1u);
            break;
        case 0x535:
            pll_field_write(0x10e100b0u, 1u, 0x28u, 3u, 1u);
            break;
        case 0x640:
            pll_field_write(0x10e100b0u, 1u, 0x30u, 3u, 1u);
            break;
        case 0x74a:
            pll_field_write_frac(0x10e100b0u, 1u, 0x4au, 0x8f5c28u, 4u, 1u);
            break;
        case 0x855:
            pll_field_write_frac(0x10e100b0u, 1u, 0x2au, 0xa3d70au, 2u, 1u);
            break;
        default:
            goto retry;
        }
        {
            int r = ddr_train(mode, flags);

            if (r != -1)
                return r;
        }
retry:
        if (attempt == 2)
            return -1;
        attempt = 2;
    }
}

/* stock 0x936c: ddr3_init with table mode, prints on success, then reset. */
static int ddr3_bringup(u32 width)
{
    int r = ddr3_init(ddr3_phy_tab[9], width);

    /* stock prints DDR3 width/mode/size here when r == 0; no UART in p3spl */
    ddr3_reset();
    return r;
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
    /* This board is DDR3 8-bit 1600 Mbps (stock log); stock 0x17cc retries
     * 16-bit then 8-bit, so 8 is the width that succeeds here. */
    if (ddr3_bringup(8u) != 0)
        halt();

    sfc_clk_enable();
    nand_read(STAGE2_NAND_OFFSET, (void *)(u64)STAGE2_LOAD_ADDR,
              STAGE2_LENGTH);

    jump_to(STAGE2_LOAD_ADDR);
}
