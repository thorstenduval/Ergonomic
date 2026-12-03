/* USB OpenHCI host controller (2 root-hub ports) at PCI 00:13.0.
 * Drivers program it through MMIO at the BAR assigned by the board setup
 * (0xFE0B7000). We run the control, bulk and interrupt lists once per
 * 1 ms virtual frame and talk to at most one device plugged into port 1. */
#include "emu.h"
#include "log.h"
#include "usb.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OHCI_BASE 0xFE0B7000u
static int OHCI_IRQ = 5;

enum { HcRevision = 0, HcControl, HcCommandStatus, HcInterruptStatus, HcInterruptEnable, HcInterruptDisable,
       HcHCCA, HcPeriodCurrentED, HcControlHeadED, HcControlCurrentED, HcBulkHeadED, HcBulkCurrentED,
       HcDoneHead, HcFmInterval, HcFmRemaining, HcFmNumber, HcPeriodicStart, HcLSThreshold,
       HcRhDescriptorA, HcRhDescriptorB, HcRhStatus, HcRhPortStatus1, HcRhPortStatus2, NREGS };

#define INT_WDH (1u << 1)
#define INT_SF  (1u << 2)
#define INT_RHSC (1u << 6)
#define INT_MIE (1u << 31)

static uint32_t R[NREGS];
static usb_dev_t *g_dev;
static uint64_t g_next_frame_ns;
static emu_t *g_emu;
static int g_irq_level;
static uint32_t g_done_head;   /* done queue built during this frame */
static unsigned g_logged;

/* ---- physical memory helpers (DMA) ---- */
static uint32_t rd32(uint32_t a) { uint32_t v = 0; if (a + 4 <= RAM_SIZE) memcpy(&v, g_emu->ram + a, 4); return v; }
static void wr32(uint32_t a, uint32_t v) { if (a + 4 <= RAM_SIZE) memcpy(g_emu->ram + a, &v, 4); }
static void dma_read(uint32_t a, uint8_t *dst, uint32_t n) { for (uint32_t i = 0; i < n; i++) dst[i] = a + i < RAM_SIZE ? g_emu->ram[a + i] : 0; }
static void dma_write(uint32_t a, const uint8_t *src, uint32_t n) { for (uint32_t i = 0; i < n; i++) if (a + i < RAM_SIZE) g_emu->ram[a + i] = src[i]; }

static void update_irq(void) {
    int level = (R[HcInterruptStatus] & R[HcInterruptEnable]) && (R[HcInterruptEnable] & INT_MIE);
    if (level != g_irq_level) { g_irq_level = level; pic_set_irq(g_emu, OHCI_IRQ, level); }
}
static void raise_int(uint32_t bits) { R[HcInterruptStatus] |= bits; update_irq(); }

/* ---- root hub ---- */
#define PS_CCS (1u << 0)
#define PS_PES (1u << 1)
#define PS_PSS (1u << 2)
#define PS_PRS (1u << 4)
#define PS_PPS (1u << 8)
#define PS_CSC (1u << 16)
#define PS_PESC (1u << 17)
#define PS_PRSC (1u << 20)

static unsigned g_reset_pending;
static uint64_t g_reset_done_ns;

void ohci_plug(usb_dev_t *dev) {
    g_dev = dev;
    if (!g_emu) return;
    if (dev) { R[HcRhPortStatus1] |= PS_CCS | PS_CSC; }
    else { R[HcRhPortStatus1] &= ~(PS_CCS | PS_PES); R[HcRhPortStatus1] |= PS_CSC; }
    raise_int(INT_RHSC);
}

static void port_write(unsigned idx, uint32_t v) {
    uint32_t *p = &R[HcRhPortStatus1 + idx];
    if (v & (1u << 0)) *p &= ~PS_PES;            /* ClearPortEnable */
    if (v & (1u << 1)) { if (*p & PS_CCS) *p |= PS_PES; } /* SetPortEnable */
    if (v & (1u << 2)) { if (*p & PS_CCS) *p |= PS_PSS; }  /* SetPortSuspend */
    if (v & (1u << 3)) *p &= ~PS_PSS;            /* ClearSuspendStatus */
    if (v & (1u << 4)) {                         /* SetPortReset */
        if (*p & PS_CCS) { *p |= PS_PRS; g_reset_pending |= 1u << idx; g_reset_done_ns = g_emu->vtime_ns + 10000000ull; if (g_dev) g_dev->addr = 0; }
    }
    if (v & (1u << 8)) *p |= PS_PPS;
    if (v & (1u << 9)) *p &= ~PS_PPS;
    *p &= ~(v & 0x1F0000u);                      /* write 1 to clear change bits */
}

/* ---- list processing ---- */
typedef struct { uint8_t setup[8]; uint8_t resp[4096]; int resp_len, resp_off; uint8_t out[4096]; int out_len; int active; int has_out_stage; } ctl_t;
static ctl_t g_ctl;
static int g_pending_addr = -1;

static void finish_td(uint32_t td_addr, uint32_t td0, int cc, uint32_t cbp, uint32_t *ed_head, uint32_t *ed_toggle, uint32_t next, int halt) {
    td0 = (td0 & 0x0FFFFFFFu) | ((uint32_t)cc << 28);
    if (cc) td0 = (td0 & ~(3u << 26)) | (0u << 26);
    wr32(td_addr, td0);
    wr32(td_addr + 4, cbp);
    wr32(td_addr + 8, g_done_head);   /* chain on the done queue */
    g_done_head = td_addr;
    *ed_head = next;
    (void)ed_toggle; (void)halt;
}

/* Returns 1 if the TD was consumed (continue with the next TD of this ED), 0 to move on. */
static int process_td(uint32_t ed, uint32_t *headp, int is_ctl) {
    uint32_t ed0 = rd32(ed), td_addr = *headp & ~0xFu;
    uint32_t td0 = rd32(td_addr), cbp = rd32(td_addr + 4), next = rd32(td_addr + 8), be = rd32(td_addr + 12);
    unsigned dir_td = (td0 >> 19) & 3, mps = (ed0 >> 16) & 0x7FF, ep = (ed0 >> 7) & 0xF, fa = ed0 & 0x7F;
    int rounding = (td0 >> 18) & 1;
    uint32_t len = cbp ? ((be - cbp) & 0xFFFFFFFFu) + 1 : 0;
    /* a buffer may span two pages: be is in the second page */
    if (cbp && (cbp & ~0xFFFu) != (be & ~0xFFFu)) len = (0x1000 - (cbp & 0xFFF)) + (be & 0xFFF) + 1;
    else if (cbp) len = be - cbp + 1;
    uint8_t buf[4096];
    int cc = 0, nak = 0;
    uint32_t new_cbp = 0;
    unsigned dp = dir_td;
    if (!g_dev || fa != g_dev->addr) { cc = 5; /* DeviceNotResponding */ goto done; }
    if (len > sizeof buf) len = sizeof buf;
    if (ep == 0 && is_ctl) {
        if (dp == 0) { /* SETUP */
            uint8_t st[8]; dma_read(cbp, st, 8);
            memcpy(g_ctl.setup, st, 8); g_ctl.active = 1; g_ctl.out_len = 0; g_ctl.resp_len = 0; g_ctl.resp_off = 0;
            g_ctl.has_out_stage = !(st[0] & 0x80) && (st[6] | st[7] << 8);
            g_pending_addr = (st[0] == 0 && st[1] == 5) ? (st[2] & 0x7F) : -1; /* SET_ADDRESS applies after its status stage */
            if (!g_ctl.has_out_stage) g_ctl.resp_len = g_dev->control(g_dev->ctx, st, 0, 0, g_ctl.resp, sizeof g_ctl.resp);
            if (g_ctl.resp_len < 0) { cc = 4; goto done; } /* STALL */
            new_cbp = 0;
        } else if (dp == 2) { /* IN: data stage or status stage */
            if (len == 0) { /* zero-length status stage */
                if (g_ctl.has_out_stage) { /* (never for IN-status of an OUT with data; handled on OUT status) */ }
                if (g_pending_addr >= 0) { g_dev->addr = (uint8_t)g_pending_addr; g_pending_addr = -1; }
                new_cbp = 0; goto done;
            }
            int left = g_ctl.resp_len > g_ctl.resp_off ? g_ctl.resp_len - g_ctl.resp_off : 0, got = 0;
            while ((uint32_t)got < len && left > 0) {
                int n = left < (int)mps ? left : (int)mps;
                if ((uint32_t)(got + n) > len) n = (int)len - got;
                dma_write(cbp + (uint32_t)got, g_ctl.resp + g_ctl.resp_off, (uint32_t)n);
                g_ctl.resp_off += n; left -= n; got += n;
                if (n < (int)mps) break;
            }
            if ((uint32_t)got < len) { if (!rounding) cc = 9; new_cbp = cbp + (uint32_t)got; } else new_cbp = 0;
        } else { /* OUT: data stage, or the zero-length status stage of a control-write */
            if (len) {
                dma_read(cbp, buf, len);
                if (g_ctl.out_len + (int)len <= (int)sizeof g_ctl.out) { memcpy(g_ctl.out + g_ctl.out_len, buf, len); g_ctl.out_len += (int)len; }
            }
            new_cbp = 0;
        }
        /* control-write with data: run the handler when the status stage (IN, zero length) comes */
        if (dp == 2 && len == 0 && g_ctl.has_out_stage) {
            g_ctl.resp_len = g_dev->control(g_dev->ctx, g_ctl.setup, g_ctl.out, g_ctl.out_len, g_ctl.resp, sizeof g_ctl.resp);
            g_ctl.has_out_stage = 0;
            if (g_ctl.resp_len < 0) { cc = 4; goto done; }
        }
    } else if (dp == 2) { /* bulk / interrupt IN */
        uint32_t got = 0; int short_pkt = 0;
        while (got < len) {
            uint32_t want = len - got < mps ? len - got : mps;
            int n = g_dev->in(g_dev->ctx, (int)ep, buf + got, (int)want);
            if (n < 0) { if (got == 0) { nak = 1; goto done; } break; }
            got += (uint32_t)n;
            if ((uint32_t)n < mps) { short_pkt = 1; break; }
        }
        (void)short_pkt;
        dma_write(cbp, buf, got);
        if (got < len) { if (!rounding) cc = 9; new_cbp = cbp + got; } else new_cbp = 0;
    } else if (dp == 1) { /* bulk / interrupt OUT */
        dma_read(cbp, buf, len);
        g_dev->out(g_dev->ctx, (int)ep, buf, (int)len);
        new_cbp = 0;
    }
done:
    { static unsigned ntd; extern void cpu_trace_now(void); const char *k = getenv("ERGO_TRACE_AT_TD"); if (!nak && k && ++ntd == (unsigned)atoi(k)) cpu_trace_now(); }
    { static unsigned nl; if (!nak && nl++ < 2000) LOG("OHCI", "TD fa=%u ep=%u dp=%u len=%u rnd=%d cc=%d new_cbp=%x mps=%u", fa, ep, dp, len, rounding, cc, new_cbp, mps); }
    if (nak) return 0;
    if (cc) { /* error: complete the TD and halt the endpoint */
        finish_td(td_addr, td0, cc, cc == 9 ? new_cbp : cbp, headp, 0, next, 1);
        wr32(ed + 8, (next & ~0xFu) | 1u | (rd32(ed + 8) & 2u));
        *headp = next | 1u;
        return 0;
    }
    finish_td(td_addr, td0, cc, new_cbp, headp, 0, next, 0);
    wr32(ed + 8, (next & ~0xFu) | (rd32(ed + 8) & 2u));
    *headp = next;
    return 1;
}

static void process_ed_list(uint32_t ed, int is_ctl, int *progress) {
    unsigned guard = 0;
    while (ed && guard++ < 64) {
        uint32_t ed0 = rd32(ed), tail = rd32(ed + 4) & ~0xFu, head = rd32(ed + 8), nexted = rd32(ed + 12);
        if (!(ed0 & (1u << 14)) && !(head & 1) && (head & ~0xFu) != tail && !((ed0 >> 15) & 1)) {
            unsigned n = 0;
            while (((head & ~0xFu) != tail) && !(head & 1) && n++ < 32) {
                uint32_t h = head;
                if (!process_td(ed, &h, is_ctl)) { head = rd32(ed + 8); break; }
                head = h; *progress = 1;
            }
        }
        ed = nexted & ~0xFu;
    }
}

static void dump_list(const char *name, uint32_t ed) {
    unsigned guard = 0;
    while (ed && guard++ < 16) {
        uint32_t e0 = rd32(ed), tl = rd32(ed + 4), hd = rd32(ed + 8), nx = rd32(ed + 12);
        LOG("OHCI", "  %s ED@%x fa=%u ep=%u dir=%u mps=%u K=%u F=%u head=%x tail=%x next=%x", name, ed, e0 & 0x7F, (e0 >> 7) & 15, (e0 >> 11) & 3, (e0 >> 16) & 0x7FF, (e0 >> 14) & 1, (e0 >> 15) & 1, hd, tl, nx);
        uint32_t td = hd & ~0xFu; unsigned k = 0;
        while (td && td != (tl & ~0xFu) && k++ < 3) { LOG("OHCI", "      TD@%x %08x cbp=%x next=%x be=%x", td, rd32(td), rd32(td + 4), rd32(td + 8), rd32(td + 12)); td = rd32(td + 8) & ~0xFu; }
        ed = nx & ~0xFu;
    }
}

static void run_frame(void) {
    int progress = 0;
    uint32_t hcca = R[HcHCCA] & ~0xFFu;
    unsigned ctl = R[HcControl];
    if (((ctl >> 6) & 3) != 2) return; /* not operational */
    R[HcFmNumber] = (R[HcFmNumber] + 1) & 0xFFFF;
    if (hcca) wr32(hcca + 0x80, R[HcFmNumber]);
    R[HcInterruptStatus] |= INT_SF;
    g_done_head = 0;
    { static uint64_t last_dump; if (hcca && (ctl & 4) && g_emu->vtime_ns > last_dump + 5000000000ull) { last_dump = g_emu->vtime_ns; for (int i = 0; i < 32; i++) { uint32_t pe = rd32(hcca + i * 4); if (pe) { char nm[16]; snprintf(nm, sizeof nm, "int%d", i); dump_list(nm, pe); } } } }
    if (hcca && (ctl & (1u << 2))) { /* periodic (interrupt) list */
        uint32_t ed = rd32(hcca + (R[HcFmNumber] & 31) * 4);
        process_ed_list(ed, 0, &progress);
    }
    if (ctl & (1u << 4)) process_ed_list(R[HcControlHeadED], 1, &progress);
    if (ctl & (1u << 5)) process_ed_list(R[HcBulkHeadED], 0, &progress);
    if (g_done_head && hcca && !(R[HcInterruptStatus] & INT_WDH)) {
        wr32(hcca + 0x84, g_done_head | ((R[HcInterruptStatus] & R[HcInterruptEnable]) ? 1u : 0u));
        R[HcInterruptStatus] |= INT_WDH;
    } else if (g_done_head) {
        /* previous done head still unread: leave these TDs for next frame is not possible; chain them */
        uint32_t old = rd32(hcca + 0x84) & ~1u, t = g_done_head;
        while (rd32(t + 8) & ~0xFu) t = rd32(t + 8) & ~0xFu;
        wr32(t + 8, old);
        wr32(hcca + 0x84, g_done_head);
    }
    update_irq();
}

void ohci_poll(emu_t *e) {
    if (!g_emu) return;
    if (g_reset_pending && e->vtime_ns >= g_reset_done_ns) {
        for (unsigned i = 0; i < 2; i++) if (g_reset_pending & (1u << i)) {
            uint32_t *p = &R[HcRhPortStatus1 + i];
            *p &= ~PS_PRS; *p |= PS_PES | PS_PRSC;
        }
        g_reset_pending = 0;
        raise_int(INT_RHSC);
    }
    while (e->vtime_ns >= g_next_frame_ns) {
        g_next_frame_ns += 1000000ull;
        if (g_next_frame_ns + 5000000ull < e->vtime_ns) g_next_frame_ns = e->vtime_ns; /* skip ahead after long idles */
        run_frame();
    }
}

/* ---- MMIO ---- */
static uint64_t ohci_read(void *ctx, uint64_t off, unsigned size) {
    (void)ctx;
    unsigned r = (unsigned)off / 4;
    uint32_t v = r < NREGS ? R[r] : 0;
    if (r == HcRhPortStatus1 || r == HcRhPortStatus2) v |= PS_PPS;
    if (size == 1) v = (v >> (8 * (off & 3))) & 0xFF;
    if (g_logged < 4000 && r != HcFmNumber && r != HcInterruptStatus) { g_logged++; LOG("OHCI", "read  reg %02x -> %08x", (unsigned)off, v); }
    return v;
}

static void ohci_write(void *ctx, uint64_t off, unsigned size, uint64_t val) {
    (void)ctx;
    unsigned r = (unsigned)off / 4;
    uint32_t v = (uint32_t)val;
    if (size != 4 || r >= NREGS) return;
    if (g_logged < 4000) { g_logged++; LOG("OHCI", "write reg %02x <- %08x", (unsigned)off, v); }
    switch (r) {
    case HcControl: R[r] = v; break;
    case HcCommandStatus:
        if (v & 1) { /* host controller reset */
            uint32_t keep = R[HcRhDescriptorA], keepb = R[HcRhDescriptorB], p1 = R[HcRhPortStatus1], p2 = R[HcRhPortStatus2];
            memset(R, 0, sizeof R);
            R[HcRevision] = 0x110; R[HcFmInterval] = 0x2EDF; R[HcLSThreshold] = 0x628;
            R[HcRhDescriptorA] = keep; R[HcRhDescriptorB] = keepb; R[HcRhPortStatus1] = p1; R[HcRhPortStatus2] = p2;
            R[HcControl] = 0; /* USBRESET */
        }
        if ((v & 6) && g_logged < 4000) { g_logged++; dump_list("ctl", R[HcControlHeadED]); dump_list("bulk", R[HcBulkHeadED]); }
        R[r] |= v & 0x0E; /* CLF BLF OCR latch (self-clearing in hardware; lists run every frame anyway) */
        R[r] &= ~0x0E;
        break;
    case HcInterruptStatus: R[r] &= ~v; update_irq(); break;
    case HcInterruptEnable:
        R[r] |= v;
        if ((v & INT_RHSC) && ((R[HcRhPortStatus1] | R[HcRhPortStatus2]) & 0x1F0000u)) R[HcInterruptStatus] |= INT_RHSC; /* pending port change */
        update_irq(); break;
    case HcInterruptDisable: R[HcInterruptEnable] &= ~v; update_irq(); break;
    case HcHCCA: case HcPeriodCurrentED: case HcControlHeadED: case HcControlCurrentED: case HcBulkHeadED: case HcBulkCurrentED:
    case HcDoneHead: case HcFmInterval: case HcFmRemaining: case HcFmNumber: case HcPeriodicStart: case HcLSThreshold:
    case HcRhDescriptorB:
        R[r] = v; break;
    case HcRhDescriptorA: R[r] = (R[r] & ~0xFFFFu) | (v & 0xFF00u & ~0u) | 2; break;
    case HcRhStatus: /* SetGlobalPower etc. ignored; clear LPSC/OCIC */ R[r] &= ~(v & 0x00030000u); break;
    case HcRhPortStatus1: port_write(0, v); break;
    case HcRhPortStatus2: port_write(1, v); break;
    default: break;
    }
}

void ohci_attach(emu_t *e) {
    g_emu = e;
    if (getenv("ERGO_OHCI_IRQ")) OHCI_IRQ = atoi(getenv("ERGO_OHCI_IRQ"));
    R[HcRevision] = 0x110;
    R[HcFmInterval] = 0x2EDF;
    R[HcLSThreshold] = 0x628;
    R[HcRhDescriptorA] = 0x01000302; /* 2 ports, no power switching, 2 ms power-on */
    R[HcRhDescriptorB] = 0;
    R[HcRhPortStatus1] = PS_PPS; R[HcRhPortStatus2] = PS_PPS;
    ohci_plug(klsi_device());
    cpu_add_mmio(e, OHCI_BASE, 0x1000, ohci_read, ohci_write, 0);
}
