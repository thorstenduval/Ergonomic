/* Host network backend interface (frames are raw Ethernet, no FCS). */
#ifndef ERGO_NET_H
#define ERGO_NET_H
#include <stdint.h>
struct emu;
/* Guest -> network. */
void net_tx(const uint8_t *frame, int len);
/* Called regularly; delivers pending frames to the guest via net_rx_deliver. */
void net_poll(struct emu *e);
void net_rx_deliver(const uint8_t *frame, int len); /* implemented by the NIC model */
void net_init(void);
extern const uint8_t net_guest_mac[6];
#endif
