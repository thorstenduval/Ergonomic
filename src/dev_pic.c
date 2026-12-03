#include "dev.h"
#include "emu.h"
#include "log.h"

static pic_t *P(emu_t *e) { return &e->pic; }

static int chip_best(pic_chip_t *c) {
    /* Highest-priority (lowest number) requested, unmasked line that is not
     * blocked by an in-service line of equal/higher priority. */
    uint8_t req = c->irr & (uint8_t)~c->imr;
    for (int i = 0; i < 8; i++) {
        if (c->isr & (1u << i)) {
            return -1; /* fixed priority: in-service blocks lower lines */
        }
        if (req & (1u << i)) {
            return i;
        }
    }
    return -1;
}

static void recompute(emu_t *e) {
    pic_t *p = P(e);
    /* Cascade: slave output drives master IRQ2. */
    int s = chip_best(&p->chip[1]);
    if (s >= 0) {
        p->chip[0].irr |= 1u << 2;
    } else {
        p->chip[0].irr &= (uint8_t)~(1u << 2);
    }
}

void pic_set_irq(emu_t *e, int irq, int level) {
    pic_t *p = P(e);
    pic_chip_t *c = &p->chip[irq >> 3];
    uint8_t bit = (uint8_t)(1u << (irq & 7));
    if (level) {
        p->raised[irq & 15]++;
        c->irr |= bit; /* edge/level treated alike: caller lowers when done */
    } else {
        c->irr &= (uint8_t)~bit;
    }
    recompute(e);
}

int pic_pending(emu_t *e) {
    pic_t *p = P(e);
    int m = chip_best(&p->chip[0]);
    if (m < 0) {
        return -1;
    }
    if (m == 2) {
        int s = chip_best(&p->chip[1]);
        return s < 0 ? -1 : p->chip[1].vec_base + s;
    }
    return p->chip[0].vec_base + m;
}

int pic_ack(emu_t *e) {
    pic_t *p = P(e);
    int m = chip_best(&p->chip[0]);
    if (m < 0) {
        return -1;
    }
    if (m == 2) {
        int s = chip_best(&p->chip[1]);
        if (s < 0) {
            return -1;
        }
        p->chip[1].irr &= (uint8_t)~(1u << s);
        if (!p->chip[1].auto_eoi) p->chip[1].isr |= 1u << s;
        p->chip[0].irr &= (uint8_t)~(1u << 2);
        if (!p->chip[0].auto_eoi) p->chip[0].isr |= 1u << 2;
        p->acks[8 + s]++;
        return p->chip[1].vec_base + s;
    }
    p->chip[0].irr &= (uint8_t)~(1u << m);
    if (!p->chip[0].auto_eoi) p->chip[0].isr |= 1u << m;
    p->acks[m]++;
    return p->chip[0].vec_base + m;
}

static uint32_t pic_in(void *ctx, uint16_t port, int size) {
    emu_t *e = ctx;
    pic_chip_t *c = &P(e)->chip[port >= 0xA0];
    (void)size;
    if (port & 1) {
        return c->imr;
    }
    return c->read_isr ? c->isr : c->irr;
}

static void pic_out(void *ctx, uint16_t port, int size, uint32_t v) {
    emu_t *e = ctx;
    pic_chip_t *c = &P(e)->chip[port >= 0xA0];
    int idx = port >= 0xA0;
    (void)size;
    v &= 0xFF;
    if ((port & 1) == 0) {
        if (v & 0x10) { /* ICW1 */
            c->init_mode = 1;
            c->icw_step = 1;
            c->icw4 = v & 1;
            c->imr = 0;
            c->isr = 0;
            c->irr = 0;
            c->auto_eoi = 0;
            c->read_isr = 0;
            return;
        }
        if (v & 0x08) { /* OCW3 */
            if (v & 0x02) c->read_isr = (v & 1);
            return;
        }
        /* OCW2: EOI */
        if ((v & 0xE0) == 0x20) { /* non-specific */
            for (int i = 0; i < 8; i++) {
                if (c->isr & (1u << i)) { c->isr &= (uint8_t)~(1u << i); break; }
            }
        } else if ((v & 0xE0) == 0x60) { /* specific */
            c->isr &= (uint8_t)~(1u << (v & 7));
        }
        recompute(e);
        return;
    }
    if (c->init_mode) {
        switch (c->icw_step) {
        case 1: c->vec_base = (uint8_t)(v & 0xF8); c->icw_step = 2; break;
        case 2: c->icw_step = c->icw4 ? 3 : 0; if (!c->icw4) c->init_mode = 0; break;
        case 3: c->auto_eoi = (v >> 1) & 1; c->icw_step = 0; c->init_mode = 0; break;
        }
        if (!c->init_mode) {
            LOG("PIC", "chip %d vector base 0x%02x auto_eoi=%d", idx, c->vec_base, c->auto_eoi);
        }
        return;
    }
    c->imr = (uint8_t)v;
    recompute(e);
}

void pic_attach(emu_t *e) {
    bus_add(&e->bus, (io_dev_t){"pic0", 0x20, 0x21, pic_in, pic_out, e});
    bus_add(&e->bus, (io_dev_t){"pic1", 0xA0, 0xA1, pic_in, pic_out, e});
    e->pic.chip[0].imr = 0xFF;
    e->pic.chip[1].imr = 0xFF;
}

void pic_report(emu_t *e) {
    pic_t *p = P(e);
    LOG("PIC", "masks: master=%02x slave=%02x", p->chip[0].imr, p->chip[1].imr);
    for (int i = 0; i < 16; i++) {
        if (p->raised[i] || p->acks[i]) {
            LOG("PIC", "irq %2d raised %llu acked %llu", i, (unsigned long long)p->raised[i],
                (unsigned long long)p->acks[i]);
        }
    }
}
