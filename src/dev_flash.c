/* 16 MB Intel-style NOR flash (x16, 128 blocks of 128 KB) at 0xFF000000.
 * Command set: read array/status/ID/CFI, block erase, word program,
 * buffered write, block lock/unlock -- what devf-kojak drives. The array is
 * the first 16 MB of the firmware image; writes stay in memory (optionally
 * saved by flash_save). */
#include "dev.h"
#include "emu.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FLASH_BASE 0xFF000000u
#define FLASH_SIZE (16u * 1024u * 1024u)
#define BLOCK_SIZE (128u * 1024u)

enum { M_ARRAY, M_STATUS, M_ID, M_CFI, M_ERASE_SETUP, M_PROG_SETUP, M_LOCK_SETUP, M_BUF_COUNT,
       M_BUF_DATA, M_BUF_CONFIRM };

typedef struct flash {
    uint8_t *data;
    int mode;
    uint8_t sr;
    unsigned buf_left;
    uint32_t buf_addr;
    uint8_t locked[FLASH_SIZE / BLOCK_SIZE];
    unsigned logged;
    int dirty;
    unsigned long rd[256]; /* array reads per 64 KB */
} flash_t;

/* CFI query table (word-addressed), Intel command set. */
static uint16_t cfi_word(uint32_t w) {
    switch (w) {
    case 0x00: return 0x0089;           /* Intel CFI mode also exposes ID words */
    case 0x01: return 0x0018;
    case 0x02: return 0x0000;
    case 0x10: return 'Q'; case 0x11: return 'R'; case 0x12: return 'Y';
    case 0x13: return 0x0001; case 0x14: return 0x0000; /* Intel extended */
    case 0x15: return 0x0031; case 0x16: return 0x0000;
    case 0x1B: return 0x0027; case 0x1C: return 0x0036; /* Vcc 2.7-3.6 */
    case 0x1F: return 0x0007; case 0x20: return 0x0007; /* typ word/buffer write 2^7 us */
    case 0x21: return 0x000A; case 0x22: return 0x0000; /* block erase 2^10 ms */
    case 0x23: return 0x0004; case 0x24: return 0x0004;
    case 0x25: return 0x0004; case 0x26: return 0x0000;
    case 0x27: return 0x0018;                           /* size 2^24 */
    case 0x28: return 0x0001; case 0x29: return 0x0000; /* x16 */
    case 0x2A: return 0x0005; case 0x2B: return 0x0000; /* buffer 2^5 bytes */
    case 0x2C: return 0x0001;                           /* 1 erase region */
    case 0x2D: return 0x007F; case 0x2E: return 0x0000; /* 128 blocks */
    case 0x2F: return 0x0000; case 0x30: return 0x0002; /* 128KB = 0x200*256 */
    default: return 0;
    }
}

static void fl_log(flash_t *f, const char *fmt, uint32_t a, unsigned size, uint64_t v, int mode) {
    static uint32_t la, lsz, lmode;
    static uint64_t lv;
    static const char *lfmt;
    if (f->logged >= 400) return;
    if (a == la && size == lsz && v == lv && mode == (int)lmode && fmt == lfmt) return;
    la = a; lsz = size; lv = v; lmode = (uint32_t)mode; lfmt = fmt;
    f->logged++;
    LOG("FLASH", fmt, a, size, (unsigned long long)v, mode);
}

static uint64_t flash_read(void *ctx, uint64_t off, unsigned size) {
    flash_t *f = ctx;
    uint64_t v = 0;
    for (unsigned i = 0; i < size; i++) {
        uint32_t a = (uint32_t)off + i;
        uint8_t b;
        uint32_t word = a >> 1;
        switch (f->mode) {
        case M_STATUS:
        case M_ERASE_SETUP: case M_PROG_SETUP: case M_LOCK_SETUP: case M_BUF_COUNT:
        case M_BUF_DATA: case M_BUF_CONFIRM:
            b = (a & 1) ? 0x00 : f->sr;
            break;
        case M_ID: {
            uint16_t w = 0;
            uint32_t blk_w = word & ((BLOCK_SIZE >> 1) - 1);
            if (blk_w == 0) w = 0x0089;       /* manufacturer: Intel */
            else if (blk_w == 1) w = 0x0018;  /* device: 28F128J3 */
            else if (blk_w == 2) w = f->locked[a / BLOCK_SIZE] ? 1 : 0;
            b = (a & 1) ? (uint8_t)(w >> 8) : (uint8_t)w;
            break;
        }
        case M_CFI: {
            uint16_t w = cfi_word(word & 0xFF);
            b = (a & 1) ? (uint8_t)(w >> 8) : (uint8_t)w;
            break;
        }
        default:
            b = f->data[a];
            if ((a & 0xF) == 0) f->rd[a >> 16]++;
        }
        v |= (uint64_t)b << (8 * i);
    }
    if (f->mode != M_ARRAY) {
        fl_log(f, "read  @0x%06x size %u -> 0x%llx (mode %d)", (uint32_t)off, size, v, f->mode);
    }
    return v;
}

static void flash_cmd_idle(flash_t *f, uint32_t a, uint8_t cmd) {
    switch (cmd) {
    case 0xFF: f->mode = M_ARRAY; break;
    case 0x70: f->mode = M_STATUS; break;
    case 0x50: f->sr = 0x80; f->mode = M_STATUS; break;
    case 0x90: f->mode = M_ID; break;
    case 0x98: f->mode = M_CFI; break;
    case 0x20: f->mode = M_ERASE_SETUP; break;
    case 0x40: case 0x10: f->mode = M_PROG_SETUP; break;
    case 0x60: f->mode = M_LOCK_SETUP; break;
    case 0xE8: f->mode = M_BUF_COUNT; f->buf_addr = a; f->sr = 0x80; break;
    case 0xB0: case 0xD0: break; /* suspend/resume: instant ops, nothing to do */
    default:
        {}
    }
}

static void flash_write(void *ctx, uint64_t off, unsigned size, uint64_t value) {
    flash_t *f = ctx;
    uint32_t a = (uint32_t)off;
    uint8_t cmd = (uint8_t)value;
    if (f->mode != M_BUF_DATA) {
        fl_log(f, "write @0x%06x size %u value 0x%llx (mode %d)", a, size, value, f->mode);
    }
    switch (f->mode) {
    case M_ERASE_SETUP:
        if (cmd == 0xD0) {
            uint32_t blk = a & ~(BLOCK_SIZE - 1);
            if (f->locked[blk / BLOCK_SIZE]) {
                f->sr = 0x80 | 0x20 | 0x02; /* erase error + block locked */
            } else {
                memset(f->data + blk, 0xFF, BLOCK_SIZE);
                f->dirty = 1;
                f->sr = 0x80;
                LOG("FLASH", "erased block %u", blk / BLOCK_SIZE);
            }
        } else {
            f->sr = 0x80 | 0x20 | 0x10; /* command sequence error */
        }
        f->mode = M_STATUS;
        return;
    case M_PROG_SETUP:
        if (f->locked[a / BLOCK_SIZE]) {
            f->sr = 0x80 | 0x10 | 0x02;
        } else {
            for (unsigned i = 0; i < size; i++) {
                f->data[a + i] &= (uint8_t)(value >> (8 * i)); /* programming only clears bits */
            }
            f->dirty = 1;
            f->sr = 0x80;
        }
        f->mode = M_STATUS;
        return;
    case M_LOCK_SETUP:
        if (cmd == 0xD0) { f->locked[a / BLOCK_SIZE] = 0; f->sr = 0x80; }
        else if (cmd == 0x01 || cmd == 0x2F) { f->locked[a / BLOCK_SIZE] = 1; f->sr = 0x80; }
        else { f->sr = 0x80 | 0x20 | 0x10; }
        f->mode = M_STATUS;
        return;
    case M_BUF_COUNT:
        f->buf_left = (uint16_t)value + 1u;
        f->mode = M_BUF_DATA;
        return;
    case M_BUF_DATA:
        if (!f->locked[a / BLOCK_SIZE]) {
            for (unsigned i = 0; i < size; i++) {
                f->data[a + i] &= (uint8_t)(value >> (8 * i));
            }
            f->dirty = 1;
        }
        if (--f->buf_left == 0) {
            f->mode = M_BUF_CONFIRM;
        }
        return;
    case M_BUF_CONFIRM:
        f->sr = 0x80;
        f->mode = M_STATUS;
        return;
    default:
        flash_cmd_idle(f, a, cmd);
    }
}

int flash_attach(emu_t *e, const uint8_t *image, size_t size) {
    flash_t *f = calloc(1, sizeof(*f));
    f->data = malloc(FLASH_SIZE);
    memset(f->data, 0xFF, FLASH_SIZE);
    memcpy(f->data, image, size < FLASH_SIZE ? size : FLASH_SIZE);
    f->sr = 0x80;
    f->mode = M_ARRAY;
    e->flash = f;
    return cpu_add_mmio(e, FLASH_BASE, FLASH_SIZE, flash_read, flash_write, f);
}

/* Persistent state: the whole array is stored in a file. Loaded over the
 * firmware image at boot (if it has the right size); saved when dirty. */
static char g_state_path[1024];
void flash_set_state(emu_t *e, const char *path) {
    flash_t *f = e->flash;
    FILE *fp;
    snprintf(g_state_path, sizeof g_state_path, "%s", path);
    if (!f || !(fp = fopen(path, "rb"))) return;
    if (fread(f->data, 1, FLASH_SIZE, fp) == FLASH_SIZE) LOG("FLASH", "restored state from %s", path);
    fclose(fp);
}

void flash_save(emu_t *e) {
    flash_t *f = e->flash;
    char tmp[1100];
    FILE *fp;
    if (!f || !f->dirty || !g_state_path[0]) return;
    snprintf(tmp, sizeof tmp, "%s.tmp", g_state_path);
    if (!(fp = fopen(tmp, "wb"))) return;
    if (fwrite(f->data, 1, FLASH_SIZE, fp) == FLASH_SIZE && fclose(fp) == 0) {
        rename(tmp, g_state_path);
        f->dirty = 0;
        LOG("FLASH", "state saved");
    } else { remove(tmp); }
}

void flash_report(emu_t *e) {
    flash_t *f = e->flash;
    char line[1024];
    int n = 0;
    if (!f) return;
    for (unsigned i = 0; i < 256; i++) {
        if (f->rd[i] && n < 900) n += snprintf(line + n, sizeof(line) - (size_t)n, " %02x:%lu", i, f->rd[i]);
        f->rd[i] = 0;
    }
    LOG("FLASHRD", "64K-block reads (x16B):%s", line);
}
