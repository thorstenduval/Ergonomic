/* Port-I/O bus: devices claim inclusive port ranges. */
#ifndef ERGO_BUS_H
#define ERGO_BUS_H

#include <stdint.h>

typedef struct io_dev {
    const char *name;
    uint16_t lo, hi;
    uint32_t (*in)(void *ctx, uint16_t port, int size);
    void (*out)(void *ctx, uint16_t port, int size, uint32_t value);
    void *ctx;
} io_dev_t;

#define BUS_MAX_DEVS 64
#define BUS_MAX_UNKNOWN 256

typedef struct {
    io_dev_t devs[BUS_MAX_DEVS];
    unsigned ndevs;
    /* Unclaimed ports seen so far, each logged once then counted. */
    struct { uint16_t port; uint8_t dir; uint32_t count; } unk[BUS_MAX_UNKNOWN];
    unsigned nunk;
} bus_t;

void bus_add(bus_t *b, io_dev_t dev);
uint32_t bus_in(bus_t *b, uint16_t port, int size);
void bus_out(bus_t *b, uint16_t port, int size, uint32_t value);
void bus_report_unknown(bus_t *b);

#endif
