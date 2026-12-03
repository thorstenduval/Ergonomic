/* PCI configuration mechanism #1 (ports 0xCF8/0xCFC) with a small table of
 * devices: GX1 host bridge and the CS5530A functions. Config space is plain
 * RAM per function with BAR sizing and a write mask; devices that need
 * behaviour hook into it later. */
#include "dev.h"
#include "emu.h"
#include "log.h"

#include <string.h>
#include <stdlib.h>

typedef struct {
    uint8_t cfg[256];
    uint8_t wmask[256]; /* 1 bits are writable */
    uint32_t bar_size[6]; /* 0 = unimplemented; else size for BAR sizing */
    const char *name;
    int present;
} pci_fn_t;

static pci_fn_t g_fn[32][8];
static uint32_t g_addr;
static uint32_t g_seen[64];
static unsigned g_nseen;

static void put16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, (uint16_t)v); put16(p + 2, (uint16_t)(v >> 16)); }
static uint32_t get32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

static void add_fn(int dev, int fn, uint16_t vid, uint16_t did, uint32_t class_rev, const char *name) {
    pci_fn_t *f = &g_fn[dev][fn];
    f->present = 1;
    f->name = name;
    put16(f->cfg + 0, vid);
    put16(f->cfg + 2, did);
    put32(f->cfg + 8, class_rev);
    put16(f->cfg + 4, 0x0000);
    /* command (0x04) and a few generic bytes are writable */
    f->wmask[4] = 0xFF; f->wmask[5] = 0x01;
    f->wmask[0x0C] = 0xFF; f->wmask[0x0D] = 0xFF; f->wmask[0x3C] = 0xFF;
    memset(f->wmask + 0x40, 0xFF, 0xC0); /* device-specific area */
}

static void set_bar(int dev, int fn, int idx, uint32_t size, int io) {
    pci_fn_t *f = &g_fn[dev][fn];
    f->bar_size[idx] = size;
    put32(f->cfg + 0x10 + idx * 4, io ? 1 : 0);
}

static uint32_t cfg_read(unsigned dev, unsigned fn, unsigned reg) {
    pci_fn_t *f = &g_fn[dev][fn];
    if (!f->present) return 0xFFFFFFFFu;
    return get32(f->cfg + (reg & 0xFC));
}

static void cfg_write(unsigned dev, unsigned fn, unsigned reg, unsigned bytes, uint32_t v, unsigned byte_off) {
    pci_fn_t *f = &g_fn[dev][fn];
    if (!f->present) return;
    for (unsigned i = 0; i < bytes; i++) {
        unsigned r = (reg & 0xFC) + byte_off + i;
        uint8_t b = (uint8_t)(v >> (8 * i));
        if (r >= 0x10 && r < 0x28) { /* BARs: size probing */
            unsigned idx = (r - 0x10) / 4;
            uint32_t size = f->bar_size[idx];
            if (!size) continue;
            uint32_t cur = get32(f->cfg + 0x10 + idx * 4);
            int io = cur & 1;
            uint32_t mask = ~(size - 1) & (io ? 0xFFFFFFFCu : 0xFFFFFFF0u);
            uint32_t nv = (cur & ~(0xFFu << (8 * ((r - 0x10) % 4)))) | ((uint32_t)b << (8 * ((r - 0x10) % 4)));
            nv = (nv & mask) | (cur & ~mask & 0xF);
            put32(f->cfg + 0x10 + idx * 4, nv);
            continue;
        }
        f->cfg[r] = (uint8_t)((f->cfg[r] & ~f->wmask[r]) | (b & f->wmask[r]));
    }
}

static void note_probe(unsigned bus, unsigned dev, unsigned fn, unsigned reg, int present) {
    uint32_t key = (bus << 16) | (dev << 8) | fn;
    if (reg >= 4) return;
    for (unsigned i = 0; i < g_nseen; i++) if (g_seen[i] == key) return;
    if (g_nseen < 64) {
        g_seen[g_nseen++] = key;
        if (present) LOG("PCI", "found %02x:%02x.%u", bus, dev, fn);
    }
}

static void trace_cfg(const char *what, uint32_t addr, uint32_t v) {
    if (getenv("ERGO_PCI_ALL")) {
        static unsigned n;
        if (n++ < 6000) LOG("PCIALL", "%s %02x:%02x.%u reg 0x%02x val 0x%x", what, (addr >> 16) & 0xFF, (addr >> 11) & 31, (addr >> 8) & 7, addr & 0xFC, v);
        return;
    }
    static uint32_t seen[512];
    static unsigned n;
    uint32_t key = (addr & 0x00FFFFFCu) ^ (what[0] == 'w' ? 0x80000000u : 0);
    for (unsigned i = 0; i < n; i++) if (seen[i] == key) return;
    if (n < 512) {
        seen[n++] = key;
        LOG("PCICFG", "%s %02x:%02x.%u reg 0x%02x val 0x%x", what, (addr >> 16) & 0xFF, (addr >> 11) & 31,
            (addr >> 8) & 7, addr & 0xFC, v);
    }
}

static uint32_t pci_in(void *ctx, uint16_t port, int size) {
    uint32_t v;
    (void)ctx;
    if (port >= 0xCF8 && port < 0xCFC) {
        v = g_addr >> (8 * (port - 0xCF8));
    } else {
        unsigned bus = (g_addr >> 16) & 0xFF, dev = (g_addr >> 11) & 31, fn = (g_addr >> 8) & 7;
        unsigned reg = (g_addr & 0xFC);
        uint32_t w = (g_addr & 0x80000000u) && bus == 0 ? cfg_read(dev, fn, reg) : 0xFFFFFFFFu;
        if (g_addr & 0x80000000u) note_probe(bus, dev, fn, reg, bus == 0 && g_fn[dev][fn].present);
        v = w >> (8 * (port - 0xCFC));
        if (g_addr & 0x80000000u) trace_cfg("read ", g_addr, w);
    }
    return size == 1 ? v & 0xFF : size == 2 ? v & 0xFFFF : v;
}

static void pci_out(void *ctx, uint16_t port, int size, uint32_t v) {
    (void)ctx;
    if (port >= 0xCF8 && port < 0xCFC) {
        if (size == 4 && port == 0xCF8) {
            g_addr = v;
        } else {
            unsigned sh = 8 * (port - 0xCF8);
            uint32_t mask = (size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu) << sh;
            g_addr = (g_addr & ~mask) | ((v << sh) & mask);
        }
        return;
    }
    if (g_addr & 0x80000000u) {
        unsigned bus = (g_addr >> 16) & 0xFF, dev = (g_addr >> 11) & 31, fn = (g_addr >> 8) & 7;
        trace_cfg("write", g_addr, v);
        if (bus == 0) {
            cfg_write(dev, fn, g_addr & 0xFC, (unsigned)size, v, port - 0xCFC);
        }
    }
}

void pci_attach(emu_t *e) {
    /* Layout follows the CS5530A datasheet: bridge at device 0x12. */
    add_fn(0, 0, 0x100B, 0x0001, 0x06000000, "GX1 host bridge");
    add_fn(0x12, 0, 0x1078, 0x0100, 0x06010000, "CS5530 bridge");
    g_fn[0x12][0].cfg[0x0E] = 0x80; /* multi-function */
    add_fn(0x12, 1, 0x1078, 0x0101, 0x06800000, "CS5530 SMI");
    add_fn(0x12, 2, 0x1078, 0x0102, 0x01018000, "CS5530 IDE");
    add_fn(0x12, 3, 0x1078, 0x0103, 0x04010000, "CS5530 audio");
    add_fn(0x12, 4, 0x1078, 0x0104, 0x03000000, "CS5530 video");
    set_bar(0x12, 2, 4, 16, 1);
    set_bar(0x12, 3, 0, 128, 1);
    set_bar(0x12, 4, 0, 0x800000, 0);
    /* The (absent) BIOS leaves the video block at GX_BASE+0x800000 (graphics memory); the QNX
     * graphics driver refuses to start if BAR0 is unassigned. */
    put32(g_fn[0x12][4].cfg + 0x10, 0x40800000);
    /* USB OHCI: the board setup (pci-bldt) puts a 4 KB memory BAR at 0xFE0B7000. */
    add_fn(0x13, 0, 0x1033, 0x0035, 0x0C031000, "USB OHCI");
    set_bar(0x13, 0, 0, 0x1000, 0);
    put32(g_fn[0x13][0].cfg + 0x10, 0xFE0B7000);
    g_fn[0x13][0].cfg[0x3C] = 11; g_fn[0x13][0].cfg[0x3D] = 1;
    bus_add(&e->bus, (io_dev_t){"pci", 0xCF8, 0xCFF, pci_in, pci_out, e});
}
