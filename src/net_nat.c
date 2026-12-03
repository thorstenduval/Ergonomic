/* User-mode NAT for the emulated USB Ethernet adapter. The guest sees a tiny
 * LAN: 10.0.2.0/24, router 10.0.2.2 (ARP, DHCP, ICMP echo), DNS 10.0.2.3
 * (forwarded to the host's resolver), guest 10.0.2.15. Everything else is
 * proxied through ordinary host sockets (TCP streams, UDP datagrams, ICMP
 * echo) so no privileges are needed and the Mac's own network is used. */
#include "emu.h"
#include "log.h"
#include "net.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#define GW_IP    0x0A000202u
#define DNS_IP   0x0A000203u
#define GUEST_IP 0x0A00020Fu
#define MSS 1400
static const uint8_t GW_MAC[6] = {0x52, 0x55, 0x0A, 0x00, 0x02, 0x02};

static unsigned g_ntx, g_nrx;
extern int net_rx_space(void);

/* ---------- helpers ---------- */
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] << 8 | p[1]); }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void wr32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }

static uint32_t csum_add(uint32_t sum, const uint8_t *p, int n) {
    for (; n > 1; n -= 2, p += 2) sum += (uint32_t)(p[0] << 8 | p[1]);
    if (n) sum += (uint32_t)(p[0] << 8);
    return sum;
}
static uint16_t csum_fin(uint32_t sum) { while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16); return (uint16_t)~sum; }

/* Build and deliver an Ethernet+IPv4 frame to the guest. proto payload is already complete. */
static void send_ip(uint32_t src, uint32_t dst, uint8_t proto, const uint8_t *payload, int plen) {
    uint8_t f[1600];
    if (plen + 34 > (int)sizeof f) return;
    memcpy(f, net_guest_mac, 6); memcpy(f + 6, GW_MAC, 6); wr16(f + 12, 0x0800);
    uint8_t *ip = f + 14;
    ip[0] = 0x45; ip[1] = 0; wr16(ip + 2, (uint16_t)(20 + plen)); wr16(ip + 4, 0); wr16(ip + 6, 0x4000);
    ip[8] = 64; ip[9] = proto; wr16(ip + 10, 0); wr32(ip + 12, src); wr32(ip + 16, dst);
    wr16(ip + 10, csum_fin(csum_add(0, ip, 20)));
    memcpy(ip + 20, payload, (size_t)plen);
    g_nrx++;
    net_rx_deliver(f, 34 + plen);
}

static void send_udp(uint32_t src, uint16_t sport, uint32_t dst, uint16_t dport, const uint8_t *data, int len) {
    uint8_t u[1600];
    if (len + 8 > (int)sizeof u - 40) return;
    wr16(u, sport); wr16(u + 2, dport); wr16(u + 4, (uint16_t)(8 + len)); wr16(u + 6, 0);
    memcpy(u + 8, data, (size_t)len);
    send_ip(src, dst, 17, u, 8 + len);
}

/* ---------- ARP ---------- */
static void handle_arp(const uint8_t *f, int len) {
    if (len < 42 || rd16(f + 20) != 1) return; /* request only */
    uint32_t tpa = rd32(f + 38);
    if (tpa != GW_IP && tpa != DNS_IP) return;
    uint8_t r[60] = {0};
    memcpy(r, f + 6, 6); memcpy(r + 6, GW_MAC, 6); wr16(r + 12, 0x0806);
    wr16(r + 14, 1); wr16(r + 16, 0x0800); r[18] = 6; r[19] = 4; wr16(r + 20, 2);
    memcpy(r + 22, GW_MAC, 6); wr32(r + 28, tpa);
    memcpy(r + 32, f + 22, 6); memcpy(r + 38, f + 28, 4);
    net_rx_deliver(r, 60);
}

/* ---------- DHCP ---------- */
static void handle_dhcp(const uint8_t *d, int len) {
    if (len < 240 || d[0] != 1 || rd32(d + 236) != 0x63825363u) return;
    int type = 0;
    for (int i = 240; i + 1 < len && d[i] != 255;) {
        if (d[i] == 0) { i++; continue; }
        if (d[i] == 53 && i + 2 < len) type = d[i + 2];
        i += 2 + d[i + 1];
    }
    if (type != 1 && type != 3) return;
    uint8_t r[400] = {0};
    r[0] = 2; r[1] = 1; r[2] = 6; memcpy(r + 4, d + 4, 4);       /* xid */
    wr32(r + 16, GUEST_IP); wr32(r + 20, GW_IP);                 /* yiaddr, siaddr */
    memcpy(r + 28, d + 28, 16);                                  /* chaddr */
    wr32(r + 236, 0x63825363u);
    int o = 240;
    r[o++] = 53; r[o++] = 1; r[o++] = type == 1 ? 2 : 5;
    r[o++] = 54; r[o++] = 4; wr32(r + o, GW_IP); o += 4;
    r[o++] = 51; r[o++] = 4; wr32(r + o, 86400); o += 4;
    r[o++] = 1; r[o++] = 4; wr32(r + o, 0xFFFFFF00u); o += 4;
    r[o++] = 3; r[o++] = 4; wr32(r + o, GW_IP); o += 4;
    r[o++] = 6; r[o++] = 4; wr32(r + o, DNS_IP); o += 4;
    r[o++] = 28; r[o++] = 4; wr32(r + o, 0x0A0002FFu); o += 4;
    r[o++] = 255;
    /* reply as a broadcast: the client has no address yet */
    uint8_t u[1000]; int ul = o;
    wr16(u, 67); wr16(u + 2, 68); wr16(u + 4, (uint16_t)(8 + ul)); wr16(u + 6, 0); memcpy(u + 8, r, (size_t)ul);
    uint8_t f[1600];
    memset(f, 0xFF, 6); memcpy(f + 6, GW_MAC, 6); wr16(f + 12, 0x0800);
    uint8_t *ip = f + 14;
    ip[0] = 0x45; ip[1] = 0; wr16(ip + 2, (uint16_t)(28 + ul)); wr16(ip + 4, 0); wr16(ip + 6, 0x4000);
    ip[8] = 64; ip[9] = 17; wr16(ip + 10, 0); wr32(ip + 12, GW_IP); wr32(ip + 16, 0xFFFFFFFFu);
    wr16(ip + 10, csum_fin(csum_add(0, ip, 20)));
    memcpy(ip + 20, u, (size_t)(8 + ul));
    LOG("NET", "DHCP %s -> guest %u.%u.%u.%u", type == 1 ? "offer" : "ack", 10, 0, 2, 15);
    net_rx_deliver(f, 34 + 8 + ul);
}

/* ---------- UDP proxy (incl. DNS) ---------- */
#define MAXUDP 64
static struct { int fd; uint16_t gport; uint32_t gdst; uint16_t gdport; int dns; uint64_t last; } udp[MAXUDP];
static uint32_t g_dns_ip;

static uint32_t host_dns(void) {
    if (g_dns_ip) return g_dns_ip;
    FILE *fp = fopen("/etc/resolv.conf", "r");
    char line[200];
    while (fp && fgets(line, sizeof line, fp)) {
        char a[100];
        if (sscanf(line, "nameserver %99s", a) == 1) {
            struct in_addr ia;
            if (inet_pton(AF_INET, a, &ia) == 1) { g_dns_ip = ntohl(ia.s_addr); break; }
        }
    }
    if (fp) fclose(fp);
    if (!g_dns_ip) g_dns_ip = 0x01010101u; /* 1.1.1.1 */
    return g_dns_ip;
}

static void handle_udp(uint32_t dst, const uint8_t *u, int len) {
    uint16_t sport = rd16(u), dport = rd16(u + 2);
    if (len < 8) return;
    const uint8_t *data = u + 8; int dl = len - 8;
    if (dport == 67) { handle_dhcp(data, dl); return; }
    int dns = dst == DNS_IP && dport == 53;
    uint32_t real = dns ? host_dns() : dst;
    int i, freeslot = -1;
    for (i = 0; i < MAXUDP; i++) {
        if (udp[i].fd > 0 && udp[i].gport == sport && udp[i].gdst == dst && udp[i].gdport == dport) break;
        if (udp[i].fd <= 0 && freeslot < 0) freeslot = i;
    }
    if (i == MAXUDP) {
        if (freeslot < 0) return;
        i = freeslot;
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0) return;
        fcntl(fd, F_SETFL, O_NONBLOCK);
        udp[i].fd = fd; udp[i].gport = sport; udp[i].gdst = dst; udp[i].gdport = dport; udp[i].dns = dns;
    }
    struct sockaddr_in sa = {0};
    sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(real); sa.sin_port = htons(dport);
    sendto(udp[i].fd, data, (size_t)dl, 0, (struct sockaddr *)&sa, sizeof sa);
}

/* ---------- ICMP echo ---------- */
#define MAXPING 16
static struct { int fd; uint32_t dst; uint16_t id, seq; } ping[MAXPING];

static void handle_icmp(uint32_t dst, const uint8_t *p, int len) {
    if (len < 8 || p[0] != 8) return;
    if (dst == GW_IP || dst == DNS_IP) { /* answer locally */
        uint8_t r[1600]; memcpy(r, p, (size_t)len); r[0] = 0; wr16(r + 2, 0); wr16(r + 2, csum_fin(csum_add(0, r, len)));
        send_ip(dst, GUEST_IP, 1, r, len);
        return;
    }
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_ICMP); /* unprivileged ICMP on macOS */
    if (fd < 0) return;
    fcntl(fd, F_SETFL, O_NONBLOCK);
    struct sockaddr_in sa = {0}; sa.sin_family = AF_INET; sa.sin_addr.s_addr = htonl(dst);
    sendto(fd, p, (size_t)len, 0, (struct sockaddr *)&sa, sizeof sa);
    for (int i = 0; i < MAXPING; i++) if (ping[i].fd <= 0) { ping[i].fd = fd; ping[i].dst = dst; return; }
    close(fd);
}

/* ---------- TCP proxy ---------- */
enum { T_SYN, T_EST, T_FIN_WAIT, T_CLOSED };
#define MAXTCP 64
typedef struct {
    int used, fd, state, connected, host_eof, host_fin_sent, guest_fin;
    uint16_t gport, dport; uint32_t dst;
    uint32_t snd_nxt, snd_una, rcv_nxt; uint32_t gwin;
    uint8_t *wbuf; int wlen;          /* data from guest waiting to be written to the host socket */
    uint64_t born;
} tcp_t;
static tcp_t tcp[MAXTCP];

static void send_tcp(tcp_t *t, uint8_t flags, const uint8_t *data, int dl) {
    uint8_t s[1600];
    int hl = 20 + ((flags & 2) ? 4 : 0);
    if (hl + dl > 1500 - 20) return;
    wr16(s, t->dport); wr16(s + 2, t->gport); wr32(s + 4, t->snd_nxt); wr32(s + 8, (flags & 0x10) ? t->rcv_nxt : 0);
    s[12] = (uint8_t)(hl / 4 << 4); s[13] = flags; wr16(s + 14, 32768); wr16(s + 16, 0); wr16(s + 18, 0);
    if (flags & 2) { s[20] = 2; s[21] = 4; wr16(s + 22, MSS); }
    if (dl) memcpy(s + hl, data, (size_t)dl);
    uint8_t ph[12]; wr32(ph, t->dst); wr32(ph + 4, GUEST_IP); ph[8] = 0; ph[9] = 6; wr16(ph + 10, (uint16_t)(hl + dl));
    wr16(s + 16, csum_fin(csum_add(csum_add(0, ph, 12), s, hl + dl)));
    send_ip(t->dst, GUEST_IP, 6, s, hl + dl);
    t->snd_nxt += (uint32_t)dl + ((flags & 3) ? 1u : 0u); /* SYN and FIN consume a sequence number */
}

static void tcp_close(tcp_t *t) { if (t->fd > 0) close(t->fd); free(t->wbuf); memset(t, 0, sizeof *t); }

static void send_rst_raw(uint32_t dst, uint16_t dport, uint16_t gport, uint32_t seq, uint32_t ack) {
    tcp_t t = {0}; t.dst = dst; t.dport = dport; t.gport = gport; t.snd_nxt = seq; t.rcv_nxt = ack;
    send_tcp(&t, 0x14, 0, 0);
}

static void handle_tcp(uint32_t dst, const uint8_t *p, int len) {
    if (len < 20) return;
    uint16_t sport = rd16(p), dport = rd16(p + 2);
    uint32_t seq = rd32(p + 4), ack = rd32(p + 8);
    int hl = (p[12] >> 4) * 4; uint8_t fl = p[13];
    if (hl < 20 || hl > len) return;
    const uint8_t *data = p + hl; int dl = len - hl;
    tcp_t *t = 0;
    for (int i = 0; i < MAXTCP; i++) if (tcp[i].used && tcp[i].gport == sport && tcp[i].dport == dport && tcp[i].dst == dst) { t = &tcp[i]; break; }
    if (!t) {
        if (!(fl & 2) || (fl & 0x10)) { if (!(fl & 4)) send_rst_raw(dst, dport, sport, (fl & 0x10) ? ack : 0, seq + (uint32_t)dl + ((fl & 3) ? 1u : 0u)); return; }
        for (int i = 0; i < MAXTCP; i++) if (!tcp[i].used) { t = &tcp[i]; break; }
        if (!t) return;
        memset(t, 0, sizeof *t);
        t->used = 1; t->gport = sport; t->dport = dport; t->dst = dst; t->rcv_nxt = seq + 1; t->snd_nxt = 0x1000u + (uint32_t)(rand() & 0xFFFF) * 16; t->snd_una = t->snd_nxt;
        t->state = T_SYN; t->gwin = rd16(p + 14);
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) { t->used = 0; return; }
        fcntl(fd, F_SETFL, O_NONBLOCK);
        int one = 1; setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
        struct sockaddr_in sa = {0}; sa.sin_family = AF_INET;
        uint32_t real = dst == GW_IP ? 0x7F000001u : dst; /* the "router" is the host itself */
        sa.sin_addr.s_addr = htonl(real); sa.sin_port = htons(dport);
        t->fd = fd; t->born = 1;
        int r = connect(fd, (struct sockaddr *)&sa, sizeof sa);
        if (r == 0) t->connected = 1;
        else if (errno != EINPROGRESS) { send_rst_raw(dst, dport, sport, 0, seq + 1); tcp_close(t); return; }
        LOG("NET", "TCP connect %u.%u.%u.%u:%u", dst >> 24, dst >> 16 & 255, dst >> 8 & 255, dst & 255, dport);
        return;
    }
    if (fl & 4) { tcp_close(t); return; } /* RST */
    t->gwin = rd16(p + 14);
    if (fl & 0x10) { if ((int32_t)(ack - t->snd_una) > 0) t->snd_una = ack; }
    if (t->state == T_SYN) return; /* waiting for the host connect; duplicate SYN ignored */
    if (dl > 0) {
        if (seq == t->rcv_nxt) {
            t->wbuf = realloc(t->wbuf, (size_t)(t->wlen + dl));
            memcpy(t->wbuf + t->wlen, data, (size_t)dl); t->wlen += dl;
            t->rcv_nxt += (uint32_t)dl;
        }
        send_tcp(t, 0x10, 0, 0); /* ACK (also re-ACKs duplicates) */
    }
    if ((fl & 1) && seq + (uint32_t)dl == t->rcv_nxt && !t->guest_fin) {
        t->guest_fin = 1; t->rcv_nxt++;
        send_tcp(t, 0x10, 0, 0);
    }
}

static void tcp_poll(void) {
    for (int i = 0; i < MAXTCP; i++) {
        tcp_t *t = &tcp[i];
        if (!t->used) continue;
        if (t->state == T_SYN) {
            struct pollfd pf = {t->fd, POLLOUT, 0};
            if (t->connected || (poll(&pf, 1, 0) > 0)) {
                int err = 0; socklen_t el = sizeof err;
                getsockopt(t->fd, SOL_SOCKET, SO_ERROR, &err, &el);
                if (err) { send_rst_raw(t->dst, t->dport, t->gport, 0, t->rcv_nxt); tcp_close(t); continue; }
                t->connected = 1; t->state = T_EST;
                send_tcp(t, 0x12, 0, 0); /* SYN|ACK */
            }
            continue;
        }
        /* guest -> host */
        while (t->wlen > 0) {
            ssize_t n = send(t->fd, t->wbuf, (size_t)t->wlen, 0);
            if (n > 0) { memmove(t->wbuf, t->wbuf + n, (size_t)(t->wlen - n)); t->wlen -= (int)n; }
            else { if (n < 0 && errno != EAGAIN && errno != EINTR) { send_rst_raw(t->dst, t->dport, t->gport, t->snd_nxt, t->rcv_nxt); tcp_close(t); } break; }
        }
        if (!t->used) continue;
        if (t->guest_fin && t->wlen == 0 && !t->host_eof) { shutdown(t->fd, SHUT_WR); t->host_eof = 2; }
        /* host -> guest */
        while (!t->host_fin_sent && net_rx_space() > 8) {
            uint32_t inflight = t->snd_nxt - t->snd_una;
            if (inflight + MSS > t->gwin || t->gwin == 0) break;
            uint8_t buf[MSS];
            ssize_t n = recv(t->fd, buf, sizeof buf, 0);
            if (n > 0) { send_tcp(t, 0x18, buf, (int)n); }
            else if (n == 0) { if (t->host_eof != 1) { t->host_eof = 1; } send_tcp(t, 0x11, 0, 0); t->host_fin_sent = 1; break; }
            else { if (errno == EAGAIN || errno == EINTR) break; send_rst_raw(t->dst, t->dport, t->gport, t->snd_nxt, t->rcv_nxt); tcp_close(t); break; }
        }
        if (t->used && t->host_fin_sent && t->guest_fin && (int32_t)(t->snd_una - t->snd_nxt) >= 0) tcp_close(t);
    }
}

/* ---------- entry points ---------- */
void net_init(void) {}

void net_tx(const uint8_t *f, int len) {
    if (len < 14) return;
    g_ntx++;
    uint16_t et = rd16(f + 12);
    if (et == 0x0806) { handle_arp(f, len); return; }
    if (et != 0x0800 || len < 34) return;
    const uint8_t *ip = f + 14;
    int ihl = (ip[0] & 15) * 4, tl = rd16(ip + 2);
    if ((ip[0] >> 4) != 4 || ihl < 20 || tl > len - 14 || tl < ihl) return;
    uint32_t dst = rd32(ip + 16);
    const uint8_t *pl = ip + ihl; int pll = tl - ihl;
    switch (ip[9]) {
    case 17: handle_udp(dst, pl, pll); break;
    case 6: handle_tcp(dst, pl, pll); break;
    case 1: handle_icmp(dst, pl, pll); break;
    default: break;
    }
}

void net_poll(struct emu *e) {
    (void)e;
    uint8_t buf[2048];
    for (int i = 0; i < MAXUDP; i++) {
        if (udp[i].fd <= 0) continue;
        for (int k = 0; k < 4; k++) {
            ssize_t n = recv(udp[i].fd, buf, sizeof buf, 0);
            if (n <= 0) break;
            send_udp(udp[i].gdst, udp[i].gdport, GUEST_IP, udp[i].gport, buf, (int)n);
            if (udp[i].dns) { close(udp[i].fd); udp[i].fd = 0; break; } /* DNS: one answer per socket */
        }
    }
    for (int i = 0; i < MAXPING; i++) {
        if (ping[i].fd <= 0) continue;
        ssize_t n = recv(ping[i].fd, buf, sizeof buf, 0);
        if (n > 0) {
            int off = (buf[0] >> 4) == 4 ? (buf[0] & 15) * 4 : 0; /* macOS includes the IP header */
            if (n - off >= 8 && buf[off] == 0) send_ip(ping[i].dst, GUEST_IP, 1, buf + off, (int)n - off);
            close(ping[i].fd); ping[i].fd = 0;
        }
    }
    tcp_poll();
}
