/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A call's TCP connection (see conn.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "conn.h"
#include "log.h"
#include "net.h"

#define OUTCAP 65536

enum { T_SE = 240, T_SB = 250, T_WILL = 251, T_WONT = 252, T_DO = 253, T_DONT = 254, T_IAC = 255 };
enum { O_BINARY = 0, O_ECHO = 1, O_SGA = 3, O_TTYPE = 24, O_NAWS = 31 };
enum { TS_DATA, TS_IAC, TS_OPT, TS_SB, TS_SB_IAC, TS_CR };

struct sm2_conn {
    sm2_loop *loop;
    sm2_sock s;
    int mode;
    sm2_conn_sink sink;
    char peer[80];
    char term[32];
    int connecting, open, paused, lingering, watching_w;
    int half, shut;                   /* shutdown_write asked for, and done */
    int depth, dead;                  /* freed inside a callback: wait until it returns */
    unsigned char out[OUTCAP];
    int oh, ol;                       /* ring buffer head and length */
    /* telnet */
    int ts, cmd;
    unsigned char sb[64];
    int nsb, sb_over;
    unsigned char us[256], him[256], us_pend[256], him_pend[256];
};

static void destroy(sm2_conn *c)
{
    if (c->s != SM2_BAD_SOCK) {
        sm2_loop_unwatch(c->loop, c->s);
        sm2_sock_close(c->s);
    }
    if (c->connecting) sm2_loop_hold(c->loop, -1);
    free(c);
}

static void enter(sm2_conn *c) { c->depth++; }
/* returns 1 if the connection is gone */
static int leave(sm2_conn *c)
{
    if (--c->depth == 0 && c->dead) { destroy(c); return 1; }
    return 0;
}

/* ---- output ---- */

static void on_writable(void *ctx, sm2_sock s);

static void flush(sm2_conn *c)
{
    while (c->ol > 0 && c->open) {
        int chunk = c->ol < OUTCAP - c->oh ? c->ol : OUTCAP - c->oh;
        int n = sm2_sock_write(c->s, c->out + c->oh, chunk);
        if (n < 0 && sm2_sock_would_block()) break;
        if (n <= 0) { c->ol = 0; break; }        /* the read side reports the close */
        c->oh = (c->oh + n) % OUTCAP;
        c->ol -= n;
    }
    if (c->ol > 0 && c->open && !c->watching_w) {
        sm2_loop_watch_write(c->loop, c->s, on_writable, c);
        c->watching_w = 1;
    } else if ((c->ol == 0 || !c->open) && c->watching_w) {
        sm2_loop_unwatch_write(c->loop, c->s);
        c->watching_w = 0;
    }
    if (c->half && !c->shut && c->ol == 0 && c->open) {
        sm2_sock_shutdown_write(c->s);
        c->shut = 1;
    }
    if (c->lingering && c->ol == 0 && !c->depth) destroy(c);
    else if (c->lingering && c->ol == 0) c->dead = 1;
}

static void put(sm2_conn *c, const unsigned char *d, int n)
{
    while (n-- > 0 && c->ol < OUTCAP) {
        c->out[(c->oh + c->ol) % OUTCAP] = *d++;
        c->ol++;
    }
}

static void put3(sm2_conn *c, int a, int b, int o)
{
    unsigned char x[3];
    x[0] = (unsigned char)a; x[1] = (unsigned char)b; x[2] = (unsigned char)o;
    put(c, x, 3);
}

static void on_writable(void *ctx, sm2_sock s)
{
    sm2_conn *c = (sm2_conn *)ctx;
    (void)s;
    enter(c);
    flush(c);
    leave(c);
}

int sm2_conn_room(const sm2_conn *c) { return (OUTCAP - c->ol) / 2; }

int sm2_conn_write(sm2_conn *c, const unsigned char *d, int n)
{
    int i;
    if (!c->open || c->lingering || c->half) return n;   /* nowhere to go: drop */
    for (i = 0; i < n && OUTCAP - c->ol >= 2; i++) {
        unsigned char b = d[i];
        put(c, &b, 1);
        if (c->mode != SM2_CONN_RAW) {
            if (b == T_IAC) put(c, &b, 1);
            else if (b == '\r' && !c->us[O_BINARY]) { b = 0; put(c, &b, 1); }
        }
    }
    flush(c);
    return i;
}

void sm2_conn_send_text(sm2_conn *c, const char *s)
{
    put(c, (const unsigned char *)s, (int)strlen(s));
    flush(c);
}

/* ---- telnet ---- */

static int want_us(const sm2_conn *c, int o)
{
    if (o == O_BINARY || o == O_SGA) return 1;
    if (o == O_ECHO) return c->mode == SM2_CONN_TELNET_SERVER;
    if (o == O_TTYPE || o == O_NAWS) return c->mode == SM2_CONN_TELNET_CLIENT;
    return 0;
}

static int want_him(const sm2_conn *c, int o)
{
    if (o == O_BINARY || o == O_SGA) return 1;
    if (o == O_ECHO) return c->mode == SM2_CONN_TELNET_CLIENT;
    return 0;
}

static void send_naws(sm2_conn *c)
{
    static const unsigned char N[] = { T_IAC, T_SB, O_NAWS, 0, 80, 0, 24, T_IAC, T_SE };
    put(c, N, (int)sizeof N);
}

static void negotiate(sm2_conn *c, int cmd, int o)
{
    switch (cmd) {
    case T_WILL:
        if (c->him[o]) c->him_pend[o] = 0;
        else if (want_him(c, o)) { c->him[o] = 1; put3(c, T_IAC, T_DO, o); }
        else put3(c, T_IAC, T_DONT, o);
        break;
    case T_WONT:
        if (c->him[o]) { c->him[o] = 0; if (!c->him_pend[o]) put3(c, T_IAC, T_DONT, o); }
        c->him_pend[o] = 0;
        break;
    case T_DO:
        if (c->us[o]) c->us_pend[o] = 0;
        else if (want_us(c, o)) {
            c->us[o] = 1;
            put3(c, T_IAC, T_WILL, o);
            if (o == O_NAWS) send_naws(c);
        } else put3(c, T_IAC, T_WONT, o);
        break;
    case T_DONT:
        if (c->us[o]) { c->us[o] = 0; if (!c->us_pend[o]) put3(c, T_IAC, T_WONT, o); }
        c->us_pend[o] = 0;
        break;
    }
}

static void subneg(sm2_conn *c)
{
    if (c->sb_over || c->nsb < 2) return;
    if (c->sb[0] == O_TTYPE && c->sb[1] == 1 && c->us[O_TTYPE]) {      /* SEND */
        unsigned char h[4];
        h[0] = T_IAC; h[1] = T_SB; h[2] = O_TTYPE; h[3] = 0;           /* IS */
        put(c, h, 4);
        put(c, (const unsigned char *)c->term, (int)strlen(c->term));
        h[0] = T_IAC; h[1] = T_SE;
        put(c, h, 2);
    }
}

/* Strip telnet from buf in place; returns the payload length. */
static int telnet_in(sm2_conn *c, unsigned char *buf, int n)
{
    int i, k = 0;
    for (i = 0; i < n; i++) {
        unsigned char b = buf[i];
        switch (c->ts) {
        case TS_CR:
            c->ts = TS_DATA;
            if (b == 0) break;                         /* CR NUL is CR */
            /* fall through */
        case TS_DATA:
            if (b == T_IAC) c->ts = TS_IAC;
            else {
                buf[k++] = b;
                if (b == '\r' && !c->him[O_BINARY]) c->ts = TS_CR;
            }
            break;
        case TS_IAC:
            if (b == T_IAC) { buf[k++] = b; c->ts = TS_DATA; }
            else if (b >= T_WILL) { c->cmd = b; c->ts = TS_OPT; }
            else if (b == T_SB) { c->nsb = 0; c->sb_over = 0; c->ts = TS_SB; }
            else c->ts = TS_DATA;                      /* NOP, GA, AYT ...: ignored */
            break;
        case TS_OPT:
            negotiate(c, c->cmd, b);
            c->ts = TS_DATA;
            break;
        case TS_SB:
            if (b == T_IAC) c->ts = TS_SB_IAC;
            else if (c->nsb < (int)sizeof c->sb) c->sb[c->nsb++] = b;
            else c->sb_over = 1;
            break;
        case TS_SB_IAC:
            if (b == T_SE) { subneg(c); c->ts = TS_DATA; }
            else {
                if (b == T_IAC && c->nsb < (int)sizeof c->sb) c->sb[c->nsb++] = b;
                c->ts = TS_SB;
            }
            break;
        }
    }
    return k;
}

/* ---- input ---- */

static void on_readable(void *ctx, sm2_sock s)
{
    sm2_conn *c = (sm2_conn *)ctx;
    unsigned char buf[4096];
    int n = sm2_sock_read(s, buf, sizeof buf);

    if (n < 0 && sm2_sock_would_block()) return;
    enter(c);
    if (n <= 0) {
        LOGD("net", "%s closed", c->peer);
        c->open = 0;
        sm2_loop_unwatch(c->loop, c->s);
        c->watching_w = 0;
        if (c->sink.closed) c->sink.closed(c->sink.ctx);
        leave(c);
        return;
    }
    if (c->mode != SM2_CONN_RAW) n = telnet_in(c, buf, n);
    if (n > 0 && c->sink.data && !c->dead) c->sink.data(c->sink.ctx, buf, n);
    if (!c->dead) flush(c);                            /* negotiation replies */
    leave(c);
}

static void start_reading(sm2_conn *c)
{
    if (c->open && !c->paused && !c->lingering) sm2_loop_watch(c->loop, c->s, on_readable, c);
}

void sm2_conn_pause(sm2_conn *c, int paused)
{
    if (c->paused == paused) return;
    c->paused = paused;
    if (!c->open) return;
    if (paused) {
        /* keep a pending write watch, drop the read side */
        sm2_loop_watch(c->loop, c->s, NULL, NULL);
        if (!c->watching_w) sm2_loop_unwatch(c->loop, c->s);
    } else start_reading(c);
}

/* ---- connect ---- */

static void on_connect(void *ctx, sm2_sock s)
{
    sm2_conn *c = (sm2_conn *)ctx;
    char why[160];
    int refused;
    (void)s;
    sm2_loop_unwatch_write(c->loop, c->s);
    c->connecting = 0;
    sm2_loop_hold(c->loop, -1);
    enter(c);
    if (sm2_tcp_connect_result(c->s, &refused, why, sizeof why)) {
        LOGI("net", "%s: %s", c->peer, why);
        if (c->sink.failed) c->sink.failed(c->sink.ctx, refused, why);
    } else {
        LOGD("net", "%s connected", c->peer);
        c->open = 1;
        start_reading(c);
        if (c->sink.connected) c->sink.connected(c->sink.ctx);
        if (!c->dead) flush(c);
    }
    leave(c);
}

static sm2_conn *alloc(sm2_loop *l, int mode, const sm2_conn_sink *sink)
{
    sm2_conn *c = (sm2_conn *)calloc(1, sizeof *c);
    if (!c) abort();
    c->loop = l;
    c->mode = mode;
    c->s = SM2_BAD_SOCK;
    if (sink) c->sink = *sink;
    snprintf(c->term, sizeof c->term, "ANSI");
    return c;
}

sm2_conn *sm2_conn_connect(sm2_loop *l, const char *host, int port, int mode,
                           const sm2_conn_sink *sink, char *err, int errlen)
{
    sm2_conn *c;
    sm2_sock s = sm2_tcp_connect_start(host, port, err, errlen);
    if (s == SM2_BAD_SOCK) return NULL;
    c = alloc(l, mode, sink);
    c->s = s;
    snprintf(c->peer, sizeof c->peer, strchr(host, ':') ? "[%s]:%d" : "%s:%d", host, port);
    c->connecting = 1;
    sm2_loop_hold(l, 1);
    sm2_loop_watch_write(l, s, on_connect, c);
    return c;
}

sm2_conn *sm2_conn_adopt(sm2_loop *l, sm2_sock s, int mode, const char *peer,
                         const sm2_conn_sink *sink)
{
    sm2_conn *c = alloc(l, mode, sink);
    c->s = s;
    c->open = 1;
    snprintf(c->peer, sizeof c->peer, "%s", peer ? peer : "?");
    if (mode == SM2_CONN_TELNET_SERVER) {
        /* character at a time, and we echo (the modem's AT echo, or the far end's) */
        c->us[O_ECHO] = c->us_pend[O_ECHO] = 1;
        c->us[O_SGA] = c->us_pend[O_SGA] = 1;
        put3(c, T_IAC, T_WILL, O_ECHO);
        put3(c, T_IAC, T_WILL, O_SGA);
    }
    start_reading(c);
    flush(c);
    return c;
}

void sm2_conn_set_sink(sm2_conn *c, const sm2_conn_sink *sink) { c->sink = *sink; }
void sm2_conn_set_term(sm2_conn *c, const char *term) { snprintf(c->term, sizeof c->term, "%s", term); }
const char *sm2_conn_peer(const sm2_conn *c) { return c->peer; }

void sm2_conn_free(sm2_conn *c)
{
    if (!c) return;
    memset(&c->sink, 0, sizeof c->sink);
    if (c->depth) c->dead = 1;
    else destroy(c);
}

void sm2_conn_shutdown_write(sm2_conn *c)
{
    if (!c || c->half) return;
    c->half = 1;
    if (c->open) flush(c);
}

void sm2_conn_close_after_flush(sm2_conn *c)
{
    if (!c) return;
    memset(&c->sink, 0, sizeof c->sink);
    if (c->connecting || !c->open) { sm2_conn_free(c); return; }
    c->lingering = 1;
    sm2_loop_watch(c->loop, c->s, NULL, NULL);
    flush(c);
}
