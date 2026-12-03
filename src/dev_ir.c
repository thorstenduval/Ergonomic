/* Audrey IR keyboard. The keyboard talks to devi-kojak's "ir" module over
 * UART2 (0x2F8, IRQ3): the module expands received bytes LSB-first into a bit
 * stream and decodes
 *     leader   : 011 011 011
 *     byte 1,2 : 8 data bits LSB first + odd-parity bit; each bit is sent as
 *                "0" (value 0) or "01" (value 1)
 *     trailer  : 011 011
 * The low byte of the 16-bit payload is the key code: 1..0x7f = key make,
 * code|0x80 = key break, 0x80 = all keys up. Codes index the driver's
 * key_table (see ir_tables.h). While a key is held the keyboard repeats the
 * make frame (without it the driver's repeat timer declares the keyboard dead). */
#include "emu.h"
#include "ir_tables.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REPEAT_NS 100000000ull

static struct { int code; uint64_t next; } g_held;
/* Bytes are released at the line rate (1496 baud, ~6.7 ms per byte). */
static uint8_t g_q[1024]; static unsigned g_qh, g_qn; static uint64_t g_q_next;
#define BYTE_NS 6700000ull

typedef struct { uint8_t b[256]; unsigned n; } bits_t;
static void put(bits_t *s, int v) { s->b[s->n++] = (uint8_t)v; }
static void put_sym(bits_t *s, int bit) { put(s, 0); if (bit) put(s, 1); }
static void put_byte(bits_t *s, unsigned v) {
    int ones = 0;
    for (int i = 0; i < 8; i++) { put_sym(s, (v >> i) & 1); ones += (v >> i) & 1; }
    put_sym(s, ones & 1 ? 0 : 1); /* odd parity */
}

static void send_frame(emu_t *e, unsigned code) {
    bits_t s = {{0}, 0};
    uint8_t out[40] = {0};
    for (int i = 0; i < 3; i++) { put(&s, 0); put(&s, 1); put(&s, 1); }
    put_byte(&s, 0x00);
    put_byte(&s, code);
    for (int i = 0; i < 2; i++) { put(&s, 0); put(&s, 1); put(&s, 1); }
    /* The decoder rejects chunks of 5 bytes or fewer, so pad the front of the
     * frame with idle (1) bits until the chunk is at least 6 bytes long and does
     * not end in a 0xFF byte (which the driver treats as noise). */
    unsigned lead = 0, nbytes;
    for (;; lead++) {
        memset(out, 0, sizeof out);
        unsigned total = lead + s.n;
        nbytes = (total + 7) / 8;
        for (unsigned i = 0; i < nbytes * 8; i++) {
            int bit = (i < lead || i - lead >= s.n) ? 1 : s.b[i - lead]; /* idle line = 1 */
            if (bit) out[i / 8] |= (uint8_t)(1u << (i % 8));
        }
        if (out[nbytes - 1] == 0xFF) continue;
        if (nbytes >= 6) break;
    }
    if (g_qn + nbytes + 1 < sizeof g_q) {
        g_q[(g_qh + g_qn++) % sizeof g_q] = (uint8_t)nbytes;
        for (unsigned i = 0; i < nbytes; i++) g_q[(g_qh + g_qn++) % sizeof g_q] = out[i];
    }
    (void)e;
}

/* code: IR key code 1..127 */
void ir_key_code(emu_t *e, int code, int down) {
    if (code <= 0 || code > 127) return;
    if (down) {
        send_frame(e, (unsigned)code);
        g_held.code = code;
        g_held.next = e->vtime_ns + 400000000ull; /* typematic delay */
    } else {
        send_frame(e, (unsigned)code | 0x80);
        if (g_held.code == code) g_held.code = 0;
    }
}

/* set-1 scancode (ext = E0 prefix) */
void ir_key_scan(emu_t *e, int scan, int ext, int down) {
    ir_key_code(e, scan >= 0 && scan < 128 ? (ext ? ir_by_ext[scan] : ir_by_scan[scan]) : 0, down);
}

void ir_poll(emu_t *e) {
    /* The driver decodes each received chunk as a whole frame, so a frame is
     * delivered in one piece, with a gap between frames. */
    if (g_qn && e->vtime_ns >= g_q_next && e->com2.rx_count == 0) {
        unsigned n = g_q[g_qh];
        g_qh = (g_qh + 1) % sizeof g_q; g_qn--;
        for (unsigned i = 0; i < n; i++) { uart_rx_push(e, &e->com2, g_q[g_qh]); g_qh = (g_qh + 1) % sizeof g_q; g_qn--; }
        g_q_next = e->vtime_ns + 30000000ull;
    }
    if (g_held.code && e->vtime_ns >= g_held.next) {
        send_frame(e, (unsigned)g_held.code);
        g_held.next = e->vtime_ns + REPEAT_NS;
    }
}

/* Scheduled typing for the headless tool: one char every 80 ms from start_ns. */
static struct { char text[256]; uint64_t start; unsigned pos; int phase; int shifted; uint64_t next; } g_type;
void ir_type_text(const char *text, uint64_t start_ns) {
    snprintf(g_type.text, sizeof g_type.text, "%s", text);
    g_type.start = start_ns; g_type.next = start_ns; g_type.pos = 0; g_type.phase = 0;
}

static const char k_shift_from[] = "~!@#$%^&*()_+{}|:\"<>?";
static const char k_shift_to[]   = "`1234567890-=[]\\;',./";

void ir_type_poll(emu_t *e) {
    if (!g_type.text[0] || g_type.pos >= strlen(g_type.text) || e->vtime_ns < g_type.next) return;
    unsigned char c = (unsigned char)g_type.text[g_type.pos];
    int shift = 0, base = c;
    if (c >= 'A' && c <= 'Z') { shift = 1; base = c + 32; }
    else { const char *p = strchr(k_shift_from, c); if (p && c) { shift = 1; base = k_shift_to[p - k_shift_from]; } }
    int code = c == '\n' ? ir_by_scan[0x1c] : ir_by_ascii[base & 127];
    switch (g_type.phase) {
    case 0: if (shift) ir_key_code(e, ir_by_scan[0x2a], 1); g_type.phase = 1; break;
    case 1: ir_key_code(e, code, 1); g_type.phase = 2; break;
    case 2: ir_key_code(e, code, 0); g_type.phase = 3; break;
    case 3: if (shift) ir_key_code(e, ir_by_scan[0x2a], 0); g_type.phase = 0; g_type.pos++; break;
    }
    g_type.next = e->vtime_ns + 60000000ull;
}

/* Front-panel buttons: 0-4 = the five buttons to the right of the screen
 * (top to bottom), 5 = round button, 6 = knob push, 7/8 = knob turn. The panel
 * controller reports them on the same IR/UART2 link as the keyboard. */
static int g_front_code[9] = {0x66, 0x67, 0x64, 0x63, 0x62, 0x65, 0x5a, 0x63, 0x5a}; /* Datebook, Browser, Address Book, Actions Palette (all verified by user), On/Off (unknown), Mail (verified), knob push (unknown), knob turn */ /* Datebook, Browser, Address Book, Actions (guess), On/Off (unknown), Mail, knob push (unknown), knob turn */
void front_button(emu_t *e, int idx, int down) {
    if (idx < 0 || idx >= 9) return;
    int code = g_front_code[idx];
    if (getenv("ERGO_FRONT_CODE")) code = (int)strtol(getenv("ERGO_FRONT_CODE"), 0, 16);
    ir_key_code(e, code, down);
}
