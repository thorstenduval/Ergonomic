/* Dual 8237 DMA controllers (ports 0x00-0x0F / 0xC0-0xDF) plus page registers
 * (0x80-0x8F). Register-accurate (flip-flop, mask, mode, status); no data
 * movement yet -- audio will drive it later. Also a minimal Sound Blaster DSP
 * at 0x220 so deva-sb finds a card. */
#include "dev.h"
#include "emu.h"
#include "log.h"

#include <string.h>

typedef struct {
    uint16_t base[4], cur[4], bcount[4], ccount[4];
    uint8_t mode[4], mask, status, cmd, req;
    int flip;
} dma_t;

static dma_t g_dma[2];
static uint8_t g_page[16];
static unsigned g_nlog;

static uint32_t dma_in(void *ctx, uint16_t port, int size) {
    int c = (int)(intptr_t)ctx;
    dma_t *d = &g_dma[c];
    unsigned r = c ? (port - 0xC0) >> 1 : port;
    (void)size;
    if (r < 8) {
        int ch = (int)(r >> 1);
        uint16_t v = (r & 1) ? d->ccount[ch] : d->cur[ch];
        uint8_t b = d->flip ? (uint8_t)(v >> 8) : (uint8_t)v;
        d->flip ^= 1;
        return b;
    }
    switch (r) {
    case 8: { uint8_t s = d->status; d->status &= 0xF0; return s; }
    case 0xD: return 0;
    default: return 0;
    }
}

static void dma_out(void *ctx, uint16_t port, int size, uint32_t v) {
    int c = (int)(intptr_t)ctx;
    dma_t *d = &g_dma[c];
    unsigned r = c ? (port - 0xC0) >> 1 : port;
    (void)size;
    v &= 0xFF;
    if (r < 8) {
        int ch = (int)(r >> 1);
        uint16_t *a = (r & 1) ? &d->bcount[ch] : &d->base[ch];
        *a = d->flip ? (uint16_t)((*a & 0x00FF) | (v << 8)) : (uint16_t)((*a & 0xFF00) | v);
        if (r & 1) d->ccount[ch] = d->bcount[ch]; else d->cur[ch] = d->base[ch];
        d->flip ^= 1;
        return;
    }
    switch (r) {
    case 8: d->cmd = (uint8_t)v; break;
    case 9: if (v & 4) d->status |= (uint8_t)(0x10 << (v & 3)); break;
    case 0xA: if (v & 4) d->mask |= (uint8_t)(1 << (v & 3)); else d->mask &= (uint8_t)~(1 << (v & 3)); break;
    case 0xB: d->mode[v & 3] = (uint8_t)v; break;
    case 0xC: d->flip = 0; break;
    case 0xD: memset(d->base, 0, sizeof d->base); d->mask = 0xF; d->flip = 0; d->status = 0; break;
    case 0xE: d->mask = 0; break;
    case 0xF: d->mask = (uint8_t)v; break;
    }
    if (g_nlog < 30) { g_nlog++; LOG("DMA", "ctl%d reg %u <- 0x%02x", c, r, v); }
}

static uint32_t page_in(void *ctx, uint16_t port, int size) { (void)ctx; (void)size; return g_page[port & 15]; }
static void page_out(void *ctx, uint16_t port, int size, uint32_t v) { (void)ctx; (void)size; g_page[port & 15] = (uint8_t)v; }

/* ---- Sound Blaster DSP ---- */
typedef struct { uint8_t out[16]; unsigned n, rp; int reset_state; uint8_t cmd; int want; } sb_t;
static sb_t g_sb;

static void sb_push(uint8_t b) { if (g_sb.n < 16) g_sb.out[g_sb.n++] = b; }

static uint32_t sb_in(void *ctx, uint16_t port, int size) {
    (void)ctx; (void)size;
    switch (port & 0xF) {
    case 0xA: { /* read data */
        if (g_sb.rp < g_sb.n) {
            uint8_t b = g_sb.out[g_sb.rp++];
            if (g_sb.rp == g_sb.n) g_sb.rp = g_sb.n = 0;
            return b;
        }
        return 0xFF;
    }
    case 0xC: return 0x00;                         /* write-ready */
    case 0xE: return g_sb.n > g_sb.rp ? 0xFF : 0x7F; /* data available */
    case 0xF: return 0xFF;
    default: return 0xFF;
    }
}

static void sb_out(void *ctx, uint16_t port, int size, uint32_t v) {
    (void)ctx; (void)size;
    v &= 0xFF;
    switch (port & 0xF) {
    case 0x6:
        if (v == 1) g_sb.reset_state = 1;
        else if (g_sb.reset_state) { g_sb.reset_state = 0; g_sb.n = g_sb.rp = 0; sb_push(0xAA); }
        break;
    case 0xC:
        if (g_sb.want) { g_sb.want--; break; }
        switch (v) {
        case 0xE1: sb_push(4); sb_push(5); break;   /* DSP 4.05 */
        case 0xD1: case 0xD3: case 0xD0: case 0xD4: break;
        case 0xE0: g_sb.want = 1; break;
        case 0x40: g_sb.want = 1; break;
        case 0x48: g_sb.want = 2; break;
        default: break;
        }
        break;
    default: break;
    }
    if (g_nlog < 60) { g_nlog++; LOG("SB", "write port 0x%03x <- 0x%02x", port, v); }
}

void dma_attach(emu_t *e) {
    memset(g_dma, 0, sizeof g_dma);
    bus_add(&e->bus, (io_dev_t){"dma0", 0x00, 0x0F, dma_in, dma_out, (void *)(intptr_t)0});
    bus_add(&e->bus, (io_dev_t){"dma1", 0xC0, 0xDF, dma_in, dma_out, (void *)(intptr_t)1});
    bus_add(&e->bus, (io_dev_t){"dmapage", 0x80, 0x8F, page_in, page_out, e});
    bus_add(&e->bus, (io_dev_t){"sb", 0x220, 0x22F, sb_in, sb_out, e});
}
