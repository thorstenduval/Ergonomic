/* Geode GX1 display: register window at GX_BASE (0x40000000) and graphics
 * memory at GX_BASE + 0x800000. The firmware's display config asks for
 * "-A 0x40800000,0x270000" (aperture) and 640x480x16, so the framebuffer is
 * read from graphics memory at DC_FB_ST_OFFSET. Registers are plain storage
 * except where behaviour is known. */
#include "emu.h"
#include "log.h"

#include <stdlib.h>
#include <string.h>

#define GX_BASE 0x40000000u
#define GX_REGS_SIZE 0x20000u
#define GX_MEM_BASE 0x40800000u
#define GX_MEM_SIZE 0x800000u

#define DC_UNLOCK 0x8300
#define DC_GENERAL_CFG 0x8304
#define DC_TIMING_CFG 0x8308
#define DC_OUTPUT_CFG 0x830C
#define DC_FB_ST_OFFSET 0x8310
#define DC_LINE_DELTA 0x8324
#define DC_H_TIMING_1 0x8330
#define DC_V_TIMING_1 0x8340
#define DC_PAL_ADDRESS 0x8370
#define DC_PAL_DATA 0x8374

typedef struct video {
    uint8_t regs[GX_REGS_SIZE];
    uint8_t *mem;
    uint32_t pal[256];
    uint32_t pal_idx;
    unsigned logged;
} video_t;

static uint64_t rd(const uint8_t *p, unsigned size) {
    uint64_t v = 0;
    for (unsigned i = 0; i < size && i < 8; i++) v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static void wr(uint8_t *p, unsigned size, uint64_t v) {
    for (unsigned i = 0; i < size && i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

static struct { int dx, dy, w, h, sx, sy; unsigned written; } g_slave; /* last BLT's values */
static void gp_blt(video_t *v);

static uint64_t regs_read(void *ctx, uint64_t off, unsigned size) {
    video_t *v = ctx;
    uint64_t r;
    if (off + size > GX_REGS_SIZE) return 0;
    r = rd(v->regs + off, size);
    if (off == DC_PAL_DATA) r = v->pal[v->pal_idx & 255];
    if (v->logged < 600 && ((off >= 0x8000 && off < 0x9000) || off >= 0x10000)) {
        v->logged++;
        LOG("GX", "read  reg 0x%04llx size %u -> 0x%llx", (unsigned long long)off, size, (unsigned long long)r);
    }
    return r;
}

static void regs_write(void *ctx, uint64_t off, unsigned size, uint64_t val) {
    video_t *v = ctx;
    if (off + size > GX_REGS_SIZE) return;
    if (v->logged < 600 && ((off >= 0x8000 && off < 0x9000) || off >= 0x10000)) {
        v->logged++;
        LOG("GX", "write reg 0x%04llx size %u <- 0x%llx", (unsigned long long)off, size, (unsigned long long)val);
    }
    { static unsigned gpn, hist[64]; if (off >= 0x8100 && off < 0x8200) { hist[(off - 0x8100) >> 2]++; if (++gpn % 2000 == 0) { char b[600]; int n = 0; for (int i = 0; i < 64; i++) if (hist[i]) n += snprintf(b + n, sizeof b - (size_t)n, " %x:%u", 0x8100 + i * 4, hist[i]); LOG("GP", "writes=%u by reg:%s", gpn, b); } } }
    wr(v->regs + off, size, val);
    if ((off == 0x8208 || off == 0x8204) && getenv("ERGO_GP_LOG")) {
        static unsigned n; static unsigned hist[512]; unsigned key = (unsigned)((rd(v->regs + 0x8200, 4) & 0x1FFF) ^ ((val & 0x1FF) << 4)) & 511; (void)key;
        if (n++ < 400) LOG("BLT", "%s mode=%03llx raster=%04x dst=%08x wh=%08x src=%08x sc0=%04x sc1=%04x pc0=%04x pc1=%04x st=%04x pd0=%08x",
            off == 0x8204 ? "VEC" : "BLT", (unsigned long long)val, (unsigned)rd(v->regs + 0x8200, 4), (unsigned)rd(v->regs + 0x8100, 4), (unsigned)rd(v->regs + 0x8104, 4),
            (unsigned)rd(v->regs + 0x8108, 4), (unsigned)rd(v->regs + 0x810c, 2), (unsigned)rd(v->regs + 0x810e, 2), (unsigned)rd(v->regs + 0x8110, 2), (unsigned)rd(v->regs + 0x8112, 2),
            (unsigned)rd(v->regs + 0x820c, 4), (unsigned)rd(v->regs + 0x8120, 4));
        (void)hist;
    }
    if (off == 0x8100 || off == 0x8102) g_slave.written |= (off == 0x8100 ? 1u : 2u);
    if (off == 0x8100 && size == 4) g_slave.written |= 3;
    if (off == 0x8108 || off == 0x810A) g_slave.written |= (off == 0x8108 ? 4u : 8u);
    if (off == 0x8108 && size == 4) g_slave.written |= 12;
    if (off == 0x8208) gp_blt(v);
    if (off == DC_PAL_ADDRESS) v->pal_idx = (uint32_t)val & 255;
    if (off == DC_PAL_DATA) { v->pal[v->pal_idx & 255] = (uint32_t)val & 0xFFFFFF; v->pal_idx++; }
}


/* ---- GX1 graphics pipeline (BitBLT engine) --------------------------------
 * Writing GP_BLT_MODE (0x8208) launches a BLT; it completes instantly here.
 * Coordinates are 16-bit pairs with X in the low half (despite the databook's
 * table, which is what the QNX driver and the real chip do). Pixels are
 * 16 bpp; pitch comes from GP_BLT_STATUS[10:9]. The per-pixel result is the
 * ternary ROP of pattern P, source S and destination D. */

static inline uint16_t rop16(unsigned rop, uint16_t p, uint16_t s, uint16_t d) {
    if (rop == 0xF0) return p;
    if (rop == 0xCC) return s;
    uint16_t r = 0;
    for (unsigned i = 0; i < 8; i++) {
        if (!(rop >> i & 1)) continue;
        r |= (uint16_t)(((i & 4) ? p : ~p) & ((i & 2) ? s : ~s) & ((i & 1) ? d : ~d));
    }
    return r;
}

static void gp_blt(video_t *v) {
    uint32_t mode = (uint32_t)rd(v->regs + 0x8208, 4), raster = (uint32_t)rd(v->regs + 0x8200, 4);
    uint32_t st = (uint32_t)rd(v->regs + 0x820C, 4);
    unsigned pitch = 1024u << (((st >> 9) & 3) > 2 ? 2 : ((st >> 9) & 3));
    int bpp16 = (st >> 8) & 1;
    unsigned rop = raster & 0xFF, pm = (raster >> 8) & 3, ST = (raster >> 11) & 1, PT = (raster >> 10) & 1, TB = (raster >> 12) & 1;
    unsigned rs = mode & 3, rd_ = (mode >> 2) & 7, sm = (mode >> 6) & 3, rev = (mode >> 8) & 1;
    int dx = (int16_t)rd(v->regs + 0x8100, 2), dy = (int16_t)rd(v->regs + 0x8102, 2);
    int w = (int)rd(v->regs + 0x8104, 2), h = (int)rd(v->regs + 0x8106, 2);
    int sx = (int16_t)rd(v->regs + 0x8108, 2), sy = (int16_t)rd(v->regs + 0x810A, 2);
    uint16_t sc0 = (uint16_t)rd(v->regs + 0x810C, 2), sc1 = (uint16_t)rd(v->regs + 0x810E, 2);
    uint16_t pc[4] = {(uint16_t)rd(v->regs + 0x8110, 2), (uint16_t)rd(v->regs + 0x8112, 2),
                      (uint16_t)rd(v->regs + 0x8114, 2), (uint16_t)rd(v->regs + 0x8116, 2)};
    uint32_t pd[4] = {(uint32_t)rd(v->regs + 0x8120, 4), (uint32_t)rd(v->regs + 0x8124, 4),
                      (uint32_t)rd(v->regs + 0x8128, 4), (uint32_t)rd(v->regs + 0x812C, 4)};
    static uint16_t src[4096], dst[4096];
    static unsigned unsupported;

    /* master/slave: registers the driver did not rewrite continue from the last BLT */
    if (!(g_slave.written & 1) && sm == 3) dx = g_slave.dx + g_slave.w;            /* text glyph: X advances */
    if (!(g_slave.written & 2) && sm != 3) dy = g_slave.dy + (rev ? -g_slave.h : g_slave.h);
    if (!(g_slave.written & 4) && 0) sx = g_slave.sx;
    if (!(g_slave.written & 8) && sm != 3) sy = g_slave.sy + (rev ? -g_slave.h : g_slave.h);
    g_slave.dx = dx; g_slave.dy = dy; g_slave.w = w; g_slave.h = h; g_slave.sx = sx; g_slave.sy = sy; g_slave.written = 0;

    if (!bpp16 || TB || rs >= 2 || w <= 0 || h <= 0 || w > 4096) {
        if (w > 0 && h > 0 && unsupported++ < 20) LOG("BLT", "unsupported: bpp16=%d tb=%u rs=%u mode=%03x raster=%04x", bpp16, TB, rs, mode, raster);
        return;
    }
    for (int r = 0; r < h; r++) {
        int y = rev ? dy - r : dy + r, ys = rev ? sy - r : sy + r;
        if (y < 0 || (size_t)(y + 1) * pitch > GX_MEM_SIZE) continue;
        uint8_t *drow = v->mem + (size_t)y * pitch;
        /* gather source row (pixels, or mono bits expanded to colours) */
        uint8_t srcbit[4096];
        if (rs == 1) {
            if (ys < 0 || (size_t)(ys + 1) * pitch > GX_MEM_SIZE) continue;
            const uint8_t *srow = v->mem + (size_t)ys * pitch;
            for (int c = 0; c < w; c++) {
                if (sm == 0) { int x = sx + c; src[c] = (x >= 0 && x * 2 + 1 < (int)pitch) ? (uint16_t)(srow[2 * x] | srow[2 * x + 1] << 8) : 0; srcbit[c] = 1; }
                else { int x = sx + c; int bit = (x >= 0 && (x >> 3) < (int)pitch) ? (srow[x >> 3] >> (7 - (x & 7))) & 1 : 0;
                       src[c] = bit ? sc1 : sc0; srcbit[c] = (uint8_t)bit; }
            }
        } else for (int c = 0; c < w; c++) { src[c] = 0xFFFF; srcbit[c] = 1; }
        for (int c = 0; c < w; c++) {
            int x = dx + c;
            if (x < 0 || x * 2 + 1 >= (int)pitch) continue;
            if (ST && sm != 0 && !srcbit[c]) continue;              /* source transparency (mono) */
            uint16_t p = 0xFFFF; int pbit = 1;
            if (pm == 0) p = pc[0];
            else if (pm == 1) { int row = (y & 7) < 4 ? (pd[0] >> (8 * (y & 7))) & 0xFF : (pd[1] >> (8 * ((y & 7) - 4))) & 0xFF;
                                pbit = (row >> (7 - (x & 7))) & 1; p = pbit ? pc[1] : pc[0]; }
            else if (pm == 2) { int idx = y & 3, sh = 16 * (idx & 1); uint32_t wd = pd[idx >> 1]; uint32_t rowbits = (wd >> sh) & 0xFFFF;
                                int pxn = x & 7; int lo = (rowbits >> pxn) & 1, hi = (rowbits >> (8 + pxn)) & 1; p = pc[hi * 2 + lo]; }
            else { p = pc[0]; }
            if (PT && pm == 1 && !pbit) continue;                  /* pattern transparency */
            uint16_t d = 0xFFFF;
            if (rd_ >= 4) d = (uint16_t)(drow[2 * x] | drow[2 * x + 1] << 8);
            uint16_t o = rop16(rop, p, src[c], d);
            drow[2 * x] = (uint8_t)o; drow[2 * x + 1] = (uint8_t)(o >> 8);
        }
    }
}

static uint64_t mem_read(void *ctx, uint64_t off, unsigned size) {
    video_t *v = ctx;
    return off + size <= GX_MEM_SIZE ? rd(v->mem + off, size) : 0;
}

static void mem_write(void *ctx, uint64_t off, unsigned size, uint64_t val) {
    video_t *v = ctx;
    if (off + size <= GX_MEM_SIZE) wr(v->mem + off, size, val);
}

int video_attach(emu_t *e) {
    video_t *v = calloc(1, sizeof(*v));
    v->mem = calloc(1, GX_MEM_SIZE);
    for (int i = 0; i < 256; i++) v->pal[i] = (uint32_t)(i * 0x010101);
    e->video = v;
    if (cpu_add_mmio(e, GX_BASE, GX_REGS_SIZE, regs_read, regs_write, v) != 0) return -1;
    (void)mem_read; (void)mem_write;
    return cpu_map_host(e, GX_MEM_BASE, GX_MEM_SIZE, v->mem);
}

/* Convert the current frame to 0x00RRGGBB pixels. Returns 0 if there is a
 * picture; w and h are set to the dimensions. dst must hold 1024*768 pixels. */
int video_frame(emu_t *e, uint32_t *dst, int *w, int *h) {
    video_t *v = e->video;
    uint32_t start, delta;
    int width = 640, height = 480;
    if (!v) return -1;
    start = (uint32_t)rd(v->regs + DC_FB_ST_OFFSET, 4) & 0x7FFFFF;
    delta = (uint32_t)rd(v->regs + DC_LINE_DELTA, 4) & 0x3FF; /* dwords */
    if (!delta) delta = 0x200; /* the (absent) BIOS programs a 2048-byte pitch */
    for (int y = 0; y < height; y++) {
        uint32_t line = start + (uint32_t)y * delta * 4;
        if (line + (uint32_t)width * 2 > GX_MEM_SIZE) { memset(dst + y * width, 0, (size_t)width * 4); continue; }
        const uint8_t *p = v->mem + line;
        for (int x = 0; x < width; x++) {
            uint16_t px = (uint16_t)(p[2 * x] | p[2 * x + 1] << 8);
            uint32_t r = (px >> 11) & 31, g = (px >> 5) & 63, b = px & 31;
            dst[y * width + x] = (r << 3 | r >> 2) << 16 | (g << 2 | g >> 4) << 8 | (b << 3 | b >> 2);
        }
    }
    *w = width;
    *h = height;
    return 0;
}

int video_nonblank(emu_t *e) {
    video_t *v = e->video;
    if (!v) return 0;
    for (size_t i = 0; i < 0x100000; i += 4) if (rd(v->mem + i, 4)) return 1;
    return 0;
}
