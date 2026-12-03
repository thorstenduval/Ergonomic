/* 8254 timer on virtual time. Channel 0 -> IRQ0, channel 2 -> speaker gate /
 * port 0x61 (PC-compatible refresh toggle used for delay loops). */
#include "dev.h"
#include "emu.h"
#include "log.h"

#define PIT_HZ 1193182ull

static uint64_t ticks_since(emu_t *e, pit_chan_t *c) {
    return (e->vtime_ns - c->start_ns) * PIT_HZ / 1000000000ull;
}

static uint16_t current_count(emu_t *e, pit_chan_t *c) {
    uint32_t period = c->reload ? c->reload : 65536u;
    uint64_t t = ticks_since(e, c);
    switch (c->mode & 7) {
    case 3:
        return (uint16_t)(period - (uint32_t)((t * 2) % period)); /* square: counts by 2 */
    case 0: case 1: case 4: case 5:
        return t >= period ? 0xFFFF - (uint16_t)(t - period) : (uint16_t)(period - t);
    default:
        return (uint16_t)(period - (uint32_t)(t % period));
    }
}

void pit_tick(emu_t *e) {
    pit_chan_t *c = &e->pit.ch[0];
    uint32_t period = c->reload ? c->reload : 65536u;
    if (!c->start_ns && !c->reload) {
        return;
    }
    while (e->vtime_ns >= c->next_irq_ns && c->next_irq_ns) {
        pic_set_irq(e, 0, 1);
        if ((c->mode & 7) == 2 || (c->mode & 7) == 3) {
            c->next_irq_ns += (uint64_t)period * 1000000000ull / PIT_HZ;
        } else {
            c->next_irq_ns = 0; /* one-shot */
        }
    }
}

static uint32_t pit_in(void *ctx, uint16_t port, int size) {
    emu_t *e = ctx;
    pit_t *p = &e->pit;
    (void)size;
    if (port == 0x61) {
        /* bit4 refresh toggles ~every 15us; bit5 = ch2 out; bits0/1 gates */
        uint8_t v = p->port61 & 0x0F;
        if ((e->vtime_ns / 15000) & 1) v |= 0x10;
        pit_chan_t *c2 = &p->ch[2];
        if (c2->reload && ticks_since(e, c2) >= c2->reload) v |= 0x20;
        return v;
    }
    if (port == 0x43) {
        return 0;
    }
    pit_chan_t *c = &p->ch[port - 0x40];
    uint16_t val = c->latched ? c->latch_value : current_count(e, c);
    if (c->rw == 3) {
        if (!c->hi_phase) { c->hi_phase = 1; return val & 0xFF; }
        c->hi_phase = 0;
        c->latched = 0;
        return val >> 8;
    }
    c->latched = 0;
    return c->rw == 2 ? val >> 8 : val & 0xFF;
}

static void pit_out(void *ctx, uint16_t port, int size, uint32_t v) {
    emu_t *e = ctx;
    pit_t *p = &e->pit;
    (void)size;
    v &= 0xFF;
    if (port == 0x61) {
        p->port61 = (uint8_t)v;
        if (v & 1) {
            /* gate on: (re)start channel 2 counting */
            p->ch[2].start_ns = e->vtime_ns;
        }
        return;
    }
    if (port == 0x43) {
        int n = (v >> 6) & 3;
        if (n == 3) return; /* read-back: ignore */
        pit_chan_t *c = &p->ch[n];
        int rw = (v >> 4) & 3;
        if (rw == 0) { /* latch */
            c->latch_value = current_count(e, c);
            c->latched = 1;
            return;
        }
        c->rw = (uint8_t)rw;
        c->mode = (uint8_t)((v >> 1) & 7);
        c->hi_phase = 0;
        c->reload = 0;
        return;
    }
    pit_chan_t *c = &p->ch[port - 0x40];
    uint32_t ph = c->hi_phase;
    if (c->rw == 3) {
        if (!ph) { c->reload = (uint16_t)((c->reload & 0xFF00) | v); c->hi_phase = 1; return; }
        c->reload = (uint16_t)((c->reload & 0x00FF) | (v << 8));
        c->hi_phase = 0;
    } else if (c->rw == 1) {
        c->reload = (uint16_t)v;
    } else {
        c->reload = (uint16_t)(v << 8);
    }
    c->start_ns = e->vtime_ns;
    if (port == 0x40) {
        uint32_t period = c->reload ? c->reload : 65536u;
        c->next_irq_ns = e->vtime_ns + (uint64_t)period * 1000000000ull / PIT_HZ;
        LOG("PIT", "ch0 mode %d reload %u (%.1f Hz)", c->mode, period, (double)PIT_HZ / period);
    }
}

void pit_attach(emu_t *e) {
    bus_add(&e->bus, (io_dev_t){"pit", 0x40, 0x43, pit_in, pit_out, e});
    bus_add(&e->bus, (io_dev_t){"port61", 0x61, 0x61, pit_in, pit_out, e});
    e->pit.ch[2].reload = 0;
}
