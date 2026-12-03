/* Device models. Each owns its state and registers itself on the bus. */
#ifndef ERGO_DEV_H
#define ERGO_DEV_H

#include <stdint.h>

struct emu;

/* ---- 8259 pair ---- */
typedef struct {
    uint8_t irr, isr, imr, vec_base, icw_step, icw4, read_isr, auto_eoi;
    uint8_t init_mode;
} pic_chip_t;

typedef struct {
    pic_chip_t chip[2]; /* [0]=master 0x20, [1]=slave 0xA0 */
    uint16_t line_level; /* raw input levels */
    uint64_t acks[16];   /* statistics: interrupts acknowledged per IRQ */
    uint64_t raised[16];
} pic_t;

void pic_attach(struct emu *e);
void pic_set_irq(struct emu *e, int irq, int level);
/* Highest-priority deliverable vector or -1 (does not acknowledge). */
int pic_pending(struct emu *e);
/* Acknowledge: moves IRQ from IRR to ISR, returns vector. */
int pic_ack(struct emu *e);
void pic_report(struct emu *e);

/* ---- 8254 ---- */
typedef struct {
    uint8_t mode, rw, bcd, latched, hi_phase, gate;
    uint16_t reload, latch_value;
    uint64_t start_ns;   /* virtual time counting began */
    uint64_t next_irq_ns;
    uint8_t out_irq;     /* channel 0 only */
} pit_chan_t;

typedef struct {
    pit_chan_t ch[3];
    uint8_t port61;
} pit_t;

void pit_attach(struct emu *e);
void pit_tick(struct emu *e);

/* ---- RTC / CMOS ---- */
typedef struct {
    uint8_t index;
    uint8_t ram[128];
} cmos_t;
void cmos_attach(struct emu *e);

/* ---- 16550 UART ---- */
typedef struct {
    uint16_t base;
    int irq;
    const char *name;
    uint8_t dll, dlm, ier, lcr, mcr, lsr, msr, scr, fcr, thre_pending, irq_level;
    uint8_t rx[64];
    unsigned rx_head;
    int rx_count;
    char line[256];
    unsigned nline;
} uart_t;
void uart_attach(struct emu *e, uart_t *u, uint16_t base, int irq, const char *name);
void uart_rx_push(struct emu *e, uart_t *u, uint8_t byte);

#endif
