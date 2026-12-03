/* PC97317 GPIO block (I/O base 0xE0) with the Audrey's touch controller.
 *
 * The panel is an ADS7846-style SPI ADC that the firmware bit-bangs through
 * GPIO pins (devi-kojak, "touch" module). The 32-bit pin word it uses maps:
 *   bits  8..15 -> port A, data at base+0
 *   bits 16..23 -> port B, data at base+4 (bank 0)
 *   bits 24..31 -> port C, data at base+4 (bank 1, SuperIO reg 0x22 bit 7)
 * Touch pins: DIN = bit 14, DCLK = bit 17, CS = bit 18 (active low),
 * DOUT = bit 16 (input), PENIRQ = bit 31 (input, low while touched). */
#include "emu.h"
#include "log.h"
#include <stdlib.h>

#define PIN_DIN   (1u << 14)
#define PIN_CLK   (1u << 17)
#define PIN_CS    (1u << 18)
#define PIN_DOUT  (1u << 16)
#define PIN_PEN   (1u << 31)

int superio_gpio_bank(void);

static struct {
    uint8_t data[3];    /* A, B, C output latches */
    uint8_t cfg[3][4];  /* +0..+3 per port (direction etc.), stored only */
    uint32_t pins;      /* last output pin word */
    int cmd_bits, cmd, out_bits, falling;
    uint16_t result;
    int dout;
} g;

static emu_t *g_e;
volatile unsigned g_adc_count; /* completed ADC conversions (the guest is reading the panel) */

volatile uint64_t g_calib_until; /* virtual ns until which the calibration app counts as running */

/* The calibration app draws its centre target ~(16,17) px away from where it
 * checks the raw reading, so a tap on the visible spinner is rejected. While
 * it runs, taps near the visible centre target are nudged onto the checked spot. */
static void calib_nudge(int *px, int *py) {
    if (g_e->vtime_ns > g_calib_until) return;
    double dx = *px - 336.0, dy = *py - 257.0, d = __builtin_sqrt(dx * dx + dy * dy);
    double w = d <= 24 ? 1.0 : d >= 46 ? 0.0 : (46 - d) / 22.0;
    *px = (int)(*px * (1 - w) + 320 * w + 0.5); /* snap clicks on the spinner to where the app checks */
    *py = (int)(*py * (1 - w) + 240 * w + 0.5);
}

static uint16_t convert(int cmd) {
    int px = g_e->in_x, py = g_e->in_y;
    calib_nudge(&px, &py);
    int a = (cmd >> 4) & 7;
    if (a == 5) return (uint16_t)(px < 0 ? 0 : 200 + px * 3700 / 639); /* X: the panel has a dead margin around the active area */
    if (a == 1) return (uint16_t)(py < 0 ? 0 : 200 + (479 - py) * 3700 / 479); /* Y (panel axis runs bottom-up) */
    if (a == 3) return g_e->in_down ? 0x100 : 0;                /* Z1 */
    if (a == 4) return g_e->in_down ? 0xF00 : 0xFFF;            /* Z2 */
    return 0;
}

static void pins_changed(uint32_t old, uint32_t now) {
    if (now & PIN_CS) { g.cmd_bits = 0; g.cmd = 0; g.out_bits = 0; g.falling = 0; g.dout = 0; return; }
    if (!(old & PIN_CLK) && (now & PIN_CLK)) { /* rising edge: sample DIN */
        if (g.out_bits && g.falling >= 14) { g.out_bits = 0; g.cmd_bits = 0; g.cmd = 0; } /* conversion done: next command */
        if (g.out_bits == 0 && g.cmd_bits < 8) {
            g.cmd = g.cmd << 1 | !!(now & PIN_DIN);
            if (++g.cmd_bits == 8) { g.result = convert(g.cmd); g_adc_count++; g.falling = 0; g.out_bits = 1; if (g_e->in_down && getenv("ERGO_ADC_LOG")) LOG("TOUCH", "adc t=%llums cmd=0x%02x -> %u (pen %d,%d)", (unsigned long long)(g_e->vtime_ns/1000000), g.cmd, g.result, g_e->in_x, g_e->in_y); }
        }
    }
    if ((old & PIN_CLK) && !(now & PIN_CLK) && g.out_bits) { /* falling edge: next output bit */
        int n = g.falling++;
        g.dout = n == 0 ? 0 : (n <= 12 ? (g.result >> (12 - n)) & 1 : 0); /* BUSY, D11..D0 */
    }
}

static uint32_t pin_word(void) {
    return (uint32_t)g.data[0] << 8 | (uint32_t)g.data[1] << 16 | (uint32_t)g.data[2] << 24;
}

static uint32_t gpio_in(void *ctx, uint16_t port, int size) {
    int off = port - 0xE0, p, reg;
    (void)ctx; (void)size;
    if (off < 4) { p = 0; reg = off; } else { p = 1 + superio_gpio_bank(); reg = off - 4; }
    if (reg != 0) return g.cfg[p][reg & 3];
    uint32_t v = g.data[p];
    if (p == 1) v = (v & ~1u) | (g.dout ? 1u : 0);                           /* bit 16 DOUT */
    if (p == 2) v = (v & ~0x80u) | (g_e->in_down ? 0 : 0x80u);               /* bit 31 PENIRQ */
    return v;
}

static void gpio_out(void *ctx, uint16_t port, int size, uint32_t val) {
    int off = port - 0xE0, p, reg;
    (void)ctx; (void)size;
    if (off < 4) { p = 0; reg = off; } else { p = 1 + superio_gpio_bank(); reg = off - 4; }
    if (reg != 0) { g.cfg[p][reg & 3] = (uint8_t)val; return; }
    uint32_t old = pin_word();
    g.data[p] = (uint8_t)val;
    pins_changed(old, pin_word());
}

void gpio_attach(emu_t *e) {
    g_e = e;
    g.dout = 0;
    bus_add(&e->bus, (io_dev_t){"gpio", 0xE0, 0xE7, gpio_in, gpio_out, e});
}

/* Called from the emulation thread each slice: PENIRQ drives IRQ 9. */
void gpio_poll(emu_t *e) {
    static int last;
    int down = e->in_down;
    if (down != last) {
        last = down;
        pic_set_irq(e, 9, down);
        LOG("TOUCH", "pen %s at (%d,%d) t=%llums", down ? "down" : "up", e->in_x, e->in_y, (unsigned long long)(e->vtime_ns / 1000000));
    }
}
