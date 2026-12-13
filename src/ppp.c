/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * PPP and SLIP servers (see ppp.h).
 *
 * The control protocols use a small form of RFC 1661's automaton: each side
 * of LCP and IPCP is either agreed or not.  Our request goes out every 3 s
 * until it is acknowledged; theirs is answered with an Ack, a Nak with the
 * values we want, or a Reject of what we do not do.  When both are agreed
 * the protocol is open.  A request after that starts the protocol over.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "log.h"
#include "net.h"
#include "ppp.h"

#define MRU        1500
#define SLIP_MTU   1006
#define BUDGET     3200      /* bytes of packets waiting on the line, at most */
#define RESTART    3000      /* ms between our requests */
#define MAX_CONF   10        /* requests before giving up */
#define AUTH_WAIT  30000     /* ms for the caller to log in */
#define RXCAP      (MRU + 64)

enum { PR_IP = 0x0021, PR_LCP = 0xC021, PR_PAP = 0xC023, PR_IPCP = 0x8021 };
enum { CONF_REQ = 1, CONF_ACK, CONF_NAK, CONF_REJ, TERM_REQ, TERM_ACK, CODE_REJ, PROTO_REJ,
       ECHO_REQ, ECHO_REP, DISC_REQ };
enum { S_END = 0xC0, S_ESC = 0xDB, S_ESC_END = 0xDC, S_ESC_ESC = 0xDD };

typedef struct {
    int ours, theirs, open;      /* our request acknowledged; theirs acknowledged */
    int id, tries, sent;
    long long timer;
} cp;

struct sm2_ppp {
    sm2_loop *loop;
    int slip;
    sm2_ppp_cfg cfg;
    sm2_ppp_link link;
    char tag[64];
    int started, gone;
    sm2_nat *nat;
    /* receiving */
    unsigned char rx[RXCAP];
    int rl, esc, over;
    /* PPP */
    uint32_t tx_accm, magic;
    int peer_mru;
    int accm_rej, magic_rej, auth_rej, addr_rej;
    cp lcp, ipcp;
    int authed, ident;
    long long auth_by;
};

static unsigned short fcstab[256];

static void fcs_init(void)
{
    unsigned b, v;
    int i;
    if (fcstab[1]) return;
    for (b = 0; b < 256; b++) {
        v = b;
        for (i = 0; i < 8; i++) v = v & 1 ? (v >> 1) ^ 0x8408 : v >> 1;
        fcstab[b] = (unsigned short)v;
    }
}

static unsigned fcs16(unsigned fcs, const unsigned char *p, int n)
{
    while (n-- > 0) fcs = (fcs >> 8) ^ fcstab[(fcs ^ *p++) & 0xFF];
    return fcs;
}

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

static long long now_ms(const sm2_ppp *p) { return sm2_loop_now(p->loop); }

static void hang_up(sm2_ppp *p, const char *why)
{
    if (p->gone) return;
    p->gone = 1;
    LOGI(p->tag, "%s", why);
    if (p->link.hangup) p->link.hangup(p->link.ctx, why);
}

/* Bytes to the line, whole or not at all; for packets, no more than the
 * budget waiting.  0 when they went. */
static int to_line(sm2_ppp *p, const unsigned char *f, int len, int packet)
{
    int q = p->link.queued ? p->link.queued(p->link.ctx) : 0;
    if (packet && q > 0 && q + len > BUDGET) return -1;
    if (p->link.room(p->link.ctx) < len) return -1;
    p->link.write(p->link.ctx, f, len);
    return 0;
}

/* ---- PPP framing ---- */

static int frame(sm2_ppp *p, int proto, const unsigned char *d, int n)
{
    unsigned char raw[MRU + 16], f[2 * (MRU + 16) + 2];
    uint32_t accm = proto == PR_LCP || !p->lcp.open ? 0xFFFFFFFFu : p->tx_accm;
    unsigned fcs;
    int i, rl = 0, fl = 0;
    if (n > MRU) return 0;
    raw[rl++] = 0xFF;
    raw[rl++] = 0x03;
    put16(raw + rl, (unsigned)proto);
    rl += 2;
    memcpy(raw + rl, d, (size_t)n);
    rl += n;
    fcs = fcs16(0xFFFF, raw, rl) ^ 0xFFFF;
    raw[rl++] = (unsigned char)fcs;
    raw[rl++] = (unsigned char)(fcs >> 8);
    f[fl++] = 0x7E;
    for (i = 0; i < rl; i++) {
        unsigned char b = raw[i];
        if (b == 0x7E || b == 0x7D || (b < 0x20 && (accm >> b & 1))) {
            f[fl++] = 0x7D;
            b ^= 0x20;
        }
        f[fl++] = b;
    }
    f[fl++] = 0x7E;
    return to_line(p, f, fl, proto == PR_IP);
}

/* A control packet: code, id, then data. */
static void ctl(sm2_ppp *p, int proto, int code, int id, const unsigned char *d, int n)
{
    unsigned char b[MRU];
    if (n + 4 > (int)sizeof b) n = (int)sizeof b - 4;
    b[0] = (unsigned char)code;
    b[1] = (unsigned char)id;
    put16(b + 2, (unsigned)(n + 4));
    if (n) memcpy(b + 4, d, (size_t)n);
    frame(p, proto, b, n + 4);
}

/* ---- SLIP framing ---- */

static int slip_frame(sm2_ppp *p, const unsigned char *d, int n)
{
    unsigned char f[2 * MRU + 2];
    int i, fl = 0;
    if (n > SLIP_MTU) return 0;
    f[fl++] = S_END;
    for (i = 0; i < n; i++) {
        if (d[i] == S_END) { f[fl++] = S_ESC; f[fl++] = S_ESC_END; }
        else if (d[i] == S_ESC) { f[fl++] = S_ESC; f[fl++] = S_ESC_ESC; }
        else f[fl++] = d[i];
    }
    f[fl++] = S_END;
    return to_line(p, f, fl, 1);
}

static int nat_send(void *ctx, const unsigned char *pkt, int n)
{
    sm2_ppp *p = (sm2_ppp *)ctx;
    if (p->gone) return 0;
    return p->slip ? slip_frame(p, pkt, n) : frame(p, PR_IP, pkt, n);
}

/* ---- our requests ---- */

static void send_req(sm2_ppp *p, int proto)
{
    unsigned char o[32];
    int n = 0;
    cp *c = proto == PR_LCP ? &p->lcp : &p->ipcp;
    if (proto == PR_LCP) {
        if (!p->accm_rej) { o[n++] = 2; o[n++] = 6; put32(o + n, 0); n += 4; }
        if (!p->magic_rej) { o[n++] = 5; o[n++] = 6; put32(o + n, p->magic); n += 4; }
        if (p->cfg.pap && !p->auth_rej) { o[n++] = 3; o[n++] = 4; put16(o + n, PR_PAP); n += 2; }
    } else if (!p->addr_rej) {
        o[n++] = 3; o[n++] = 6; put32(o + n, (uint32_t)p->cfg.net.gateway); n += 4;
    }
    c->id = (c->id + 1) & 0xFF;
    c->tries++;
    c->sent = 1;
    c->timer = now_ms(p) + RESTART;
    ctl(p, proto, CONF_REQ, c->id, o, n);
}

static void cp_reset(cp *c)
{
    int id = c->id;
    memset(c, 0, sizeof *c);
    c->id = id;
}

static void ip_up(sm2_ppp *p)
{
    char a[32];
    sm2_ip_text(p->cfg.net.client, a, sizeof a);
    LOGI(p->tag, "the caller is on the network as %s", a);
}

static void start_network(sm2_ppp *p)
{
    if (p->ipcp.sent) return;
    send_req(p, PR_IPCP);
}

static void cp_opened(sm2_ppp *p, int proto)
{
    if (proto == PR_LCP) {
        p->lcp.open = 1;
        sm2_nat_set_mtu(p->nat, p->peer_mru);
        LOGD(p->tag, "LCP open, MRU %d", p->peer_mru);
        if (p->cfg.pap && !p->authed) p->auth_by = now_ms(p) + AUTH_WAIT;
        else start_network(p);
    } else {
        p->ipcp.open = 1;
        ip_up(p);
    }
}

/* ---- their requests ---- */

/* Collects the reply to a Configure-Request: what is acknowledged as is,
 * what we want changed, what we do not do. */
typedef struct {
    unsigned char nak[MRU], rej[MRU];
    int nn, nr;
} reply;

static void add(unsigned char *b, int *n, const unsigned char *o, int l)
{
    if (*n + l <= MRU - 8) { memcpy(b + *n, o, (size_t)l); *n += l; }
}

static void add_nak32(reply *r, int type, uint32_t v)
{
    unsigned char o[6];
    o[0] = (unsigned char)type;
    o[1] = 6;
    put32(o + 2, v);
    add(r->nak, &r->nn, o, 6);
}

/* 0 when the options are well formed; walks them with fn. */
static int well_formed(const unsigned char *d, int n)
{
    int i = 0;
    while (i < n) {
        if (i + 2 > n || d[i + 1] < 2 || i + d[i + 1] > n) return -1;
        i += d[i + 1];
    }
    return 0;
}

static void their_req(sm2_ppp *p, int proto, int id, const unsigned char *d, int n)
{
    cp *c = proto == PR_LCP ? &p->lcp : &p->ipcp;
    reply r;
    int i = 0, mru = 1500;
    uint32_t accm = 0xFFFFFFFFu;

    if (well_formed(d, n)) return;
    r.nn = r.nr = 0;
    while (i < n) {
        int t = d[i], l = d[i + 1];
        const unsigned char *v = d + i + 2;
        if (proto == PR_LCP) {
            switch (t) {
            case 1:
                if (l != 4) add(r.rej, &r.nr, d + i, l);
                else if (get16(v) < 128) { unsigned char o[4] = { 1, 4, 0x05, 0xDC }; add(r.nak, &r.nn, o, 4); }
                else mru = (int)get16(v);
                break;
            case 2:
                if (l != 6) add(r.rej, &r.nr, d + i, l);
                else accm = get32(v);
                break;
            case 5:
                if (l != 6) add(r.rej, &r.nr, d + i, l);
                else if (get32(v) == p->magic && !p->magic_rej) add_nak32(&r, 5, p->magic ^ 0x5A5A1234u);
                break;
            case 7: case 8:          /* protocol and address-field compression: we read both */
                if (l != 2) add(r.rej, &r.nr, d + i, l);
                break;
            default:                 /* authenticating us, quality reports, callback ... */
                add(r.rej, &r.nr, d + i, l);
                break;
            }
        } else {
            uint32_t want = 0;
            int known = 1;
            switch (t) {
            case 3:   want = (uint32_t)p->cfg.net.client; break;
            case 129: case 131: want = (uint32_t)p->cfg.net.dns; break;
            default:  known = 0; break;           /* VJ compression, WINS, old IP-Addresses */
            }
            if (!known || l != 6) add(r.rej, &r.nr, d + i, l);
            else if (get32(v) != want) add_nak32(&r, t, want);
        }
        i += l;
    }

    if (c->open) {                                /* they start over: so do we */
        LOGD(p->tag, "%s starts over", proto == PR_LCP ? "LCP" : "IPCP");
        cp_reset(c);
        if (proto == PR_LCP) { cp_reset(&p->ipcp); }
        c->tries = 0;
        send_req(p, proto);
    }
    if (r.nr) { ctl(p, proto, CONF_REJ, id, r.rej, r.nr); c->theirs = 0; return; }
    if (r.nn) { ctl(p, proto, CONF_NAK, id, r.nak, r.nn); c->theirs = 0; return; }
    ctl(p, proto, CONF_ACK, id, d, n);
    if (proto == PR_LCP) {
        p->peer_mru = mru > MRU ? MRU : mru;
        p->tx_accm = accm;
    }
    c->theirs = 1;
    if (!c->sent) send_req(p, proto);
    if (c->ours && !c->open) cp_opened(p, proto);
}

/* They answer our request with a Nak or a Reject. */
static void our_req_refused(sm2_ppp *p, int proto, int code, const unsigned char *d, int n)
{
    int i = 0;
    if (well_formed(d, n)) return;
    while (i < n) {
        int t = d[i], l = d[i + 1];
        if (proto == PR_LCP) {
            if (t == 2) p->accm_rej = 1;
            else if (t == 5) {
                if (code == CONF_REJ) p->magic_rej = 1;
                else p->magic = p->magic * 1103515245u + 12345u;
            } else if (t == 3) {
                p->auth_rej = 1;
                hang_up(p, code == CONF_REJ ? "the caller will not log in"
                                            : "the caller wants a login other than PAP");
                return;
            }
        } else if (t == 3 && code == CONF_REJ) p->addr_rej = 1;
        i += l;
    }
    send_req(p, proto);
}

/* ---- the control protocols ---- */

static void cp_in(sm2_ppp *p, int proto, const unsigned char *d, int n)
{
    cp *c = proto == PR_LCP ? &p->lcp : &p->ipcp;
    int code, id, len;
    if (n < 4) return;
    code = d[0];
    id = d[1];
    len = (int)get16(d + 2);
    if (len < 4 || len > n) return;
    d += 4;
    len -= 4;
    switch (code) {
    case CONF_REQ:
        their_req(p, proto, id, d, len);
        break;
    case CONF_ACK:
        if (id != c->id || c->ours) break;
        c->ours = 1;
        c->tries = 0;
        if (c->theirs && !c->open) cp_opened(p, proto);
        break;
    case CONF_NAK:
    case CONF_REJ:
        if (id != c->id) break;
        our_req_refused(p, proto, code, d, len);
        break;
    case TERM_REQ:
        ctl(p, proto, TERM_ACK, id, NULL, 0);
        if (proto == PR_LCP) hang_up(p, "the caller ended PPP");
        else { cp_reset(c); LOGI(p->tag, "the caller left the network"); }
        break;
    case TERM_ACK: case CODE_REJ: case PROTO_REJ: case ECHO_REP: case DISC_REQ:
        break;
    case ECHO_REQ:
        if (proto == PR_LCP && p->lcp.open && len >= 4) {
            unsigned char b[MRU];
            int k = len > MRU - 8 ? MRU - 8 : len;
            memcpy(b, d, (size_t)k);
            put32(b, p->magic_rej ? 0 : p->magic);
            ctl(p, PR_LCP, ECHO_REP, id, b, k);
        }
        break;
    default:
        ctl(p, proto, CODE_REJ, ++p->ident & 0xFF, d - 4, len + 4);
        break;
    }
}

static void pap_in(sm2_ppp *p, const unsigned char *d, int n)
{
    int id, len, ul, pl, ok;
    char user[256], pass[256];
    const char *msg;
    unsigned char r[64];
    if (n < 6 || d[0] != 1) return;               /* Authenticate-Request */
    id = d[1];
    len = (int)get16(d + 2);
    if (len > n || len < 6) return;
    ul = d[4];
    if (5 + ul >= len) return;
    pl = d[5 + ul];
    if (6 + ul + pl > len) return;
    memcpy(user, d + 5, (size_t)ul);
    user[ul] = 0;
    memcpy(pass, d + 6 + ul, (size_t)pl);
    pass[pl] = 0;
    ok = !p->cfg.pap || !p->cfg.user[0] ||
         (!strcmp(user, p->cfg.user) && !strcmp(pass, p->cfg.password));
    msg = ok ? "Welcome" : "Login incorrect";
    r[0] = (unsigned char)strlen(msg);
    memcpy(r + 1, msg, strlen(msg));
    ctl(p, PR_PAP, ok ? 2 : 3, id, r, 1 + (int)strlen(msg));
    if (!ok) {
        LOGI(p->tag, "PAP login refused for \"%s\"", user);
        hang_up(p, "the login was wrong");
        return;
    }
    if (!p->authed) LOGI(p->tag, "PAP login as \"%s\"", user);
    p->authed = 1;
    p->auth_by = 0;
    if (p->lcp.open) start_network(p);
}

static void ppp_frame_in(sm2_ppp *p, const unsigned char *d, int n)
{
    int proto;
    if (n >= 2 && d[0] == 0xFF && d[1] == 0x03) { d += 2; n -= 2; }
    if (n < 1) return;
    if (d[0] & 1) { proto = d[0]; d++; n--; }
    else {
        if (n < 2) return;
        proto = (int)get16(d);
        d += 2;
        n -= 2;
    }
    if (proto == PR_LCP) { cp_in(p, PR_LCP, d, n); return; }
    if (!p->lcp.open) return;                         /* nothing else before LCP is up */
    switch (proto) {
    case PR_PAP:
        pap_in(p, d, n);
        break;
    case PR_IPCP:
        if (!p->cfg.pap || p->authed) cp_in(p, PR_IPCP, d, n);
        break;
    case PR_IP:
        if (p->ipcp.open) sm2_nat_input(p->nat, d, n);
        break;
    default: {                                        /* IPv6, CCP, CHAP ...: not here */
        unsigned char b[MRU];
        int k = n > MRU - 16 ? MRU - 16 : n;
        put16(b, (unsigned)proto);
        memcpy(b + 2, d, (size_t)k);
        ctl(p, PR_LCP, PROTO_REJ, ++p->ident & 0xFF, b, k + 2);
        break;
    }
    }
}

/* ---- the line ---- */

void sm2_ppp_input(sm2_ppp *p, const unsigned char *d, int n)
{
    int i;
    if (p->gone) return;
    for (i = 0; i < n && !p->gone; i++) {
        unsigned char b = d[i];
        if (p->slip) {
            if (b == S_END) {
                if (p->rl > 0 && !p->over && p->started) sm2_nat_input(p->nat, p->rx, p->rl);
                p->rl = p->over = p->esc = 0;
                continue;
            }
            if (b == S_ESC) { p->esc = 1; continue; }
            if (p->esc) { b = b == S_ESC_END ? S_END : b == S_ESC_ESC ? S_ESC : b; p->esc = 0; }
        } else {
            if (b == 0x7E) {
                if (p->rl >= 4 && !p->over && !p->esc && fcs16(0xFFFF, p->rx, p->rl) == 0xF0B8)
                    ppp_frame_in(p, p->rx, p->rl - 2);
                p->rl = p->over = p->esc = 0;
                continue;
            }
            if (b == 0x7D) { p->esc = 1; continue; }
            if (p->esc) { b ^= 0x20; p->esc = 0; }
        }
        if (p->rl < RXCAP) p->rx[p->rl++] = b;
        else p->over = 1;
    }
}

static void tick_cp(sm2_ppp *p, int proto, long long now)
{
    cp *c = proto == PR_LCP ? &p->lcp : &p->ipcp;
    if (!c->sent || c->ours || now < c->timer) return;
    if (c->tries >= MAX_CONF) {
        hang_up(p, proto == PR_LCP ? "no PPP from the caller" : "the caller did not take an address");
        return;
    }
    send_req(p, proto);
}

void sm2_ppp_poll(sm2_ppp *p)
{
    long long now = now_ms(p);
    if (!p->started || p->gone) return;
    if (!p->slip) {
        tick_cp(p, PR_LCP, now);
        if (!p->gone && p->lcp.open) tick_cp(p, PR_IPCP, now);
        if (!p->gone && p->auth_by && now >= p->auth_by) hang_up(p, "the caller did not log in");
    }
    if (!p->gone) sm2_nat_poll(p->nat);
}

void sm2_ppp_start(sm2_ppp *p)
{
    if (p->started) return;
    p->started = 1;
    if (p->slip) {
        char a[32], g[32], d[32], line[200];
        sm2_ip_text(p->cfg.net.client, a, sizeof a);
        sm2_ip_text(p->cfg.net.gateway, g, sizeof g);
        sm2_ip_text(p->cfg.net.dns, d, sizeof d);
        snprintf(line, sizeof line, "\r\nSLIP: your address is %s, gateway %s, DNS %s, MTU %d.\r\n",
                 a, g, d, SLIP_MTU);
        p->link.write(p->link.ctx, (const unsigned char *)line, (int)strlen(line));
        sm2_nat_set_mtu(p->nat, SLIP_MTU);
        ip_up(p);
        return;
    }
    LOGD(p->tag, "starting PPP");
    send_req(p, PR_LCP);
}

int sm2_ppp_up(const sm2_ppp *p)
{
    return p->started && !p->gone && (p->slip || p->ipcp.open);
}

sm2_ppp *sm2_ppp_new(sm2_loop *loop, int slip, const sm2_ppp_cfg *cfg,
                     const sm2_ppp_link *link, const char *tag)
{
    sm2_ppp *p = (sm2_ppp *)calloc(1, sizeof *p);
    sm2_nat_link nl;
    if (!p) abort();
    fcs_init();
    p->loop = loop;
    p->slip = slip;
    p->cfg = *cfg;
    p->link = *link;
    snprintf(p->tag, sizeof p->tag, "%s", tag);
    p->peer_mru = 1500;
    p->tx_accm = 0xFFFFFFFFu;
    p->magic = (uint32_t)sm2_now_ms() * 2246822519u + (uint32_t)(size_t)p;
    if (!p->magic) p->magic = 1;
    nl.send = nat_send;
    nl.ctx = p;
    p->nat = sm2_nat_new(loop, &cfg->net, &nl, tag);
    return p;
}

void sm2_ppp_free(sm2_ppp *p)
{
    if (!p) return;
    sm2_nat_free(p->nat);
    free(p);
}

/* ---- configuration ---- */

static int ip_parse(const char *s, unsigned long *ip)
{
    unsigned a, b, c, d;
    char junk;
    if (sscanf(s, "%u.%u.%u.%u%c", &a, &b, &c, &d, &junk) != 4 || a > 255 || b > 255 || c > 255 || d > 255)
        return -1;
    *ip = (unsigned long)a << 24 | (unsigned long)b << 16 | (unsigned long)c << 8 | d;
    return 0;
}

static int yes_no(const char *s, int *v)
{
    if (sm2_strcaseeq(s, "yes") || sm2_strcaseeq(s, "on") || sm2_strcaseeq(s, "true") || !strcmp(s, "1")) { *v = 1; return 0; }
    if (sm2_strcaseeq(s, "no") || sm2_strcaseeq(s, "off") || sm2_strcaseeq(s, "false") || !strcmp(s, "0")) { *v = 0; return 0; }
    return -1;
}

int sm2_ppp_read_cfg(const sm2_cfg *cfg, sm2_ppp_cfg *out, int *nodes, char *err, int errlen)
{
    static const char *const S = "service ppp";
    const char *v;
    int bad = 0;
    long k;
    memset(out, 0, sizeof *out);
    sm2_nat_defaults(&out->net);
    *nodes = 4;
    if (!cfg) return 0;
    k = sm2_cfg_get_int(cfg, S, "nodes", 4, &bad);
    if (bad || k < 0 || k > 1000) { snprintf(err, (size_t)errlen, "[%s] nodes: a number from 0", S); return -1; }
    *nodes = (int)k;
    if (ip_parse(sm2_cfg_get(cfg, S, "address", "10.0.2.15"), &out->net.client) ||
        ip_parse(sm2_cfg_get(cfg, S, "gateway", "10.0.2.2"), &out->net.gateway) ||
        ip_parse(sm2_cfg_get(cfg, S, "dns", "10.0.2.3"), &out->net.dns)) {
        snprintf(err, (size_t)errlen, "[%s] address, gateway and dns: write them as a.b.c.d", S);
        return -1;
    }
    if ((out->net.client & 0xFFFFFF00UL) != (out->net.gateway & 0xFFFFFF00UL) ||
        (out->net.dns & 0xFFFFFF00UL) != (out->net.gateway & 0xFFFFFF00UL) ||
        out->net.client == out->net.gateway || out->net.client == out->net.dns ||
        out->net.gateway == out->net.dns) {
        snprintf(err, (size_t)errlen, "[%s] address, gateway and dns: three different addresses in one /24", S);
        return -1;
    }
    if (yes_no(sm2_cfg_get(cfg, S, "localhost", "yes"), &out->net.localhost) ||
        yes_no(sm2_cfg_get(cfg, S, "internet", "yes"), &out->net.internet)) {
        snprintf(err, (size_t)errlen, "[%s] localhost and internet: use yes or no", S);
        return -1;
    }
    v = sm2_cfg_get(cfg, S, "login", "none");
    if (sm2_strcaseeq(v, "pap")) out->pap = 1;
    else if (!sm2_strcaseeq(v, "none")) { snprintf(err, (size_t)errlen, "[%s] login: none or pap", S); return -1; }
    snprintf(out->user, sizeof out->user, "%s", sm2_cfg_get(cfg, S, "user", ""));
    snprintf(out->password, sizeof out->password, "%s", sm2_cfg_get(cfg, S, "password", ""));
    return 0;
}
