/* Minimal USB device model interface used by the OHCI host controller. */
#ifndef ERGO_USB_H
#define ERGO_USB_H
#include <stdint.h>

typedef struct usb_dev {
    void *ctx;
    /* Control transfer: `setup` is the 8-byte SETUP packet; `out` / `out_len` is
     * the OUT data stage (if any). Return the number of bytes written to `in`
     * (IN data stage, may be 0), or -1 to STALL. */
    int (*control)(void *ctx, const uint8_t *setup, const uint8_t *out, int out_len, uint8_t *in, int in_max);
    /* IN token on endpoint `ep`: copy up to max bytes; return length, 0 = empty
     * packet, -1 = NAK (nothing to send). */
    int (*in)(void *ctx, int ep, uint8_t *buf, int max);
    /* OUT packet on endpoint `ep`. */
    void (*out)(void *ctx, int ep, const uint8_t *buf, int len);
    uint8_t addr;     /* assigned by SET_ADDRESS (kept by the host controller) */
    uint8_t ep0_mps;
} usb_dev_t;

struct emu;
void ohci_attach(struct emu *e);
void ohci_poll(struct emu *e);
/* Plug a device into root-hub port 1 (NULL unplugs). */
usb_dev_t *klsi_device(void);
void ohci_plug(usb_dev_t *dev);
#endif
