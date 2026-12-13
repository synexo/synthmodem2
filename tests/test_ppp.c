/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Dial-up networking, in virtual time: a scripted PPP client on a modem port
 * dials the ppp service, negotiates LCP and IPCP, pings the gateway, looks
 * up names, opens TCP connections through the gateway to a server on this
 * machine's 127.0.0.1 (both ways, half-close, a bulk transfer under a small
 * window) and sends UDP, then ends PPP.  The same over modem audio, SLIP,
 * and PAP logins right and wrong.
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "log.h"
#include "loop.h"
#include "net.h"
#include "phonebook.h"
#include "plat.h"
#include "port.h"
#include "test.h"
#include "harness.h"

#define GW    0x0A000202UL
#define DNS   0x0A000203UL
#define BULK  20000

/* ---- the host: a TCP server and a UDP echo on 127.0.0.1 ---- */

typedef struct {
    sm2_loop *loop;
    sm2_sock l, u, c;
    int tcp_port, udp_port;
    int naccepted, mode;          /* the first connection echoes; the second gets BULK bytes */
    char got[256];
    int ngot, eof;
    int sent;
} host;

static host H;

static void host_push(void)
{
    static unsigned char pat[BULK];
    int i, n;
    for (i = 0; i < BULK; i++) pat[i] = (unsigned char)(i * 7 + i / 251);
    while (H.c != SM2_BAD_SOCK && H.sent < BULK) {
        n = sm2_sock_write(H.c, pat + H.sent, BULK - H.sent);
        if (n <= 0) return;
        H.sent += n;
    }
    if (H.c != SM2_BAD_SOCK && H.sent == BULK) {
        sm2_loop_unwatch(H.loop, H.c);
        sm2_sock_close(H.c);
        H.c = SM2_BAD_SOCK;
    }
}

static void host_tick(void *ctx, long long now) { (void)ctx; (void)now; if (H.mode == 2) host_push(); }

static void host_read(void *ctx, sm2_sock s)
{
    unsigned char b[512];
    int n = sm2_sock_read(s, b, sizeof b);
    (void)ctx;
    if (n < 0 && sm2_sock_would_block()) return;
    if (n <= 0) {
        H.eof = 1;
        sm2_sock_write(s, "bye", 3);          /* after the caller's half-close, still heard */
        sm2_loop_unwatch(H.loop, s);
        sm2_sock_close(s);
        H.c = SM2_BAD_SOCK;
        return;
    }
    if (H.ngot + n < (int)sizeof H.got) { memcpy(H.got + H.ngot, b, (size_t)n); H.ngot += n; }
    sm2_sock_write(s, "got:", 4);
    sm2_sock_write(s, b, n);
}

static void host_accept(void *ctx, sm2_sock l)
{
    char peer[80];
    sm2_sock s = sm2_tcp_accept(l, peer, sizeof peer);
    (void)ctx;
    if (s == SM2_BAD_SOCK) return;
    H.c = s;
    H.naccepted++;
    H.mode = H.naccepted % 2 ? 1 : 2;
    H.sent = 0;
    H.ngot = 0;
    H.eof = 0;
    if (H.mode == 1) sm2_loop_watch(H.loop, s, host_read, NULL);
    else host_push();
}

static void udp_read(void *ctx, sm2_sock s)
{
    unsigned char b[512];
    sm2_addr from;
    int n;
    (void)ctx;
    while ((n = sm2_udp_recv(s, b, sizeof b, &from)) >= 0) sm2_udp_send(s, b, n, &from);
}

static void host_start(sm2_loop *loop)
{
    char err[200];
    memset(&H, 0, sizeof H);
    H.loop = loop;
    H.c = SM2_BAD_SOCK;
    H.l = sm2_tcp_listen("127.0.0.1", 0, err, sizeof err);
    H.tcp_port = sm2_sock_local_port(H.l);
    sm2_loop_watch(loop, H.l, host_accept, NULL);
    H.u = sm2_udp_bind("127.0.0.1", 0, err, sizeof err);
    H.udp_port = sm2_sock_local_port(H.u);
    sm2_loop_watch(loop, H.u, udp_read, NULL);
    sm2_loop_add_ticker(loop, 20, host_tick, NULL);
}

/* ---- the caller: a small PPP (or SLIP) client and IP stack ---- */

typedef struct {
    harness *h;
    int slip;
    char text[4096];
    int ntext;
    unsigned char rx[4096];
    int rl, esc;
    int id;
    /* PPP */
    int lcp_ours, lcp_theirs, ipcp_ours, ipcp_theirs;
    int vj_rejected, naks, protorej, echo_reply, term_ack, server_wants_pap;
    int pap_ack, pap_nak;
    uint32_t ip, dns1, dns2;
    /* IP */
    int ping;
    int dns_rcode, dns_an, dns_done;
    uint32_t dns_ip;
    int udp_got;
    char udp_data[64];
    /* TCP */
    int lport, synack, rst, fin;
    uint32_t snd_nxt, rcv_nxt, peer_una;
    int peer_mss;
    unsigned char got[BULK + 64];
    int ngot;
    int wnd;
} client;

static unsigned fcstab[256];
static unsigned fcs(unsigned f, const unsigned char *p, int n)
{
    while (n-- > 0) f = (f >> 8) ^ fcstab[(f ^ *p++) & 0xFF];
    return f;
}

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)(v >> 8); p[1] = (unsigned char)v; }
static void put32(unsigned char *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v & 0xFFFF); }
static unsigned get16(const unsigned char *p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t get32(const unsigned char *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }

static uint32_t sum(uint32_t s, const unsigned char *p, int n)
{
    int i;
    for (i = 0; i + 1 < n; i += 2) s += get16(p + i);
    if (n & 1) s += (uint32_t)p[n - 1] << 8;
    return s;
}
static unsigned fold(uint32_t s) { while (s >> 16) s = (s & 0xFFFF) + (s >> 16); return ~s & 0xFFFF; }

/* What the client sends goes out on the next tick, as a real one's would
 * come over a serial line: a data call answers within the same call, and
 * neither side expects to be called back while it is still reading. */
static unsigned char pend[65536];
static int npend;
static sm2_port *pend_port;

static void line_tick(void *ctx, long long now)
{
    static unsigned char b[65536];
    int n = npend;
    (void)ctx; (void)now;
    if (!n || !pend_port) return;
    memcpy(b, pend, (size_t)n);
    npend = 0;
    sm2_port_from_dte(pend_port, b, n);
}

static void line_out(client *c, const unsigned char *d, int n)
{
    if (pend_port != c->h->port) npend = 0;
    pend_port = c->h->port;
    if (npend + n > (int)sizeof pend) n = (int)sizeof pend - npend;
    memcpy(pend + npend, d, (size_t)n);
    npend += n;
}

/* compressed: no address field, one-byte protocol (after LCP has agreed) */
static void ppp_out(client *c, int proto, const unsigned char *d, int n, int compressed)
{
    unsigned char raw[2048], f[4200];
    int rl = 0, fl = 0, i;
    unsigned x;
    if (!compressed) { raw[rl++] = 0xFF; raw[rl++] = 0x03; }
    if (compressed && proto < 0x100) raw[rl++] = (unsigned char)proto;
    else { put16(raw + rl, (unsigned)proto); rl += 2; }
    memcpy(raw + rl, d, (size_t)n);
    rl += n;
    x = fcs(0xFFFF, raw, rl) ^ 0xFFFF;
    raw[rl++] = (unsigned char)x;
    raw[rl++] = (unsigned char)(x >> 8);
    f[fl++] = 0x7E;
    for (i = 0; i < rl; i++) {
        if (raw[i] < 0x20 || raw[i] == 0x7E || raw[i] == 0x7D) { f[fl++] = 0x7D; f[fl++] = raw[i] ^ 0x20; }
        else f[fl++] = raw[i];
    }
    f[fl++] = 0x7E;
    line_out(c, f, fl);
}

static void ctl_out(client *c, int proto, int code, int id, const unsigned char *d, int n)
{
    unsigned char b[600];
    b[0] = (unsigned char)code;
    b[1] = (unsigned char)id;
    put16(b + 2, (unsigned)(n + 4));
    if (n) memcpy(b + 4, d, (size_t)n);
    ppp_out(c, proto, b, n + 4, 0);
}

static void ip_send(client *c, int proto, uint32_t dst, const unsigned char *pl, int n)
{
    unsigned char p[2048];
    p[0] = 0x45; p[1] = 0;
    put16(p + 2, (unsigned)(20 + n));
    put16(p + 4, (unsigned)++c->id);
    put16(p + 6, 0x4000);                      /* DF, as most stacks send */
    p[8] = 64; p[9] = (unsigned char)proto;
    put16(p + 10, 0);
    put32(p + 12, c->ip);
    put32(p + 16, dst);
    put16(p + 10, fold(sum(0, p, 20)));
    memcpy(p + 20, pl, (size_t)n);
    if (c->slip) {
        unsigned char f[4200];
        int i, fl = 0;
        f[fl++] = 0xC0;
        for (i = 0; i < 20 + n; i++) {
            if (p[i] == 0xC0) { f[fl++] = 0xDB; f[fl++] = 0xDC; }
            else if (p[i] == 0xDB) { f[fl++] = 0xDB; f[fl++] = 0xDD; }
            else f[fl++] = p[i];
        }
        f[fl++] = 0xC0;
        line_out(c, f, fl);
    } else ppp_out(c, 0x0021, p, 20 + n, 1);
}

static uint32_t pseudo(uint32_t s, uint32_t d, int proto, int len)
{
    unsigned char ph[12];
    put32(ph, s); put32(ph + 4, d); ph[8] = 0; ph[9] = (unsigned char)proto; put16(ph + 10, (unsigned)len);
    return sum(0, ph, 12);
}

static void tcp_send(client *c, int rport, int flags, const unsigned char *d, int n)
{
    unsigned char t[2048];
    int hl = (flags & 2) ? 24 : 20;
    put16(t, (unsigned)c->lport); put16(t + 2, (unsigned)rport);
    put32(t + 4, c->snd_nxt); put32(t + 8, (flags & 16) ? c->rcv_nxt : 0);
    t[12] = (unsigned char)((hl / 4) << 4); t[13] = (unsigned char)flags;
    put16(t + 14, (unsigned)c->wnd); put16(t + 16, 0); put16(t + 18, 0);
    if (hl == 24) { t[20] = 2; t[21] = 4; put16(t + 22, 536); }
    if (n) memcpy(t + hl, d, (size_t)n);
    put16(t + 16, fold(sum(pseudo(c->ip, GW, 6, hl + n), t, hl + n)));
    ip_send(c, 6, GW, t, hl + n);
    c->snd_nxt += (uint32_t)n + ((flags & 2) ? 1 : 0) + (flags & 1);
}

static void udp_send(client *c, uint32_t dst, int sport, int dport, const unsigned char *d, int n)
{
    unsigned char u[600];
    put16(u, (unsigned)sport); put16(u + 2, (unsigned)dport); put16(u + 4, (unsigned)(n + 8)); put16(u + 6, 0);
    memcpy(u + 8, d, (size_t)n);
    put16(u + 6, fold(sum(pseudo(c->ip, dst, 17, n + 8), u, n + 8)));
    ip_send(c, 17, dst, u, n + 8);
}

static void dns_query(client *c, const char *name)
{
    unsigned char q[300];
    int n = 12;
    const char *s = name;
    memset(q, 0, 12);
    put16(q, 0x1234); q[2] = 0x01; put16(q + 4, 1);
    while (*s) {
        const char *dot = strchr(s, '.');
        int l = dot ? (int)(dot - s) : (int)strlen(s);
        q[n++] = (unsigned char)l;
        memcpy(q + n, s, (size_t)l);
        n += l;
        s += l + (dot ? 1 : 0);
    }
    q[n++] = 0;
    put16(q + n, 1); put16(q + n + 2, 1);
    n += 4;
    c->dns_done = 0;
    udp_send(c, DNS, 5353, 53, q, n);
}

static void ping(client *c, uint32_t dst)
{
    unsigned char e[40];
    memset(e, 0x55, sizeof e);
    e[0] = 8; e[1] = 0; put16(e + 2, 0); put16(e + 4, 77); put16(e + 6, 1);
    put16(e + 2, fold(sum(0, e, sizeof e)));
    c->ping = 0;
    ip_send(c, 1, dst, e, sizeof e);
}

static void ip_in(client *c, const unsigned char *p, int n)
{
    int hl, proto;
    uint32_t src;
    if (n < 20 || (p[0] >> 4) != 4 || fold(sum(0, p, 20)) != 0) return;
    hl = (p[0] & 15) * 4;
    n = (int)get16(p + 2);
    proto = p[9];
    src = get32(p + 12);
    if (get32(p + 16) != c->ip) return;
    p += hl;
    n -= hl;
    if (proto == 1 && p[0] == 0 && get16(p + 4) == 77 && fold(sum(0, p, n)) == 0) c->ping = 1;
    if (proto == 17 && fold(sum(pseudo(src, c->ip, 17, n), p, n)) == 0) {
        if (src == DNS && get16(p) == 53) {
            const unsigned char *d = p + 8;
            c->dns_rcode = d[3] & 15;
            c->dns_an = (int)get16(d + 6);
            if (c->dns_an) c->dns_ip = get32(d + n - 8 - 4);
            c->dns_done = 1;
        } else if (src == GW && (int)get16(p) == H.udp_port && n - 8 < (int)sizeof c->udp_data) {
            memcpy(c->udp_data, p + 8, (size_t)(n - 8));
            c->udp_data[n - 8] = 0;
            c->udp_got = 1;
        }
    }
    if (proto == 6 && src == GW && (int)get16(p + 2) == c->lport && fold(sum(pseudo(src, c->ip, 6, n), p, n)) == 0) {
        int thl = (p[12] >> 4) * 4, fl = p[13], dl = n - thl;
        uint32_t seq = get32(p + 4);
        if (fl & 4) { c->rst = 1; return; }
        if (fl & 16) c->peer_una = get32(p + 8);
        if ((fl & 2) && (fl & 16)) {
            c->synack = 1;
            c->rcv_nxt = seq + 1;
            c->peer_mss = thl == 24 ? (int)get16(p + 22) : 0;
            tcp_send(c, (int)get16(p), 16, NULL, 0);
            return;
        }
        if (dl > 0 || (fl & 1)) {
            if (seq == c->rcv_nxt) {
                if (c->ngot + dl <= (int)sizeof c->got) memcpy(c->got + c->ngot, p + thl, (size_t)dl);
                c->ngot += dl;
                c->rcv_nxt += (uint32_t)dl;
                if (fl & 1) { c->rcv_nxt++; c->fin = 1; }
            }
            tcp_send(c, (int)get16(p), 16, NULL, 0);
        }
    }
}

static void ipcp_req(client *c)
{
    unsigned char o[40];
    int n = 0;
    o[n++] = 3; o[n++] = 6; put32(o + n, c->ip); n += 4;
    if (!c->vj_rejected) { o[n++] = 2; o[n++] = 6; put16(o + n, 0x002D); o[n + 2] = 15; o[n + 3] = 1; n += 4; }
    o[n++] = 129; o[n++] = 6; put32(o + n, c->dns1); n += 4;
    o[n++] = 131; o[n++] = 6; put32(o + n, c->dns2); n += 4;
    ctl_out(c, 0x8021, 1, 0x40 + (++c->id & 15), o, n);
}

static void lcp_req(client *c)
{
    static const unsigned char o[] = { 1, 4, 0x05, 0xDC, 2, 6, 0, 0, 0, 0, 5, 6, 0x11, 0x22, 0x33, 0x44, 7, 2, 8, 2 };
    ctl_out(c, 0xC021, 1, 1, o, sizeof o);
}

static void frame_in(client *c, const unsigned char *d, int n)
{
    int proto, code, id, len;
    if (n >= 2 && d[0] == 0xFF && d[1] == 0x03) { d += 2; n -= 2; }
    if (n < 2) return;
    if (d[0] & 1) { proto = d[0]; d++; n--; } else { proto = (int)get16(d); d += 2; n -= 2; }
    if (proto == 0x0021) { ip_in(c, d, n); return; }
    if (n < 4) return;
    code = d[0]; id = d[1]; len = (int)get16(d + 2) - 4;
    d += 4;
    if (proto == 0xC021) {
        if (code == 1) {
            int i;
            for (i = 0; i + 1 < len; i += d[i + 1])
                if (d[i] == 3 && d[i + 1] == 4 && get16(d + i + 2) == 0xC023) c->server_wants_pap = 1;
            ctl_out(c, 0xC021, 2, id, d, len);
            c->lcp_theirs = 1;
        } else if (code == 2) c->lcp_ours = 1;
        else if (code == 6) c->term_ack = 1;
        else if (code == 8) c->protorej = (int)get16(d);
        else if (code == 10 && len >= 8 && !memcmp(d + 4, "ping", 4)) c->echo_reply = 1;
    } else if (proto == 0xC023) {
        if (code == 2) c->pap_ack = 1;
        if (code == 3) c->pap_nak = 1;
    } else if (proto == 0x8021) {
        int i;
        if (code == 1) { ctl_out(c, 0x8021, 2, id, d, len); c->ipcp_theirs = 1; }
        else if (code == 2) c->ipcp_ours = 1;
        else if (code == 3 || code == 4) {
            for (i = 0; i + 1 < len; i += d[i + 1]) {
                if (code == 4 && d[i] == 2) c->vj_rejected = 1;
                if (code == 3 && d[i] == 3) c->ip = get32(d + i + 2);
                if (code == 3 && d[i] == 129) c->dns1 = get32(d + i + 2);
                if (code == 3 && d[i] == 131) c->dns2 = get32(d + i + 2);
            }
            if (code == 3) c->naks++;
            ipcp_req(c);
        }
    }
}

static client CL;

static void cl_write(void *ctx, const unsigned char *d, int n)
{
    client *c = (client *)ctx;
    int i;
    for (i = 0; i < n; i++) {
        unsigned char b = d[i];
        if (c->ntext < (int)sizeof c->text - 1 && b >= 0x20 && b < 0x7F) {
            c->text[c->ntext++] = (char)b;
            c->text[c->ntext] = 0;
        } else if (b == '\n' && c->ntext < (int)sizeof c->text - 1) { c->text[c->ntext++] = '\n'; c->text[c->ntext] = 0; }
        if (c->slip) {
            if (b == 0xC0) { if (c->rl) ip_in(c, c->rx, c->rl); c->rl = c->esc = 0; continue; }
            if (b == 0xDB) { c->esc = 1; continue; }
            if (c->esc) { b = b == 0xDC ? 0xC0 : 0xDB; c->esc = 0; }
        } else {
            if (b == 0x7E) {
                if (c->rl >= 4 && fcs(0xFFFF, c->rx, c->rl) == 0xF0B8) frame_in(c, c->rx, c->rl - 2);
                c->rl = c->esc = 0;
                continue;
            }
            if (b == 0x7D) { c->esc = 1; continue; }
            if (c->esc) { b ^= 0x20; c->esc = 0; }
        }
        if (c->rl < (int)sizeof c->rx) c->rx[c->rl++] = b;
    }
}

static void cl_attach(client *c, harness *h, int slip)
{
    sm2_dte_out out;
    memset(c, 0, sizeof *c);
    c->h = h;
    c->slip = slip;
    c->wnd = 2048;
    out.write = cl_write;
    out.room = NULL;
    out.ctx = c;
    sm2_port_set_dte(h->port, &out);
}

static int cl_until_text(client *c, const char *typed, const char *want, int secs)
{
    int i;
    c->ntext = 0;
    c->text[0] = 0;
    if (typed) sm2_port_from_dte(c->h->port, (const unsigned char *)typed, (int)strlen(typed));
    for (i = 0; i < secs * 50; i++) {
        if (strstr(c->text, want)) return 1;
        wait_ms(c->h, 20);
    }
    fprintf(stderr, "wanted \"%s\", saw: %s\n", want, c->text);
    return 0;
}

static int *watch;
static int flag_set(void *ctx) { (void)ctx; return *watch; }
static int until(client *c, int *flag, int secs) { watch = flag; return run_cond(c->h, flag_set, NULL, secs); }

static int both(void *ctx) { client *c = (client *)ctx; return c->ipcp_ours && c->ipcp_theirs; }
static int lcp_up(void *ctx) { client *c = (client *)ctx; return c->lcp_ours && c->lcp_theirs; }
static int bulk_in(void *ctx) { client *c = (client *)ctx; return c->fin || c->rst; }
static int on_hook(void *ctx) { client *c = (client *)ctx; return !sm2_port_offhook(c->h->port); }

/* Negotiate PPP, then the network: the whole of a dial-up session. */
static void session(client *c, int secs, int bulk)
{
    int i;

    /* LCP: their request and ours */
    lcp_req(c);
    CHECK(run_cond(c->h, lcp_up, c, secs));

    /* something that is not here: IPv6CP is refused with a Protocol-Reject */
    {
        static const unsigned char o[] = { 1, 10, 0, 0, 0, 0, 0, 0, 0, 1 };
        ctl_out(c, 0x8057, 1, 9, o, sizeof o);
        CHECK(until(c, &c->protorej, secs) && c->protorej == 0x8057);
    }
    /* echo */
    {
        static const unsigned char e[] = { 0x11, 0x22, 0x33, 0x44, 'p', 'i', 'n', 'g' };
        ctl_out(c, 0xC021, 9, 7, e, sizeof e);
        CHECK(until(c, &c->echo_reply, secs));
    }

    /* IPCP: ask for nothing and VJ compression; get VJ refused and the
     * addresses offered */
    ipcp_req(c);
    CHECK(run_cond(c->h, both, c, secs));
    CHECK(c->vj_rejected);
    CHECK(c->naks >= 1);
    CHECK(c->ip == 0x0A00020FUL);
    CHECK(c->dns1 == DNS && c->dns2 == DNS);

    /* the network */
    ping(c, GW);
    CHECK(until(c, &c->ping, secs));
    ping(c, DNS);
    CHECK(until(c, &c->ping, secs));
    ping(c, 0x0A000209UL);                     /* nobody there */
    wait_ms(c->h, 2000);
    CHECK(!c->ping);

    dns_query(c, "localhost");
    CHECK(until(c, &c->dns_done, secs));
    CHECK(c->dns_rcode == 0 && c->dns_an == 1 && c->dns_ip == GW);
    dns_query(c, "nowhere.invalid");
    CHECK(until(c, &c->dns_done, secs));
    CHECK(c->dns_rcode == 3 && c->dns_an == 0);

    udp_send(c, GW, 4000, H.udp_port, (const unsigned char *)"udp hello", 9);
    CHECK(until(c, &c->udp_got, secs));
    CHECK(!strcmp(c->udp_data, "udp hello"));

    /* TCP through the gateway to the server here: both ways, then the
     * caller closes its side and still hears the server's last word */
    c->lport = 1025;
    c->snd_nxt = 1000;
    c->ngot = c->fin = c->rst = c->synack = 0;
    tcp_send(c, H.tcp_port, 2, NULL, 0);
    CHECK(until(c, &c->synack, secs));
    CHECK(c->peer_mss > 0 && c->peer_mss <= 1460);
    tcp_send(c, H.tcp_port, 16 | 8, (const unsigned char *)"hello", 5);
    for (i = 0; i < secs * 50 && c->ngot < 9; i++) wait_ms(c->h, 20);
    CHECK(c->ngot == 9 && !memcmp(c->got, "got:hello", 9));
    CHECK(H.ngot == 5 && !memcmp(H.got, "hello", 5));
    tcp_send(c, H.tcp_port, 16 | 1, NULL, 0);           /* FIN */
    CHECK(until(c, &c->fin, secs));
    CHECK(H.eof);
    CHECK(c->ngot == 12 && !memcmp(c->got + 9, "bye", 3));
    CHECK(c->peer_una == c->snd_nxt);                     /* our FIN acknowledged */

    /* a port nobody listens on: reset */
    c->lport = 1026;
    c->rst = 0;
    tcp_send(c, 9, 2, NULL, 0);
    CHECK(until(c, &c->rst, secs));

    if (bulk) {
        /* the server sends 20000 bytes into a 2048-byte window */
        c->lport = 1027;
        c->snd_nxt = 5000;
        c->ngot = c->fin = c->rst = c->synack = 0;
        tcp_send(c, H.tcp_port, 2, NULL, 0);
        CHECK(until(c, &c->synack, secs));
        CHECK(run_cond(c->h, bulk_in, c, secs * 4));
        CHECK(!c->rst);
        CHECK(c->ngot == BULK);
        {
            int bad = 0;
            for (i = 0; i < BULK && i < c->ngot; i++)
                if (c->got[i] != (unsigned char)(i * 7 + i / 251)) bad++;
            CHECK(bad == 0);
        }
        tcp_send(c, H.tcp_port, 16 | 1, NULL, 0);
        wait_ms(c->h, 1000);
    }
}

static sm2_cfg *cfgs[4];
static int ncfgs;

static sm2_exchange *exchange(sm2_loop *loop, const char *text, sm2_phonebook **pb)
{
    sm2_cfg *c = cfgs[ncfgs++] = sm2_cfg_new();
    char err[200];
    sm2_exchange *x;
    CHECK(sm2_cfg_load_string(c, text, "t", err, sizeof err) == 0);
    *pb = sm2_phonebook_new(c, err, sizeof err);
    CHECK(*pb != NULL);
    x = sm2_exchange_new(loop, *pb, c, err, sizeof err);
    if (!x) fprintf(stderr, "%s\n", err);
    CHECK(x != NULL);
    return x;
}

int main(void)
{
    static harness h, ha;
    sm2_loop *loop;
    sm2_phonebook *pb, *pb2;
    sm2_exchange *x, *x2;
    sm2_cfg *pc = sm2_cfg_new();
    char err[200];
    int i;

    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);
    sm2_plat_init();
    for (i = 0; i < 256; i++) {
        unsigned v = (unsigned)i;
        int k;
        for (k = 0; k < 8; k++) v = v & 1 ? (v >> 1) ^ 0x8408 : v >> 1;
        fcstab[i] = v;
    }
    sm2_plat_init();
    loop = sm2_loop_new(1);
    host_start(loop);
    sm2_loop_add_ticker(loop, 20, line_tick, NULL);
    CHECK(H.tcp_port > 0 && H.udp_port > 0);

    x = exchange(loop, "[phonebook]\n1 = ppp\n2 = slip\n[service ppp]\nnodes = 2\n", &pb);
    if (!x) return TEST_DONE();
    sm2_cfg_load_string(pc, "[port pp]\nbypass = yes\n", "p", err, sizeof err);

    /* ---- PPP over a data call ---- */
    h.loop = loop;
    h.port = sm2_port_new(x, "pp", pc, "port pp", err, sizeof err);
    CHECK(h.port != NULL);
    cl_attach(&CL, &h, 0);
    CHECK(cl_until_text(&CL, "ATDT1\r", "CONNECT", 5));
    session(&CL, 10, 1);
    CHECK(sm2_exchange_ncalls(x) == 1);
    /* end PPP: the server acknowledges and hangs up */
    CL.ntext = 0;
    CL.text[0] = 0;
    ctl_out(&CL, 0xC021, 5, 3, NULL, 0);
    CHECK(until(&CL, &CL.term_ack, 5));
    CHECK(run_cond(&h, on_hook, &CL, 5));
    CHECK(strstr(CL.text, "NO CARRIER") != NULL);

    /* ---- SLIP ---- */
    cl_attach(&CL, &h, 1);
    CHECK(cl_until_text(&CL, "ATDT2\r", "SLIP: your address is 10.0.2.15, gateway 10.0.2.2, DNS 10.0.2.3", 5));
    CL.ip = 0x0A00020FUL;
    ping(&CL, GW);
    CHECK(until(&CL, &CL.ping, 5));
    dns_query(&CL, "localhost");
    CHECK(until(&CL, &CL.dns_done, 5));
    CHECK(CL.dns_ip == GW);
    CL.lport = 2000;
    CL.snd_nxt = 1;
    tcp_send(&CL, H.tcp_port, 2, NULL, 0);
    CHECK(until(&CL, &CL.synack, 5));
    tcp_send(&CL, H.tcp_port, 16 | 8, (const unsigned char *)"slip", 4);
    for (i = 0; i < 250 && CL.ngot < 8; i++) wait_ms(&h, 20);
    CHECK(CL.ngot == 8 && !memcmp(CL.got, "got:slip", 8));
    tcp_send(&CL, H.tcp_port, 16 | 1, NULL, 0);
    CHECK(until(&CL, &CL.fin, 5));
    wait_ms(&h, 1200);
    CHECK(cl_until_text(&CL, "+++", "OK", 5));
    CHECK(cl_until_text(&CL, "ATH\r", "OK", 5));
    CHECK(!sm2_port_offhook(h.port));

    /* ---- PPP over modem audio: two V.32bis modems and the whole session ---- */
    ha.loop = loop;
    ha.port = sm2_port_new(x, "audio", pc, NULL, err, sizeof err);
    CHECK(ha.port != NULL);
    cl_attach(&CL, &ha, 0);
    CHECK(cl_until_text(&CL, "AT+MS=V32B\r", "OK", 2));
    CHECK(cl_until_text(&CL, "ATDT1\r", "CONNECT", 40));
    H.naccepted = 0;
    session(&CL, 30, 0);
    ctl_out(&CL, 0xC021, 5, 3, NULL, 0);
    CHECK(until(&CL, &CL.term_ack, 10));
    CHECK(run_cond(&ha, on_hook, &CL, 20));
    CHECK(sm2_exchange_ncalls(x) == 0);

    /* ---- PAP ---- */
    x2 = exchange(loop, "[phonebook]\n1 = ppp\n[service ppp]\nlogin = pap\nuser = joe\npassword = secret\n", &pb2);
    if (x2) {
        static harness hp;
        sm2_port *pp = sm2_port_new(x2, "pp2", pc, "port pp", err, sizeof err);
        static const unsigned char bad[] = { 3, 'j', 'o', 'e', 5, 'w', 'r', 'o', 'n', 'g' };
        static const unsigned char good[] = { 3, 'j', 'o', 'e', 6, 's', 'e', 'c', 'r', 'e', 't' };
        hp.loop = loop;
        hp.port = pp;
        cl_attach(&CL, &hp, 0);
        CHECK(cl_until_text(&CL, "ATDT1\r", "CONNECT", 5));
        lcp_req(&CL);
        CHECK(run_cond(&hp, lcp_up, &CL, 10));
        CHECK(CL.server_wants_pap);
        ctl_out(&CL, 0xC023, 1, 1, bad, sizeof bad);
        CHECK(until(&CL, &CL.pap_nak, 5));
        CHECK(run_cond(&hp, on_hook, &CL, 5));

        cl_attach(&CL, &hp, 0);
        CHECK(cl_until_text(&CL, "ATDT1\r", "CONNECT", 5));
        lcp_req(&CL);
        CHECK(run_cond(&hp, lcp_up, &CL, 10));
        ipcp_req(&CL);                                   /* before the login: not answered */
        wait_ms(&hp, 500);
        CHECK(!CL.ipcp_ours);
        ctl_out(&CL, 0xC023, 1, 2, good, sizeof good);
        CHECK(until(&CL, &CL.pap_ack, 5));
        ipcp_req(&CL);
        CHECK(run_cond(&hp, both, &CL, 10));
        CHECK(CL.ip == 0x0A00020FUL);
        ctl_out(&CL, 0xC021, 5, 3, NULL, 0);
        CHECK(run_cond(&hp, on_hook, &CL, 5));
        sm2_port_free(pp);
        sm2_exchange_free(x2);
    }
    sm2_phonebook_free(pb2);

    sm2_port_free(ha.port);
    sm2_port_free(h.port);
    sm2_exchange_free(x);
    sm2_phonebook_free(pb);
    sm2_loop_free(loop);
    for (i = 0; i < ncfgs; i++) sm2_cfg_free(cfgs[i]);
    sm2_cfg_free(pc);
    return TEST_DONE();
}
