/* CompactFlash socket: an ATA device on the primary IDE channel
 * (0x1F0-0x1F7, 0x3F6, IRQ 14) backed by a host image file. PIO only, LBA
 * and CHS, which is all the firmware's restore code and factory test use.
 * With no card inserted the channel reads as an empty bus (0xFF). */
#include "emu.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECT 512
static FILE *g_img;
static uint64_t g_sectors;
static int g_irq_level;
static emu_t *g_emu;

static uint8_t feat, count, lba0, lba1, lba2, head, status = 0x50, error, devctl;
static uint8_t buf[SECT * 256];
static unsigned buf_pos, buf_len;
static int writing;
static uint32_t cur_lba, remain;

static void set_irq(int level) {
    if (devctl & 2) level = 0; /* nIEN */
    if (level != g_irq_level) { g_irq_level = level; pic_set_irq(g_emu, 14, level); }
}

int cf_inserted(void) { return g_img != 0; }

int cf_insert(const char *path) {
    FILE *f = fopen(path, "r+b");
    if (!f) f = fopen(path, "rb");
    if (!f) return -1;
    if (g_img) fclose(g_img);
    g_img = f;
    fseek(f, 0, SEEK_END);
    g_sectors = (uint64_t)ftell(f) / SECT;
    status = 0x50; error = 0;
    LOG("CF", "card inserted: %s (%llu sectors)", path, (unsigned long long)g_sectors);
    return 0;
}

void cf_eject(void) {
    if (g_img) fclose(g_img);
    g_img = 0; g_sectors = 0; status = 0x50;
    set_irq(0);
}

static uint32_t lba_now(void) {
    if (head & 0x40) return (uint32_t)(lba2 << 16 | lba1 << 8 | lba0) | (uint32_t)(head & 15) << 24;
    unsigned cyl = lba2 << 8 | lba1, h = head & 15; /* CHS 16 heads, 63 sectors */
    return (cyl * 16 + h) * 63 + (lba0 ? lba0 - 1u : 0);
}

static void identify(void) {
    uint16_t w[256] = {0};
    uint32_t total = g_sectors > 0x0FFFFFFF ? 0x0FFFFFFF : (uint32_t)g_sectors;
    unsigned cyls = total / (16 * 63); if (cyls > 16383) cyls = 16383;
    char model[41] = "Ergonomic CompactFlash                  ", serial[21] = "ERGO0000000000000001", fw[9] = "1.0     ";
    w[0] = 0x848A;                          /* CompactFlash signature */
    w[1] = (uint16_t)cyls; w[3] = 16; w[6] = 63;
    for (int i = 0; i < 10; i++) w[10 + i] = (uint16_t)(serial[2 * i] << 8 | serial[2 * i + 1]);
    for (int i = 0; i < 4; i++) w[23 + i] = (uint16_t)(fw[2 * i] << 8 | fw[2 * i + 1]);
    for (int i = 0; i < 20; i++) w[27 + i] = (uint16_t)(model[2 * i] << 8 | model[2 * i + 1]);
    w[49] = 1 << 9;                         /* LBA supported */
    w[53] = 1;
    w[54] = (uint16_t)cyls; w[55] = 16; w[56] = 63;
    w[57] = (uint16_t)((cyls * 16 * 63) & 0xFFFF); w[58] = (uint16_t)((cyls * 16 * 63) >> 16);
    w[60] = (uint16_t)total; w[61] = (uint16_t)(total >> 16);
    memcpy(buf, w, sizeof w);
    buf_pos = 0; buf_len = SECT; writing = 0;
}

static void load_sectors(void) { /* read up to 1 sector at cur_lba into buf */
    memset(buf, 0, SECT);
    if (g_img && cur_lba < g_sectors) { fseek(g_img, (long)cur_lba * SECT, SEEK_SET); if (fread(buf, 1, SECT, g_img) != SECT) { /* short read: zero filled */ } }
    buf_pos = 0; buf_len = SECT;
}

static void command(uint8_t c) {
    error = 0;
    switch (c) {
    case 0xEC: identify(); status = 0x58; set_irq(1); break;                   /* IDENTIFY DEVICE */
    case 0x20: case 0x21: /* READ SECTORS */
        cur_lba = lba_now(); remain = count ? count : 256;
        if (cur_lba + remain > g_sectors) { status = 0x51; error = 0x04; set_irq(1); break; }
        load_sectors(); writing = 0; status = 0x58; set_irq(1); break;
    case 0x30: case 0x31: /* WRITE SECTORS */
        cur_lba = lba_now(); remain = count ? count : 256;
        if (cur_lba + remain > g_sectors) { status = 0x51; error = 0x04; set_irq(1); break; }
        buf_pos = 0; buf_len = SECT; writing = 1; status = 0x58; break;
    case 0x40: case 0x41: case 0xE7: case 0xE0: case 0xE1: case 0xEF: case 0x91: case 0x10: case 0xE5: case 0xC6:
        status = 0x50; set_irq(1); break;                                       /* no-data commands: accept */
    case 0x08: status = 0x50; break;                                            /* DEVICE RESET */
    default: status = 0x51; error = 0x04; set_irq(1); break;                    /* ABORT */
    }
}

static uint32_t ide_in(void *ctx, uint16_t port, int size) {
    (void)ctx;
    if (!g_img) return 0xFFFFFFFFu >> (32 - 8 * size);
    switch (port) {
    case 0x1F0: {
        uint32_t v = 0;
        if (!(status & 8)) return 0;
        for (int i = 0; i < size && buf_pos < buf_len; i++) v |= (uint32_t)buf[buf_pos++] << (8 * i);
        if (buf_pos >= buf_len) {
            if (--remain > 0 && !writing && status != 0x50) { cur_lba++; load_sectors(); set_irq(1); }
            else { status = 0x50; }
            if (remain == 0) status = 0x50;
        }
        return v;
    }
    case 0x1F1: return error;
    case 0x1F2: return count;
    case 0x1F3: return lba0;
    case 0x1F4: return lba1;
    case 0x1F5: return lba2;
    case 0x1F6: return head | 0xA0;
    case 0x1F7: set_irq(0); return status;
    case 0x3F6: return status;
    default: return 0xFF;
    }
}

static void ide_out(void *ctx, uint16_t port, int size, uint32_t v) {
    (void)ctx;
    if (!g_img) return;
    switch (port) {
    case 0x1F0:
        for (int i = 0; i < size && buf_pos < buf_len; i++) buf[buf_pos++] = (uint8_t)(v >> (8 * i));
        if (writing && buf_pos >= buf_len) {
            fseek(g_img, (long)cur_lba * SECT, SEEK_SET); fwrite(buf, 1, SECT, g_img); fflush(g_img);
            cur_lba++; buf_pos = 0;
            if (--remain == 0) { status = 0x50; writing = 0; }
            set_irq(1);
        }
        break;
    case 0x1F1: feat = (uint8_t)v; break;
    case 0x1F2: count = (uint8_t)v; break;
    case 0x1F3: lba0 = (uint8_t)v; break;
    case 0x1F4: lba1 = (uint8_t)v; break;
    case 0x1F5: lba2 = (uint8_t)v; break;
    case 0x1F6: head = (uint8_t)v; break;
    case 0x1F7: if (!(head & 0x10)) command((uint8_t)v); break;   /* master only */
    case 0x3F6: devctl = (uint8_t)v; if (v & 4) { status = 0x50; } if (v & 2) set_irq(0); break;
    }
    (void)feat;
}

void ide_attach(emu_t *e) {
    g_emu = e;
    bus_add(&e->bus, (io_dev_t){"ide", 0x1F0, 0x1F7, ide_in, ide_out, 0});
    bus_add(&e->bus, (io_dev_t){"ide-ctl", 0x3F6, 0x3F6, ide_in, ide_out, 0});
}
