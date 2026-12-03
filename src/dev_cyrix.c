/* Cyrix/GX1 configuration registers: index port 0x22, data port 0x23. */
#include "emu.h"

static struct { uint8_t idx; uint8_t reg[256]; } g_cx;

static uint32_t cx_in(void *ctx, uint16_t port, int size) {
    (void)ctx; (void)size;
    return port == 0x22 ? g_cx.idx : g_cx.reg[g_cx.idx];
}

static void cx_out(void *ctx, uint16_t port, int size, uint32_t v) {
    (void)ctx; (void)size;
    if (port == 0x22) g_cx.idx = (uint8_t)v;
    else g_cx.reg[g_cx.idx] = (uint8_t)v;
}

void cyrix_attach(emu_t *e) {
    g_cx.reg[0xB8] = 0x05;  /* GCR: GX registers at 0x40000000, scratchpad enabled */
    bus_add(&e->bus, (io_dev_t){"cyrix", 0x22, 0x23, cx_in, cx_out, e});
}
