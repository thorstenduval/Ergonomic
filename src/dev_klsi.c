/* USB Ethernet adapter model: Kawasaki LSI KL5KUSB101 as sold by 3Com
 * (3C19250 / 3C460 family, vendor 0x0506). Audrey's USB stack only binds to
 * 3Com vendor IDs; its driver ("KAW:") skips firmware download when
 * bcdDevice == 0x0202 and then configures the adapter with vendor requests.
 * Frames on the bulk pipes carry a 2-byte little-endian length header. */
#include "emu.h"
#include "log.h"
#include "net.h"
#include "usb.h"

#include <stdlib.h>
#include <string.h>

const uint8_t net_guest_mac[6] = {0x00, 0x10, 0x4B, 0xA0, 0xD2, 0x01}; /* 3Com OUI */

static const uint8_t dev_desc[18] = {
    18, 1, 0x10, 0x01, 0xFF, 0x00, 0xFF, 8,         /* USB 1.10, vendor class, ep0 mps 8 */
    0x06, 0x05, 0xE8, 0x03,                         /* vid 0x0506 (3Com), pid 0x03E8 */
    0x02, 0x02,                                     /* bcdDevice 0x0202 = firmware loaded */
    0, 0, 0, 1 };
static const uint8_t cfg_desc[] = {
    9, 2, 39, 0, 1, 1, 0, 0x80, 50,                 /* configuration, bus powered */
    9, 4, 0, 0, 3, 0xFF, 0, 0, 0,                   /* interface 0: 3 endpoints, vendor class */
    7, 5, 0x81, 2, 64, 0, 0,                        /* bulk IN  ep1 (rx) */
    7, 5, 0x02, 2, 64, 0, 0,                        /* bulk OUT ep2 (tx) */
    7, 5, 0x83, 3, 8, 0, 255 };                     /* interrupt IN ep3 */

#define QLEN 256
static struct { uint8_t *data; int len; } rxq[QLEN];
static unsigned rq_head, rq_tail;
static int cur_off = -1;          /* offset into the current rx URB payload (header + frame) */
static int zlp_pending;
static usb_dev_t g_usb;
static unsigned g_nctl, g_nbulk;

void net_rx_deliver(const uint8_t *frame, int len) {
    if (len <= 0 || len > 1600 || rq_head - rq_tail >= QLEN) return;
    uint8_t *b = malloc((size_t)len + 2);
    b[0] = (uint8_t)len; b[1] = (uint8_t)(len >> 8);
    memcpy(b + 2, frame, (size_t)len);
    rxq[rq_head % QLEN].data = b; rxq[rq_head % QLEN].len = len + 2;
    rq_head++;
}

int net_rx_space(void) { return QLEN - (int)(rq_head - rq_tail); }

static int klsi_control(void *ctx, const uint8_t *s, const uint8_t *out, int out_len, uint8_t *in, int in_max) {
    (void)ctx; (void)out;
    unsigned type = s[0], req = s[1], val = s[2] | s[3] << 8, idx = s[4] | s[5] << 8, len = s[6] | s[7] << 8;
    if (g_nctl++ < 80) LOG("KLSI", "ctl type=%02x req=%02x val=%04x idx=%04x len=%u out=%d", type, req, val, idx, len, out_len);
    int n;
    if ((type & 0x60) == 0) { /* standard */
        switch (req) {
        case 6: /* GET_DESCRIPTOR */
            if ((val >> 8) == 1) { n = 18; memcpy(in, dev_desc, 18); }
            else if ((val >> 8) == 2) { n = (int)sizeof cfg_desc; memcpy(in, cfg_desc, sizeof cfg_desc); }
            else return -1; /* no strings */
            return n < (int)len ? n : (int)len;
        case 8: in[0] = 1; return 1;       /* GET_CONFIGURATION */
        case 0: in[0] = 0; in[1] = 0; return 2; /* GET_STATUS */
        default: return 0;                  /* SET_ADDRESS, SET_CONFIGURATION, SET_INTERFACE, CLEAR_FEATURE... */
        }
    }
    /* vendor requests (KLSI command set) */
    if (type & 0x80) {
        memset(in, 0, (size_t)in_max);
        switch (req) {
        case 0x00: /* GET_ETHERNET_DESC: size, rsvd, rsvd, mac[6], stats mask(4), segment size(2), mc filters(2), rsvd */
            in[0] = 18; memcpy(in + 3, net_guest_mac, 6);
            in[13] = 0xEA; in[14] = 0x05; /* 1514 */
            in[15] = 16;
            return len < 18 ? (int)len : 18;
        case 0x07: memcpy(in, net_guest_mac, 6); return len < 6 ? (int)len : 6; /* GET_TEMPORARY_MAC */
        default: return (int)len < in_max ? (int)len : in_max;
        }
    }
    return 0; /* SET_* vendor commands: accepted */
}

static int klsi_in(void *ctx, int ep, uint8_t *buf, int max) {
    (void)ctx;
    if (ep != 1) return -1; /* interrupt endpoint: nothing to report */
    if (zlp_pending) { zlp_pending = 0; return 0; }
    if (cur_off < 0) {
        if (rq_head == rq_tail) return -1;
        cur_off = 0;
    }
    int total = rxq[rq_tail % QLEN].len, n = total - cur_off < max ? total - cur_off : max;
    memcpy(buf, rxq[rq_tail % QLEN].data + cur_off, (size_t)n);
    cur_off += n;
    if (cur_off >= total) {
        free(rxq[rq_tail % QLEN].data); rxq[rq_tail % QLEN].data = 0;
        rq_tail++; cur_off = -1;
        if (n == max) zlp_pending = 1;  /* exact multiple of the packet size ends with a ZLP */
    }
    return n;
}

static void klsi_out(void *ctx, int ep, const uint8_t *buf, int len) {
    (void)ctx;
    if (ep != 2) return;
    while (len >= 2) {
        int fl = buf[0] | buf[1] << 8;
        if (fl == 0 || fl + 2 > len) break;
        if (g_nbulk++ < 20) LOG("KLSI", "tx frame %d bytes", fl);
        net_tx(buf + 2, fl);
        len -= fl + 2; buf += fl + 2;
        break; /* one frame per URB */
    }
}

usb_dev_t *klsi_device(void) {
    g_usb.ctx = 0; g_usb.control = klsi_control; g_usb.in = klsi_in; g_usb.out = klsi_out; g_usb.ep0_mps = 8;
    return &g_usb;
}
