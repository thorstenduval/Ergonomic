#include "bus.h"
#include "log.h"

void bus_add(bus_t *b, io_dev_t dev) {
    if (b->ndevs < BUS_MAX_DEVS) {
        b->devs[b->ndevs++] = dev;
    }
}

static io_dev_t *find(bus_t *b, uint16_t port) {
    for (unsigned i = 0; i < b->ndevs; i++) {
        if (port >= b->devs[i].lo && port <= b->devs[i].hi) {
            return &b->devs[i];
        }
    }
    return 0;
}

static void note_unknown(bus_t *b, uint16_t port, int dir, uint32_t value, int size) {
    for (unsigned i = 0; i < b->nunk; i++) {
        if (b->unk[i].port == port && b->unk[i].dir == dir) {
            b->unk[i].count++;
            return;
        }
    }
    if (b->nunk < BUS_MAX_UNKNOWN) {
        b->unk[b->nunk].port = port;
        b->unk[b->nunk].dir = (uint8_t)dir;
        b->unk[b->nunk].count = 1;
        b->nunk++;
    }
    LOG("IO?", "first %s port 0x%04x size %d%s", dir ? "OUT" : "IN", port, size,
        dir ? "" : "");
    if (dir) {
        LOG("IO?", "   value 0x%x", value);
    }
}

uint32_t bus_in(bus_t *b, uint16_t port, int size) {
    io_dev_t *d = find(b, port);
    if (d && d->in) {
        return d->in(d->ctx, port, size);
    }
    note_unknown(b, port, 0, 0, size);
    return size == 1 ? 0xFFu : size == 2 ? 0xFFFFu : 0xFFFFFFFFu;
}

void bus_out(bus_t *b, uint16_t port, int size, uint32_t value) {
    io_dev_t *d = find(b, port);
    if (d && d->out) {
        d->out(d->ctx, port, size, value);
        return;
    }
    note_unknown(b, port, 1, value, size);
}

void bus_report_unknown(bus_t *b) {
    for (unsigned i = 0; i < b->nunk; i++) {
        LOG("IO?", "%s 0x%04x x%u", b->unk[i].dir ? "OUT" : "IN ", b->unk[i].port,
            b->unk[i].count);
    }
}
