/* Standalone test of the NAT backend with synthetic guest frames. */
#include "net.h"
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const uint8_t net_guest_mac[6] = {0x00, 0x10, 0x4B, 0xA0, 0xD2, 0x01};
static uint8_t last[4][2048]; static int lastlen[4]; static int nrx;
int net_rx_space(void) { return 200; }
void net_rx_deliver(const uint8_t *f, int len) { int i = nrx++ % 4; memcpy(last[i], f, (size_t)len); lastlen[i] = len; printf("  <- rx frame %d bytes ethertype %02x%02x proto %d\n", len, f[12], f[13], len > 23 ? f[23] : -1); fflush(stdout); }
static void p16(uint8_t *p, int v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void p32(uint8_t *p, uint32_t v) { p16(p, (int)(v >> 16)); p16(p + 2, (int)(v & 0xFFFF)); }
static const uint8_t gwmac[6] = {0x52, 0x55, 0x0A, 0x00, 0x02, 0x02};

static int ip_frame(uint8_t *f, uint32_t dst, int proto, const uint8_t *pl, int pl_len) {
    memcpy(f, gwmac, 6); memcpy(f + 6, net_guest_mac, 6); p16(f + 12, 0x0800);
    uint8_t *ip = f + 14; memset(ip, 0, 20); ip[0] = 0x45; p16(ip + 2, 20 + pl_len); ip[8] = 64; ip[9] = (uint8_t)proto;
    p32(ip + 12, 0x0A00020F); p32(ip + 16, dst); memcpy(ip + 20, pl, (size_t)pl_len);
    return 34 + pl_len;
}
static void pump(int n) { for (int i = 0; i < n; i++) { net_poll(0); usleep(20000); } }

int main(void) {
    uint8_t f[1600], pl[1500];
    /* 1. ARP who-has 10.0.2.2 */
    memset(f, 0xFF, 6); memcpy(f + 6, net_guest_mac, 6); p16(f + 12, 0x0806); p16(f + 14, 1); p16(f + 16, 0x0800); f[18] = 6; f[19] = 4; p16(f + 20, 1);
    memcpy(f + 22, net_guest_mac, 6); p32(f + 28, 0x0A00020F); memset(f + 32, 0, 6); p32(f + 38, 0x0A000202);
    printf("ARP\n"); net_tx(f, 42);
    /* 2. DHCP discover */
    memset(pl, 0, sizeof pl); p16(pl, 68); p16(pl + 2, 67); uint8_t *d = pl + 8; d[0] = 1; d[1] = 1; d[2] = 6; p32(d + 4, 0x1234); memcpy(d + 28, net_guest_mac, 6); p32(d + 236, 0x63825363); d[240] = 53; d[241] = 1; d[242] = 1; d[243] = 255;
    p16(pl + 4, 8 + 244);
    int n = ip_frame(f, 0xFFFFFFFF, 17, pl, 8 + 244); printf("DHCP discover\n"); net_tx(f, n);
    /* 3. ICMP echo to the router */
    memset(pl, 0, 16); pl[0] = 8; p16(pl + 4, 1); p16(pl + 6, 1); n = ip_frame(f, 0x0A000202, 1, pl, 16); printf("ICMP echo to 10.0.2.2\n"); net_tx(f, n);
    /* 4. ICMP echo to 127.0.0.1 via host */
    n = ip_frame(f, 0x7F000001, 1, pl, 16); printf("ICMP echo to host loopback\n"); net_tx(f, n); pump(10);
    /* 5. DNS query via 10.0.2.3 */
    memset(pl, 0, sizeof pl); p16(pl, 5555); p16(pl + 2, 53); uint8_t *q = pl + 8; p16(q, 0xBEEF); p16(q + 2, 0x0100); p16(q + 4, 1);
    int o = 12; const char *labels[] = {"example", "com"}; for (int i = 0; i < 2; i++) { q[o++] = (uint8_t)strlen(labels[i]); memcpy(q + o, labels[i], strlen(labels[i])); o += (int)strlen(labels[i]); } q[o++] = 0; p16(q + o, 1); p16(q + o + 2, 1); o += 4;
    p16(pl + 4, 8 + o); n = ip_frame(f, 0x0A000203, 17, pl, 8 + o); printf("DNS example.com\n"); net_tx(f, n); pump(60);
    /* 6. TCP to the host (10.0.2.2:8123) */
    uint8_t t[40]; memset(t, 0, sizeof t); p16(t, 40000); p16(t + 2, 8123); p32(t + 4, 1000); t[12] = 0x50; t[13] = 2; p16(t + 14, 8192);
    n = ip_frame(f, 0x0A000202, 6, t, 20); printf("TCP SYN\n"); net_tx(f, n); pump(10);
    /* SYN-ACK is the latest frame: grab its seq, then ACK and send an HTTP request */
    {
        const uint8_t *sa = last[(nrx - 1) % 4] + 34; uint32_t sseq = (uint32_t)sa[4] << 24 | sa[5] << 16 | sa[6] << 8 | sa[7];
        uint8_t a[20 + 40]; memset(a, 0, sizeof a); p16(a, 40000); p16(a + 2, 8123); p32(a + 4, 1001); p32(a + 8, sseq + 1); a[12] = 0x50; a[13] = 0x10; p16(a + 14, 8192);
        n = ip_frame(f, 0x0A000202, 6, a, 20); net_tx(f, n);
        const char *req = "GET / HTTP/1.0\r\n\r\n"; int rl = (int)strlen(req);
        memset(a, 0, sizeof a); p16(a, 40000); p16(a + 2, 8123); p32(a + 4, 1001); p32(a + 8, sseq + 1); a[12] = 0x50; a[13] = 0x18; p16(a + 14, 8192); memcpy(a + 20, req, (size_t)rl);
        n = ip_frame(f, 0x0A000202, 6, a, 20 + rl); printf("TCP data (HTTP GET)\n"); net_tx(f, n); pump(30);
        for (int i = 0; i < 4; i++) { int l = lastlen[i]; if (l > 54) { printf("  payload: %.*s\n", l - 54 > 60 ? 60 : l - 54, last[i] + 54); } }
    }
    return 0;
}
