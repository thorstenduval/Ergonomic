/* MC146818-style RTC/CMOS at 0x70/0x71. Time = host wall clock (BCD). */
#include "dev.h"
#include "emu.h"
#include "log.h"

#include <time.h>

static uint8_t bcd(int v) { return (uint8_t)(((v / 10) << 4) | (v % 10)); }

static uint32_t cmos_in(void *ctx, uint16_t port, int size) {
    emu_t *e = ctx;
    cmos_t *c = &e->cmos;
    (void)size;
    if (port == 0x70) {
        return c->index;
    }
    time_t now = time(0);
    struct tm tm;
    localtime_r(&now, &tm);
    switch (c->index & 0x7F) {
    case 0x00: return bcd(tm.tm_sec);
    case 0x02: return bcd(tm.tm_min);
    case 0x04: return bcd(tm.tm_hour);
    case 0x06: return (uint8_t)(tm.tm_wday + 1);
    case 0x07: return bcd(tm.tm_mday);
    case 0x08: return bcd(tm.tm_mon + 1);
    case 0x09: return bcd(tm.tm_year % 100);
    case 0x32: return bcd((tm.tm_year + 1900) / 100);
    case 0x0A: return 0x26; /* UIP clear, 32.768k, 1024Hz */
    case 0x0B: return c->ram[0x0B] | 0x02; /* 24-hour */
    case 0x0C: return 0;    /* no pending interrupt flags */
    case 0x0D: return 0x80; /* battery good */
    default:   return c->ram[c->index & 0x7F];
    }
}

static void cmos_out(void *ctx, uint16_t port, int size, uint32_t v) {
    emu_t *e = ctx;
    cmos_t *c = &e->cmos;
    (void)size;
    if (port == 0x70) {
        c->index = (uint8_t)v;
        return;
    }
    c->ram[c->index & 0x7F] = (uint8_t)v;
}

void cmos_attach(emu_t *e) {
    bus_add(&e->bus, (io_dev_t){"cmos", 0x70, 0x71, cmos_in, cmos_out, e});
}
