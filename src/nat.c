/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A user-mode IPv4 network (see nat.h).
 *
 * TCP is a small server-side stack: each connection the caller opens is
 * answered here once the real connection from this machine is made, and
 * the bytes are carried across.  It acknowledges every segment at once,
 * takes segments only in order, keeps to the caller's window and MSS,
 * retransmits on a timer that learns the line's round trip, and sends no
 * more than the line has room for, so a slow modem is not buried.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "conn.h"
#include "log.h"
#include "lookup.h"
#include "nat.h"
#include "net.h"

#define MAX_TCP   64
#define MAX_UDP   32
#define MAX_DNS   16           /* lookups at once */
#define SNDBUF    32768          /* from the host, waiting for the caller */
#define UDP_IDLE  60000          /* ms before an unused UDP socket closes */
#define TIME_WAIT 5000           /* ms a closed connection keeps answering */
#define RTO_INIT  3000
#define RTO_MIN   1000
#define RTO_MAX   60000
#define MAX_TRIES 10
#define PKT       2048

enum { P_ICMP = 1, P_TCP = 6, P_UDP = 17 };
enum { F_FIN = 1, F_SYN = 2, F_RST = 4, F_PSH = 8, F_ACK = 16 };
enum { T_CONNECTING, T_SYNACK, T_OPEN, T_DONE };

#define SEQ_LT(a, b)  ((int32_t)((uint32_t)(a) - (uint32_t)(b)) < 0)
#define SEQ_LE(a, b)  ((int32_t)((uint32_t)(a) - (uint32_t)(b)) <= 0)

typedef struct tcb tcb;
struct tcb {
    tcb *next;
    sm2_nat *nat;
    int state;
    unsigned long rip;          /* the address the caller connected to */
    int rport, lport;           /* its port, and the caller's */
    sm2_conn *conn;
    uint32_t iss, snd_una, snd_nxt, snd_wnd, rcv_nxt;
    int mss;
    unsigned char *buf;         /* from snd_una on */
    int bl;
    int host_eof, fin_sent, fin_acked, guest_fin, paused, probe;
    long long rto_at;
    int rto, tries;
    int timing;                 /* measuring the segment that ends at rtt_seq */
    uint32_t rtt_seq;
    long long rtt_t;
    int srtt, rttvar;           /* ms, scaled as in RFC 6298 (x8, x4) */
    int last_wnd;
    long long dead_at;
    char tag[128];
};

typedef struct udpf udpf;
struct udpf {
    udpf *next;
    sm2_nat *nat;
    int lport;
    sm2_sock s;
    long long last;
};

typedef struct dnsq dnsq;
struct dnsq {
    dnsq *next;
    sm2_nat *nat;
    sm2_lookup *k;
    int sport, qend;
    unsigned char q[520];
    char name[256];
};

struct sm2_nat {
    sm2_loop *loop;
    sm2_nat_cfg cfg;
    sm2_nat_link link;
    char tag[64];
    int mtu;
    unsigned id;
    uint32_t isn;
    tcb *tcbs;
    int ntcb;
    udpf *udps;
    int nudp;
    dnsq *dnsqs;
    int ndns;
    int warned;
};

void sm2_nat_defaults(sm2_nat_cfg *c)
{
    c->client = 0x0A00020FUL;     /* 10.0.2.15 */
    c->gateway = 0x0A000202UL;    /* 10.0.2.2 */
    c->dns = 0x0A000203UL;        /* 10.0.2.3 */
    c->localhost = 1;
    c->internet = 1;
}

/* ---- bytes ---- */

static unsigned get16(const unsigned char *p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t get32(const unsigned char *p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }
static void put32(unsigned char *p, uint32_t v)
{
    p[0] = (unsigned char)(v >> 24); p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);  p[3] = (unsigned char)v;
}

static uint32_t csum_add(uint32_t sum, const unsigned char *p, int n)
{
    int i;
    for (i = 0; i + 1 < n; i += 2) sum += (uint32_t)p[i] << 8 | p[i + 1];
    if (n & 1) sum += (uint32_t)p[n - 1] << 8;
    return sum;
}

static unsigned csum_fold(uint32_t sum)
{
    while (sum >> 16) sum = (sum & 0xFFFF) + (sum >> 16);
    return ~sum & 0xFFFF;
}

static uint32_t pseudo(unsigned long src, unsigned long dst, int proto, int len)
{
    unsigned char ph[12];
    put32(ph, (uint32_t)src);
    put32(ph + 4, (uint32_t)dst);
    ph[8] = 0;
    ph[9] = (unsigned char)proto;
    put16(ph + 10, (unsigned)len);
    return csum_add(0, ph, 12);
}

/* ---- addresses ---- */

static int in_lan(const sm2_nat *n, unsigned long ip) { return (ip & 0xFFFFFF00UL) == (n->cfg.gateway & 0xFFFFFF00UL); }

/* Where a packet for ip really goes from here, or 0 when it goes nowhere. */
static unsigned long host_ip(const sm2_nat *n, unsigned long ip)
{
    if (ip == n->cfg.gateway) return n->cfg.localhost ? 0x7F000001UL : 0;
    if (in_lan(n, ip)) return 0;
    if ((ip >> 24) == 0 || (ip >> 24) == 127 || ip >= 0xE0000000UL) return 0;
    return n->cfg.internet ? ip : 0;
}

/* And back: what the caller is told a reply came from. */
static unsigned long guest_ip(const sm2_nat *n, unsigned long ip)
{
    return (ip >> 24) == 127 && n->cfg.localhost ? n->cfg.gateway : ip;
}

/* ---- packets out ---- */

/* An IPv4 packet around payload (whose own checksum is already in place). */
static int ip_out(sm2_nat *n, int proto, unsigned long src, unsigned long dst,
                  const unsigned char *payload, int plen)
{
    unsigned char p[PKT];
    int len = 20 + plen;
    if (len > n->mtu || len > PKT) return 0;            /* too big for the line: lost */
    p[0] = 0x45;
    p[1] = 0;
    put16(p + 2, (unsigned)len);
    put16(p + 4, ++n->id & 0xFFFF);
    put16(p + 6, 0);
    p[8] = 64;
    p[9] = (unsigned char)proto;
    put16(p + 10, 0);
    put32(p + 12, (uint32_t)src);
    put32(p + 16, (uint32_t)dst);
    put16(p + 10, csum_fold(csum_add(0, p, 20)));
    memcpy(p + 20, payload, (size_t)plen);
    return n->link.send(n->link.ctx, p, len);
}

static int udp_out(sm2_nat *n, unsigned long src, int sport, int dport, const unsigned char *d, int dlen)
{
    unsigned char u[PKT];
    unsigned c;
    if (dlen + 8 > PKT) return 0;
    put16(u, (unsigned)sport);
    put16(u + 2, (unsigned)dport);
    put16(u + 4, (unsigned)(dlen + 8));
    put16(u + 6, 0);
    memcpy(u + 8, d, (size_t)dlen);
    c = csum_fold(csum_add(pseudo(src, n->cfg.client, P_UDP, dlen + 8), u, dlen + 8));
    put16(u + 6, c ? c : 0xFFFF);
    return ip_out(n, P_UDP, src, n->cfg.client, u, dlen + 8);
}

/* One TCP segment to the caller, from rip:rport to lport. */
static int seg_out(sm2_nat *n, unsigned long rip, int rport, int lport, int flags,
                   uint32_t seq, uint32_t ack, int wnd, int mss, const unsigned char *d, int dlen)
{
    unsigned char t[PKT];
    int hl = mss ? 24 : 20;
    if (hl + dlen > PKT) return 0;
    put16(t, (unsigned)rport);
    put16(t + 2, (unsigned)lport);
    put32(t + 4, seq);
    put32(t + 8, ack);
    t[12] = (unsigned char)((hl / 4) << 4);
    t[13] = (unsigned char)flags;
    put16(t + 14, (unsigned)(wnd > 65535 ? 65535 : wnd < 0 ? 0 : wnd));
    put16(t + 16, 0);
    put16(t + 18, 0);
    if (mss) { t[20] = 2; t[21] = 4; put16(t + 22, (unsigned)mss); }
    if (dlen) memcpy(t + hl, d, (size_t)dlen);
    put16(t + 16, csum_fold(csum_add(pseudo(rip, n->cfg.client, P_TCP, hl + dlen), t, hl + dlen)));
    return ip_out(n, P_TCP, rip, n->cfg.client, t, hl + dlen);
}

/* ---- TCP ---- */

static int our_wnd(const tcb *t)
{
    if (!t->conn || t->guest_fin) return 65535;
    return sm2_conn_room(t->conn);
}

static int seg(tcb *t, int flags, uint32_t seq, const unsigned char *d, int dlen)
{
    int w = our_wnd(t);
    int r = seg_out(t->nat, t->rip, t->rport, t->lport, flags, seq, t->rcv_nxt, w, 0, d, dlen);
    if (r == 0 && (flags & F_ACK)) t->last_wnd = w;
    return r;
}

static void ack_now(tcb *t) { seg(t, F_ACK, t->snd_nxt, NULL, 0); }

static void tcb_free(tcb *t)
{
    sm2_nat *n = t->nat;
    tcb **pp;
    for (pp = &n->tcbs; *pp; pp = &(*pp)->next)
        if (*pp == t) { *pp = t->next; break; }
    n->ntcb--;
    if (t->conn) sm2_conn_free(t->conn);
    free(t->buf);
    free(t);
}

static void tcb_reset(tcb *t)
{
    seg(t, F_RST | F_ACK, t->snd_nxt, NULL, 0);
    tcb_free(t);
}

static long long now_ms(const tcb *t) { return sm2_loop_now(t->nat->loop); }

static void arm(tcb *t) { t->rto_at = now_ms(t) + t->rto; }

/* Send what the window and the line allow. */
static void output(tcb *t)
{
    if (t->state != T_OPEN) return;
    for (;;) {
        int inflight = (int)(t->snd_nxt - t->snd_una) - (t->fin_sent ? 1 : 0);
        int avail = t->bl - inflight;
        int wnd = (int)t->snd_wnd;
        if (t->probe && wnd == 0) wnd = 1;
        if (avail > 0 && !t->fin_sent) {
            int len = wnd - inflight;
            if (len <= 0) break;
            if (len > avail) len = avail;
            if (len > t->mss) len = t->mss;
            if (seg(t, F_ACK | F_PSH, t->snd_nxt, t->buf + inflight, len)) break;
            if (!t->timing) { t->timing = 1; t->rtt_seq = t->snd_nxt + (uint32_t)len; t->rtt_t = now_ms(t); }
            if (t->snd_nxt == t->snd_una) arm(t);
            t->snd_nxt += (uint32_t)len;
            t->probe = 0;
            continue;
        }
        if (avail == 0 && t->host_eof && !t->fin_sent) {
            if (seg(t, F_FIN | F_ACK, t->snd_nxt, NULL, 0)) break;
            if (t->snd_nxt == t->snd_una) arm(t);
            t->snd_nxt++;
            t->fin_sent = 1;
        }
        break;
    }
    if (t->snd_wnd == 0 && t->bl > 0 && !t->rto_at) arm(t);   /* to probe the window */
}

static void maybe_done(tcb *t)
{
    if (t->state == T_OPEN && t->guest_fin && t->fin_acked) {
        t->state = T_DONE;
        t->dead_at = now_ms(t) + TIME_WAIT;
        t->rto_at = 0;
        if (t->conn) { sm2_conn_close_after_flush(t->conn); t->conn = NULL; }
    }
}

static void conn_connected(void *ctx)
{
    tcb *t = (tcb *)ctx;
    LOGD(t->tag, "connected");
    t->state = T_SYNACK;
    seg_out(t->nat, t->rip, t->rport, t->lport, F_SYN | F_ACK, t->iss, t->rcv_nxt,
            our_wnd(t), t->nat->mtu - 40, NULL, 0);
    arm(t);
}

static void conn_failed(void *ctx, int refused, const char *why)
{
    tcb *t = (tcb *)ctx;
    (void)refused;
    LOGI(t->tag, "%s", why);
    seg_out(t->nat, t->rip, t->rport, t->lport, F_RST | F_ACK, 0, t->rcv_nxt, 0, 0, NULL, 0);
    tcb_free(t);
}

static void conn_data(void *ctx, const unsigned char *d, int n)
{
    tcb *t = (tcb *)ctx;
    int room = SNDBUF - t->bl;
    if (n > room) {
        if (!t->nat->warned) { LOGW(t->tag, "too much from the host; data lost"); t->nat->warned = 1; }
        n = room;
    }
    memcpy(t->buf + t->bl, d, (size_t)n);
    t->bl += n;
    if (!t->paused && t->conn && SNDBUF - t->bl < 8192) { t->paused = 1; sm2_conn_pause(t->conn, 1); }
    output(t);
}

static void conn_closed(void *ctx)
{
    tcb *t = (tcb *)ctx;
    LOGD(t->tag, "the host closed");
    t->host_eof = 1;
    if (t->conn) { sm2_conn_free(t->conn); t->conn = NULL; }
    output(t);
    maybe_done(t);
}

static void set_sink(tcb *t)
{
    sm2_conn_sink cs;
    cs.connected = conn_connected;
    cs.failed = conn_failed;
    cs.data = conn_data;
    cs.closed = conn_closed;
    cs.ctx = t;
    sm2_conn_set_sink(t->conn, &cs);
}

static tcb *find_tcb(sm2_nat *n, unsigned long rip, int rport, int lport)
{
    tcb *t;
    for (t = n->tcbs; t; t = t->next)
        if (t->rip == rip && t->rport == rport && t->lport == lport) return t;
    return NULL;
}

/* A reset for a segment that belongs to nothing. */
static void reply_rst(sm2_nat *n, unsigned long rip, int rport, int lport, int flags,
                      uint32_t seq, uint32_t ack, int dlen)
{
    if (flags & F_RST) return;
    if (flags & F_ACK) seg_out(n, rip, rport, lport, F_RST, ack, 0, 0, 0, NULL, 0);
    else seg_out(n, rip, rport, lport, F_RST | F_ACK, 0,
                 seq + (uint32_t)dlen + ((flags & F_SYN) ? 1 : 0) + ((flags & F_FIN) ? 1 : 0), 0, 0, NULL, 0);
}

static void new_tcb(sm2_nat *n, unsigned long rip, int rport, int lport, uint32_t seq,
                    int wnd, int mss)
{
    char host[32], err[200];
    unsigned long hip = host_ip(n, rip);
    tcb *t;
    sm2_conn_sink none;

    if (!hip || n->ntcb >= MAX_TCP) {
        reply_rst(n, rip, rport, lport, F_SYN, seq, 0, 0);
        return;
    }
    t = (tcb *)calloc(1, sizeof *t);
    if (!t) abort();
    t->buf = (unsigned char *)malloc(SNDBUF);
    if (!t->buf) abort();
    t->nat = n;
    t->rip = rip;
    t->rport = rport;
    t->lport = lport;
    t->rcv_nxt = seq + 1;
    n->isn += 0x10000u + (uint32_t)sm2_loop_now(n->loop) * 250u;
    t->iss = n->isn;
    t->snd_una = t->snd_nxt = t->iss + 1;
    t->snd_wnd = (uint32_t)wnd;
    t->mss = mss < n->mtu - 40 ? mss : n->mtu - 40;
    if (t->mss < 64) t->mss = 64;
    t->rto = RTO_INIT;
    sm2_ip_text(hip, host, sizeof host);
    {
        char shown[32];
        sm2_ip_text(rip, shown, sizeof shown);
        snprintf(t->tag, sizeof t->tag, "%s tcp %s:%d", n->tag, shown, rport);
    }
    memset(&none, 0, sizeof none);
    t->conn = sm2_conn_connect(n->loop, host, rport, SM2_CONN_RAW, &none, err, sizeof err);
    if (!t->conn) {
        LOGI(t->tag, "%s", err);
        free(t->buf);
        free(t);
        reply_rst(n, rip, rport, lport, F_SYN, seq, 0, 0);
        return;
    }
    LOGI(t->tag, "the caller connects (port %d)", lport);
    set_sink(t);
    t->next = n->tcbs;
    n->tcbs = t;
    n->ntcb++;
}

static void tcp_in(sm2_nat *n, unsigned long src, unsigned long dst, const unsigned char *p, int len)
{
    int hl, flags, lport, rport, dlen, wnd, mss = 536;
    uint32_t seq, ack;
    const unsigned char *d;
    tcb *t;

    if (len < 20) return;
    hl = (p[12] >> 4) * 4;
    if (hl < 20 || hl > len) return;
    if (csum_fold(csum_add(pseudo(src, dst, P_TCP, len), p, len)) != 0) return;
    lport = (int)get16(p);
    rport = (int)get16(p + 2);
    seq = get32(p + 4);
    ack = get32(p + 8);
    flags = p[13];
    wnd = (int)get16(p + 14);
    d = p + hl;
    dlen = len - hl;
    if (flags & F_SYN) {
        int i = 20;
        while (i < hl) {
            if (p[i] == 0) break;
            if (p[i] == 1) { i++; continue; }
            if (i + 1 >= hl || p[i + 1] < 2) break;
            if (p[i] == 2 && p[i + 1] == 4 && i + 3 < hl) mss = (int)get16(p + i + 2);
            i += p[i + 1];
        }
    }

    t = find_tcb(n, dst, rport, lport);
    if (!t) {
        if ((flags & (F_SYN | F_ACK | F_RST)) == F_SYN) new_tcb(n, dst, rport, lport, seq, wnd, mss);
        else reply_rst(n, dst, rport, lport, flags, seq, ack, dlen);
        return;
    }
    if (flags & F_RST) {
        LOGD(t->tag, "the caller reset it");
        tcb_free(t);
        return;
    }
    if (t->state == T_CONNECTING) return;            /* its SYN again: still connecting */
    if (t->state == T_DONE) {
        if (flags & F_FIN) seg_out(n, t->rip, t->rport, t->lport, F_ACK, t->snd_nxt, t->rcv_nxt, 65535, 0, NULL, 0);
        return;
    }
    if (flags & F_SYN) {
        if (t->state == T_SYNACK)
            seg_out(n, t->rip, t->rport, t->lport, F_SYN | F_ACK, t->iss, t->rcv_nxt,
                    our_wnd(t), n->mtu - 40, NULL, 0);
        else ack_now(t);
        return;
    }
    if (!(flags & F_ACK)) return;
    if (t->state == T_SYNACK) {
        if (ack != t->iss + 1) { reply_rst(n, t->rip, t->rport, t->lport, flags, seq, ack, dlen); return; }
        t->state = T_OPEN;
        t->rto_at = 0;
        t->tries = 0;
        LOGD(t->tag, "open");
    }

    /* what it acknowledges */
    if (SEQ_LT(t->snd_nxt, ack)) { ack_now(t); return; }
    if (SEQ_LE(t->snd_una, ack)) {
        int acked = (int)(ack - t->snd_una);
        t->snd_wnd = (uint32_t)wnd;
        t->tries = 0;                                        /* it is still there */
        if (acked > 0) {
            int data = acked;
            if (t->fin_sent && ack == t->snd_nxt) { data--; t->fin_acked = 1; }
            if (data > t->bl) data = t->bl;
            memmove(t->buf, t->buf + data, (size_t)(t->bl - data));
            t->bl -= data;
            t->snd_una = ack;
            if (t->timing && SEQ_LE(t->rtt_seq, ack)) {
                int r = (int)(now_ms(t) - t->rtt_t);
                t->timing = 0;
                if (!t->srtt) { t->srtt = r * 8; t->rttvar = r * 2; }
                else {
                    int e = r - t->srtt / 8;
                    t->srtt += e;
                    t->rttvar += (e < 0 ? -e : e) - t->rttvar / 4;
                }
                t->rto = t->srtt / 8 + t->rttvar;
                if (t->rto < RTO_MIN) t->rto = RTO_MIN;
                if (t->rto > RTO_MAX) t->rto = RTO_MAX;
            }
            t->rto_at = 0;
            if (t->snd_una != t->snd_nxt) arm(t);
            if (t->paused && t->conn && t->bl < SNDBUF / 2) { t->paused = 0; sm2_conn_pause(t->conn, 0); }
        }
    }

    /* what it sends */
    if (dlen > 0 || (flags & F_FIN)) {
        if (seq == t->rcv_nxt && !t->guest_fin) {
            int took = dlen;
            if (dlen > 0 && t->conn) took = sm2_conn_write(t->conn, d, dlen);
            t->rcv_nxt += (uint32_t)took;
            if ((flags & F_FIN) && took == dlen) {
                t->rcv_nxt++;
                t->guest_fin = 1;
                LOGD(t->tag, "the caller closed");
                if (t->conn) sm2_conn_shutdown_write(t->conn);
            }
        }
        ack_now(t);
    }
    output(t);
    maybe_done(t);
}

static void tcp_poll(sm2_nat *n, long long now)
{
    tcb *t = n->tcbs, *next;
    for (; t; t = next) {
        next = t->next;
        if (t->state == T_DONE) {
            if (now >= t->dead_at) tcb_free(t);
            continue;
        }
        if (t->rto_at && now >= t->rto_at) {
            if (++t->tries > MAX_TRIES) {
                LOGI(t->tag, "the caller stopped answering");
                tcb_reset(t);
                continue;
            }
            t->rto_at = 0;
            t->timing = 0;
            if (t->state == T_SYNACK) {
                seg_out(n, t->rip, t->rport, t->lport, F_SYN | F_ACK, t->iss, t->rcv_nxt,
                        our_wnd(t), n->mtu - 40, NULL, 0);
                t->rto = t->rto * 2 > RTO_MAX ? RTO_MAX : t->rto * 2;
                arm(t);
                continue;
            }
            if (t->snd_una != t->snd_nxt) {          /* go back to the oldest unacknowledged byte */
                t->snd_nxt = t->snd_una;
                t->fin_sent = 0;
                t->rto = t->rto * 2 > RTO_MAX ? RTO_MAX : t->rto * 2;
            } else if (t->snd_wnd == 0 && t->bl > 0) {
                t->probe = 1;
                t->rto = t->rto * 2 > RTO_MAX ? RTO_MAX : t->rto * 2;
            }
            output(t);
            if (!t->rto_at && t->snd_una != t->snd_nxt) arm(t);
            continue;
        }
        if (t->state == T_OPEN) {
            int w = our_wnd(t);
            /* tell it the window opened again */
            if (t->last_wnd < t->mss && w >= 2 * t->mss) ack_now(t);
            output(t);
        }
    }
}

/* ---- UDP ---- */

static void udp_readable(void *ctx, sm2_sock s)
{
    udpf *u = (udpf *)ctx;
    sm2_nat *n = u->nat;
    unsigned char buf[PKT];
    sm2_addr from;
    int len;
    while ((len = sm2_udp_recv(s, buf, (int)sizeof buf - 28, &from)) >= 0) {
        unsigned long src = guest_ip(n, from.ip);
        if (in_lan(n, src) && src != n->cfg.gateway) continue;
        udp_out(n, src, from.port, u->lport, buf, len);
        u->last = sm2_loop_now(n->loop);
    }
}

static void udp_free(sm2_nat *n, udpf *u)
{
    udpf **pp;
    for (pp = &n->udps; *pp; pp = &(*pp)->next)
        if (*pp == u) { *pp = u->next; break; }
    n->nudp--;
    sm2_loop_unwatch(n->loop, u->s);
    sm2_sock_close(u->s);
    free(u);
}

/* The DNS server at 10.0.2.3: A records from this machine's own lookups,
 * made on a thread (lookup.h) so that a slow resolver stalls no call. */

/* The reply to q (its question ends at qend): ip when an is set. */
static void dns_reply(sm2_nat *n, int sport, const unsigned char *q, int qend, int rcode, int an, unsigned long ip)
{
    unsigned char r[600];
    int end = qend;
    memcpy(r, q, (size_t)qend);
    if (an) {
        unsigned char *p = r + end;
        put16(p, 0xC00C);                                    /* the name in the question */
        put16(p + 2, 1);
        put16(p + 4, 1);
        put32(p + 6, 60);
        put16(p + 10, 4);
        put32(p + 12, (uint32_t)ip);
        end += 16;
    }
    r[2] = (unsigned char)(0x80 | (q[2] & 0x79));             /* a response; opcode and RD as asked */
    r[3] = (unsigned char)(0x80 | rcode);                    /* recursion available */
    put16(r + 4, qend > 12 ? 1 : 0);
    put16(r + 6, (unsigned)an);
    put16(r + 8, 0);
    put16(r + 10, 0);
    udp_out(n, n->cfg.dns, 53, sport, r, end);
}

static void dns_looked_up(void *ctx, int ok, unsigned long ip)
{
    dnsq *d = (dnsq *)ctx;
    sm2_nat *n = d->nat;
    dnsq **pp;
    for (pp = &n->dnsqs; *pp; pp = &(*pp)->next)
        if (*pp == d) { *pp = d->next; break; }
    n->ndns--;
    if (ok) ip = guest_ip(n, ip);
    if (!ok || (ip >> 24) == 127) {                          /* none, or this machine with the gateway off */
        LOGD(n->tag, "dns %s: no address", d->name);
        dns_reply(n, d->sport, d->q, d->qend, 3, 0, 0);
    } else {
        LOGD(n->tag, "dns %s is %lu.%lu.%lu.%lu", d->name, ip >> 24, ip >> 16 & 255, ip >> 8 & 255, ip & 255);
        dns_reply(n, d->sport, d->q, d->qend, 0, 1, ip);
    }
    free(d);
}

static void dns_answer(sm2_nat *n, int sport, const unsigned char *q, int qlen)
{
    char name[256];
    int i = 12, nl = 0, qtype;
    dnsq *d;

    if (qlen < 12 || (q[2] & 0x80) || qlen > 512) return;
    if (get16(q + 4) != 1) { dns_reply(n, sport, q, 12, 1, 0, 0); return; }        /* one question, please */
    if ((q[2] >> 3 & 15) != 0) { dns_reply(n, sport, q, 12, 4, 0, 0); return; }    /* a standard query only */
    for (;;) {
        int l;
        if (i >= qlen) { dns_reply(n, sport, q, 12, 1, 0, 0); return; }
        l = q[i++];
        if (l == 0) break;
        if (l > 63 || i + l > qlen || nl + l + 1 >= (int)sizeof name) { dns_reply(n, sport, q, 12, 1, 0, 0); return; }
        if (nl) name[nl++] = '.';
        memcpy(name + nl, q + i, (size_t)l);
        nl += l;
        i += l;
    }
    name[nl] = 0;
    if (i + 4 > qlen) { dns_reply(n, sport, q, 12, 1, 0, 0); return; }
    qtype = (int)get16(q + i);
    if (qtype != 1 || get16(q + i + 2) != 1 || !nl) {        /* only A records here: none of the rest */
        dns_reply(n, sport, q, i + 4, nl ? 0 : 3, 0, 0);
        return;
    }
    if (n->ndns >= MAX_DNS) { dns_reply(n, sport, q, i + 4, 2, 0, 0); return; }
    d = (dnsq *)calloc(1, sizeof *d);
    if (!d) abort();
    d->nat = n;
    d->sport = sport;
    memcpy(d->q, q, (size_t)(i + 4));
    d->qend = i + 4;
    snprintf(d->name, sizeof d->name, "%s", name);
    d->k = sm2_lookup_start(n->loop, name, dns_looked_up, d);
    if (!d->k) { free(d); dns_reply(n, sport, q, i + 4, 2, 0, 0); return; }
    d->next = n->dnsqs;
    n->dnsqs = d;
    n->ndns++;
}

static void udp_in(sm2_nat *n, unsigned long src, unsigned long dst, const unsigned char *p, int len)
{
    int sport, dport, ulen;
    unsigned long hip;
    udpf *u;
    sm2_addr to;

    if (len < 8) return;
    ulen = (int)get16(p + 4);
    if (ulen < 8 || ulen > len) return;
    if (get16(p + 6) && csum_fold(csum_add(pseudo(src, dst, P_UDP, ulen), p, ulen)) != 0) return;
    sport = (int)get16(p);
    dport = (int)get16(p + 2);
    if (dst == n->cfg.dns) {
        if (dport == 53) dns_answer(n, sport, p + 8, ulen - 8);
        return;
    }
    hip = host_ip(n, dst);
    if (!hip) return;
    for (u = n->udps; u; u = u->next)
        if (u->lport == sport) break;
    if (!u) {
        char err[200];
        sm2_sock s;
        if (n->nudp >= MAX_UDP) return;
        s = sm2_udp_bind("", 0, err, sizeof err);
        if (s == SM2_BAD_SOCK) { LOGW(n->tag, "udp: %s", err); return; }
        u = (udpf *)calloc(1, sizeof *u);
        if (!u) abort();
        u->nat = n;
        u->lport = sport;
        u->s = s;
        u->next = n->udps;
        n->udps = u;
        n->nudp++;
        sm2_loop_watch(n->loop, s, udp_readable, u);
    }
    u->last = sm2_loop_now(n->loop);
    to.ip = hip;
    to.port = dport;
    sm2_udp_send(u->s, p + 8, ulen - 8, &to);
}

/* ---- ICMP ---- */

static void icmp_in(sm2_nat *n, unsigned long dst, const unsigned char *p, int len)
{
    unsigned char r[PKT];
    if (len < 8 || len > PKT || p[0] != 8) return;           /* echo requests only */
    if (dst != n->cfg.gateway && dst != n->cfg.dns) return;
    if (csum_fold(csum_add(0, p, len)) != 0) return;
    memcpy(r, p, (size_t)len);
    r[0] = 0;                                                /* echo reply */
    put16(r + 2, 0);
    put16(r + 2, csum_fold(csum_add(0, r, len)));
    ip_out(n, P_ICMP, dst, n->cfg.client, r, len);
}

/* ---- the network ---- */

void sm2_nat_input(sm2_nat *n, const unsigned char *p, int len)
{
    int hl, tl;
    unsigned long src, dst;
    if (len < 20 || (p[0] >> 4) != 4) return;
    hl = (p[0] & 15) * 4;
    tl = (int)get16(p + 2);
    if (hl < 20 || tl < hl || tl > len) return;
    if (csum_fold(csum_add(0, p, hl)) != 0) return;
    if (get16(p + 6) & 0x3FFF) return;                       /* fragments: not taken */
    src = get32(p + 12);
    dst = get32(p + 16);
    if (src != n->cfg.client) return;
    switch (p[9]) {
    case P_TCP:  tcp_in(n, src, dst, p + hl, tl - hl); break;
    case P_UDP:  udp_in(n, src, dst, p + hl, tl - hl); break;
    case P_ICMP: icmp_in(n, dst, p + hl, tl - hl); break;
    default: break;
    }
}

void sm2_nat_poll(sm2_nat *n)
{
    long long now = sm2_loop_now(n->loop);
    udpf *u, *next;
    tcp_poll(n, now);
    for (u = n->udps; u; u = next) {
        next = u->next;
        if (now - u->last > UDP_IDLE) udp_free(n, u);
    }
}

sm2_nat *sm2_nat_new(sm2_loop *loop, const sm2_nat_cfg *cfg, const sm2_nat_link *link,
                     const char *tag)
{
    sm2_nat *n = (sm2_nat *)calloc(1, sizeof *n);
    if (!n) abort();
    n->loop = loop;
    n->cfg = *cfg;
    n->link = *link;
    n->mtu = 1500;
    n->isn = (uint32_t)sm2_now_ms() * 2654435761u;
    snprintf(n->tag, sizeof n->tag, "%s", tag);
    return n;
}

void sm2_nat_set_mtu(sm2_nat *n, int mtu)
{
    n->mtu = mtu < 296 ? 296 : mtu > 1500 ? 1500 : mtu;
}

int sm2_nat_ntcp(const sm2_nat *n)
{
    const tcb *t;
    int k = 0;
    for (t = n->tcbs; t; t = t->next)
        if (t->state != T_DONE) k++;
    return k;
}

void sm2_nat_free(sm2_nat *n)
{
    if (!n) return;
    while (n->tcbs) tcb_free(n->tcbs);
    while (n->udps) udp_free(n, n->udps);
    while (n->dnsqs) {
        dnsq *d = n->dnsqs;
        n->dnsqs = d->next;
        sm2_lookup_cancel(d->k);
        free(d);
    }
    free(n);
}
