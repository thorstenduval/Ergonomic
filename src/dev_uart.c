/* 16550 UART. Transmit is instantaneous and logged line-by-line; the
 * THR-empty interrupt follows the real chip's set/clear rules, which drivers
 * depend on (IIR read or THR write clears it). Receive FIFO arrives later. */
#include "dev.h"
#include "emu.h"
#include "log.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static void flush_line(uart_t *u) {
    if (u->nline) {
        u->line[u->nline] = 0;
        LOG(u->name, "%s", u->line);
        u->nline = 0;
    }
}

/* Recompute the interrupt output and drive the PIC input. */
static void update_irq(emu_t *e, uart_t *u) {
    int level = ((u->rx_count > 0) && (u->ier & 1)) || (u->thre_pending && (u->ier & 2));
    if (level != u->irq_level) {
        u->irq_level = (uint8_t)level;
        pic_set_irq(e, u->irq, level);
    }
}

const char *machine_proc_name(emu_t *e, uint32_t cr3, char *buf, size_t n);

/* UART2 carries the infrared keyboard for devi-kojak. The serial driver
 * (devc-ser8250) also attaches to it as /dev/ser2 and would swallow the bytes;
 * on the real machine the port is in IR mode and that driver sees nothing. */
static int hidden_from_reader(emu_t *e, uart_t *u) {
    static uint32_t last_cr3; static int last_hide;
    if (u != &e->com2) return 0;
    uint32_t cr3 = cpu_reg(e, UC_X86_REG_CR3);
    if (cr3 != last_cr3) {
        char nm[40] = {0};
        machine_proc_name(e, cr3, nm, sizeof nm);
        last_hide = strncmp(nm, "devc-ser", 8) == 0;
        last_cr3 = cr3;
    }
    return last_hide;
}

static uint32_t uart_in(void *ctx, uint16_t port, int size) {
    emu_t *e = ((void **)ctx)[0];
    uart_t *u = ((void **)ctx)[1];
    int reg = port - u->base;
    uint32_t v;
    (void)size;
    switch (reg) {
    case 0:
        if (u->lcr & 0x80) return u->dll;
        if (u->rx_count > 0 && !hidden_from_reader(e, u)) {
            v = u->rx[u->rx_head];
            u->rx_head = (u->rx_head + 1) % sizeof(u->rx);
            u->rx_count--;
            { static unsigned c; if (getenv("ERGO_UART_HEX") && c++ < 400) LOG(u->name, "RX %02x t=%llums eip=%08x cr3=%08x", v, (unsigned long long)(e->vtime_ns / 1000000), cpu_reg(e, UC_X86_REG_EIP), cpu_reg(e, UC_X86_REG_CR3)); }
            update_irq(e, u);
            return v;
        }
        return 0;
    case 1: { static unsigned c; if (getenv("ERGO_UART_HEX") && u->base == 0x2F8 && c++ < 50) LOG(u->name, "IER read=%02x", u->ier); return (u->lcr & 0x80) ? u->dlm : u->ier; }
    case 2:
        v = (u->fcr & 1) ? 0xC0 : 0x00;
        if (u->rx_count > 0 && (u->ier & 1) && !hidden_from_reader(e, u)) {
            return v | 0x04;
        }
        if (u->thre_pending && (u->ier & 2)) {
            u->thre_pending = 0; /* reading IIR acknowledges THRE */
            update_irq(e, u);
            return v | 0x02;
        }
        return v | 0x01;
    case 3: return u->lcr;
    case 4: return u->mcr;
    case 5: { uint32_t r = 0x60 | (u->rx_count > 0 && !hidden_from_reader(e, u) ? 0x01 : 0x00); static unsigned c; if (getenv("ERGO_UART_HEX") && u->base == 0x2F8 && c++ < 300) LOG(u->name, "LSR=%02x eip=%08x t=%llums", r, cpu_reg(e, UC_X86_REG_EIP), (unsigned long long)(e->vtime_ns / 1000000)); return r; } /* THRE, TEMT, DR */
    case 6: return 0xB0; /* MSR: DCD DSR CTS */
    default: return u->scr;
    }
}

static void uart_out(void *ctx, uint16_t port, int size, uint32_t v) {
    emu_t *e = ((void **)ctx)[0];
    uart_t *u = ((void **)ctx)[1];
    int reg = port - u->base;
    (void)size;
    v &= 0xFF;
    switch (reg) {
    case 0:
        if (u->lcr & 0x80) { u->dll = (uint8_t)v; break; }
        { static int hx = -1; static unsigned cnt; if (hx < 0) hx = getenv("ERGO_UART_HEX") != 0; if (hx && cnt++ < 400) LOG(u->name, "TX %02x t=%llums", v, (unsigned long long)(e->vtime_ns / 1000000)); }
        if (v == '\n' || v == '\r') { flush_line(u); }
        else if (u->nline < sizeof(u->line) - 1) { u->line[u->nline++] = (char)v; }
        else { flush_line(u); }
        u->thre_pending = 1; /* transmitter empties instantly */
        update_irq(e, u);
        break;
    case 1:
        if (getenv("ERGO_UART_HEX") && u->base == 0x2F8) LOG(u->name, "IER/DLM write %02x lcr=%02x", v, u->lcr);
        if (u->lcr & 0x80) { u->dlm = (uint8_t)v; break; }
        if ((v & 2) && !(u->ier & 2)) {
            u->thre_pending = 1; /* enabling THRE int with an empty THR fires */
        }
        u->ier = (uint8_t)v;
        update_irq(e, u);
        break;
    case 2: u->fcr = (uint8_t)v; break;
    case 3:
        u->lcr = (uint8_t)v;
        if (!(v & 0x80) && (u->dll || u->dlm)) {
            unsigned div = u->dll | (u->dlm << 8);
            LOG(u->name, "baud divisor %u (%u baud)", div, 115200 / div);
        }
        break;
    case 4: u->mcr = (uint8_t)v; break;
    case 7: u->scr = (uint8_t)v; break;
    }
}

void uart_attach(emu_t *e, uart_t *u, uint16_t base, int irq, const char *name) {
    /* ctx = {emu, uart}; leaked on purpose, lives as long as the machine. */
    void **ctx = malloc(2 * sizeof(void *));
    ctx[0] = e;
    ctx[1] = u;
    u->base = base;
    u->irq = irq;
    u->name = name;
    bus_add(&e->bus, (io_dev_t){name, base, (uint16_t)(base + 7), uart_in, uart_out, ctx});
}

void uart_rx_push(emu_t *e, uart_t *u, uint8_t byte) {
    if (u->rx_count < (int)sizeof(u->rx)) {
        u->rx[(u->rx_head + u->rx_count) % sizeof(u->rx)] = byte;
        u->rx_count++;
        update_irq(e, u);
    }
}
