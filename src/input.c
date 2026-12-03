/* Host input -> guest devices. The GUI thread only queues events; the
 * emulation thread drains them between CPU slices, so no device state is
 * touched from two threads. Pen-up is held back so every tap lasts at least
 * MIN_TAP_NS of emulated time -- the touch driver samples the panel on its own
 * schedule and would miss a real mouse click, which is only ~80 ms long. */
#include "emu.h"

#include <pthread.h>

#define MIN_TAP_NS 120000000ull   /* minimum hold once the guest has sampled */
#define MAX_TAP_NS 2500000000ull  /* give up waiting for the guest after this */
extern volatile unsigned g_adc_count;
static unsigned g_adc_at_down;
#define QN 256

typedef struct { int type, a, b, c; } ev_t;
static ev_t g_q[QN];
static unsigned g_qh, g_qt;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static void push(int type, int a, int b, int c) {
    pthread_mutex_lock(&g_mu);
    if (((g_qt + 1) % QN) != g_qh) { g_q[g_qt] = (ev_t){type, a, b, c}; g_qt = (g_qt + 1) % QN; }
    pthread_mutex_unlock(&g_mu);
}

void input_pointer(emu_t *e, int x, int y, int down) { (void)e; push(0, x, y, down); }
/* keycode: set-1 scancode, +0x100 for E0-prefixed keys. */
void input_key(emu_t *e, int keycode, int down) { (void)e; push(1, keycode, down, 0); }
void input_front(emu_t *e, int idx, int down) { (void)e; push(2, idx, down, 0); }

static struct { int pending; int x, y; uint64_t not_before; uint64_t down_at; } g_pen;

/* Emulation thread: apply queued events. */
void input_drain(emu_t *e) {
    for (;;) {
        ev_t ev;
        pthread_mutex_lock(&g_mu);
        int have = g_qh != g_qt;
        if (have) { ev = g_q[g_qh]; g_qh = (g_qh + 1) % QN; }
        pthread_mutex_unlock(&g_mu);
        if (!have) break;
        if (ev.type == 0) {
            if (ev.c) { g_pen.pending = 0; e->in_x = ev.a; e->in_y = ev.b; if (!e->in_down) { g_pen.down_at = e->vtime_ns; g_adc_at_down = g_adc_count; } e->in_down = 1; }
            else if (e->in_down) {
                g_pen.x = ev.a; g_pen.y = ev.b;
                g_pen.pending = 1; /* released by the check below once the guest has seen the touch */
            }
        } else if (ev.type == 1) ir_key_scan(e, ev.a & 0xFF, ev.a >> 8, ev.b);
        else front_button(e, ev.a, ev.b);
    }
    if (g_pen.pending) {
        int sampled = g_adc_count - g_adc_at_down >= 4 && e->vtime_ns >= g_pen.down_at + MIN_TAP_NS;
        if (!sampled && e->vtime_ns < g_pen.down_at + MAX_TAP_NS) return;
    }
    if (g_pen.pending) { e->in_x = g_pen.x; e->in_y = g_pen.y; e->in_down = 0; g_pen.pending = 0; }
}
