/* National PC97317 SuperI/O, PnP-style config at 0x2E (index) / 0x2F (data).
 * 256 registers per logical device; global ID registers 0x20/0x21. Logs the
 * first accesses so the guest's usage (buttons? power? GPIO?) is visible. */
#include "dev.h"
#include "emu.h"
#include "log.h"

#include <string.h>

typedef struct {
    uint8_t index;
    uint8_t ldn;
    uint8_t global[256];
    uint8_t dev[16][256];
    unsigned logged;
    unsigned long nr, nw;
} sio_t;

static sio_t g_sio;

static uint32_t sio_in(void *ctx, uint16_t port, int size) {
    emu_t *e = ctx;
    sio_t *s = &g_sio;
    uint8_t v;
    (void)e; (void)size;
    if (port == 0x2E) return s->index;
    if (++s->nr % 20000 == 0) LOG("SIO", "reads=%lu writes=%lu reg=0x%02x val=0x%02x", s->nr, s->nw, s->index, s->global[s->index]);
    if (s->index == 0x07) v = s->ldn;
    else if (s->index < 0x30) v = s->global[s->index];
    else v = s->dev[s->ldn & 15][s->index];
    if (s->logged < 80) {
        s->logged++;
        LOG("SIO", "read  ldn=%u reg=0x%02x -> 0x%02x", s->ldn, s->index, v);
    }
    return v;
}

static void sio_out(void *ctx, uint16_t port, int size, uint32_t v) {
    sio_t *s = &g_sio;
    (void)ctx; (void)size;
    v &= 0xFF;
    if (port == 0x2E) { s->index = (uint8_t)v; return; }
    if (s->logged < 80) {
        s->logged++;
        LOG("SIO", "write ldn=%u reg=0x%02x <- 0x%02x", s->ldn, s->index, v);
    }
    s->nw++;
    if (s->index == 0x07) s->ldn = (uint8_t)v;
    else if (s->index < 0x30) s->global[s->index] = (uint8_t)v;
    else s->dev[s->ldn & 15][s->index] = (uint8_t)v;
}

void superio_attach(emu_t *e) {
    memset(&g_sio, 0, sizeof(g_sio));
    g_sio.global[0x20] = 0xDF; /* SID: PC97317 */
    g_sio.global[0x21] = 0x01; /* revision */
    /* Logical-device I/O bases the (absent) BIOS would have programmed. */
    static const struct { uint8_t ldn; uint16_t base; } bases[] = {
        {2, 0x0070}, {4, 0x03F8}, {5, 0x02F8}, {7, 0x00E0}, /* ldn 7: GPIO block */
    };
    for (unsigned i = 0; i < sizeof bases / sizeof bases[0]; i++) {
        g_sio.dev[bases[i].ldn][0x60] = (uint8_t)(bases[i].base >> 8);
        g_sio.dev[bases[i].ldn][0x61] = (uint8_t)bases[i].base;
        g_sio.dev[bases[i].ldn][0x30] = 1; /* activated */
    }
    bus_add(&e->bus, (io_dev_t){"superio", 0x2E, 0x2F, sio_in, sio_out, e});
}

/* Global register 0x22 bit 7 selects which GPIO port appears at base+4. */
int superio_gpio_bank(void) { return g_sio.global[0x22] >> 7; }
