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
#include "secure.h"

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
    /* TLS or SSH under the payload, once TCP has connected */
    sm2_conn_secure secure;
    sm2_sec_cfg sec_cfg;
    char host[256], user[64], password[128], sterm[32];
    int port;
    sm2_sec *sec;
    int handshaking;
    int sec_held;                     /* a hold on virtual time while it logs in */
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
        int gone = 0;
        sm2_loop_unwatch(c->loop, c->s);
        if (c->sec) gone = c->sec->ops->close(c->sec);
        if (!gone) sm2_sock_close(c->s);
    }
    memset(c->password, 0, sizeof c->password);
    if (c->connecting) sm2_loop_hold(c->loop, -1);
    if (c->sec_held) sm2_loop_hold(c->loop, -1);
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

static int x_write(sm2_conn *c, const unsigned char *d, int n)
{
    int r;
    if (!c->sec) {
        r = sm2_sock_write(c->s, d, n);
        if (r < 0 && sm2_sock_would_block()) return 0;
        return r <= 0 ? -1 : r;
    }
    return c->sec->ops->write(c->sec, d, n);
}

static int x_wants_write(sm2_conn *c)
{
    return c->sec && c->open && c->sec->ops->wants_write(c->sec);
}

static void flush(sm2_conn *c)
{
    while (c->ol > 0 && c->open) {
        int chunk = c->ol < OUTCAP - c->oh ? c->ol : OUTCAP - c->oh;
        int n = x_write(c, c->out + c->oh, chunk);
        if (n == 0) break;
        if (n < 0) { c->ol = 0; break; }         /* the read side reports the close */
        c->oh = (c->oh + n) % OUTCAP;
        c->ol -= n;
    }
    if ((c->ol > 0 || x_wants_write(c)) && c->open && !c->watching_w) {
        sm2_loop_watch_write(c->loop, c->s, on_writable, c);
        c->watching_w = 1;
    } else if (((c->ol == 0 && !x_wants_write(c)) || !c->open) && c->watching_w) {
        sm2_loop_unwatch_write(c->loop, c->s);
        c->watching_w = 0;
    }
    if (c->half && !c->shut && c->ol == 0 && c->open && !c->sec) {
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

static void step_handshake(sm2_conn *c);
static void drain(sm2_conn *c);

/* Hold virtual time while a secure session waits on its host (a login), so
 * the call does not time out on a machine that answers in real time.  Not
 * while paused: then it waits on us, and only moving time unpauses it. */
static void sec_hold(sm2_conn *c)
{
    int b = c->sec && c->open && !c->paused && !c->dead && c->sec->ops->busy(c->sec);
    if (b != c->sec_held) { sm2_loop_hold(c->loop, b ? 1 : -1); c->sec_held = b; }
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

/* >0 bytes, 0 closed, -1 nothing now */
static int x_read(sm2_conn *c, unsigned char *buf, int n)
{
    int r;
    if (c->sec) return c->sec->ops->read(c->sec, buf, n);
    r = sm2_sock_read(c->s, buf, n);
    if (r < 0 && sm2_sock_would_block()) return -1;
    return r < 0 ? 0 : r;
}

/* Read what there is.  A plain socket is read once per wakeup; a secure one
 * until it has nothing, since it may hold decrypted bytes the socket no
 * longer shows. */
static void drain(sm2_conn *c)
{
    unsigned char buf[4096];
    int n, rounds = 0;
    enter(c);
    while (c->open && !c->dead && !(c->paused && rounds) && rounds < 64) {
        rounds++;
        n = x_read(c, buf, sizeof buf);
        if (n < 0) break;
        if (n == 0) {
            LOGD("net", "%s closed", c->peer);
            c->open = 0;
            sm2_loop_unwatch(c->loop, c->s);
            c->watching_w = 0;
            if (c->sink.closed) c->sink.closed(c->sink.ctx);
            break;
        }
        if (c->mode != SM2_CONN_RAW) n = telnet_in(c, buf, n);
        if (n > 0 && c->sink.data && !c->dead) c->sink.data(c->sink.ctx, buf, n);
        if (!c->sec) break;
    }
    if (!c->dead) {
        flush(c);                                      /* negotiation replies */
        sec_hold(c);
    }
    leave(c);
}

static void on_readable(void *ctx, sm2_sock s)
{
    sm2_conn *c = (sm2_conn *)ctx;
    (void)s;
    if (c->handshaking) { step_handshake(c); return; }
    drain(c);
}

static void on_writable(void *ctx, sm2_sock s)
{
    sm2_conn *c = (sm2_conn *)ctx;
    (void)s;
    if (c->handshaking) { step_handshake(c); return; }
    enter(c);
    flush(c);
    if (!c->dead && c->sec && c->sec->ops->pending(c->sec)) drain(c);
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
    sec_hold(c);
    if (paused) {
        /* keep a pending write watch, drop the read side */
        sm2_loop_watch(c->loop, c->s, NULL, NULL);
        if (!c->watching_w) sm2_loop_unwatch(c->loop, c->s);
    } else {
        start_reading(c);
        sm2_conn_poll(c);
    }
}

void sm2_conn_poll(sm2_conn *c)
{
    if (c && c->sec && c->open && !c->paused && !c->handshaking && !c->dead &&
        c->sec->ops->pending(c->sec))
        drain(c);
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
    } else if (c->secure.kind != SM2_SEC_NONE) {
        LOGD("net", "%s connected; starting %s", c->peer, c->secure.kind == SM2_SEC_TLS ? "TLS" : "SSH");
        if (c->secure.kind == SM2_SEC_TLS)
            c->sec = sm2_tls_client(c->s, c->host, &c->sec_cfg, c->peer, why, sizeof why);
        else
            c->sec = sm2_ssh_client(c->s, c->host, c->port, c->user, c->password, c->sterm,
                                    &c->sec_cfg, c->peer, why, sizeof why);
        memset(c->password, 0, sizeof c->password);
        if (!c->sec) {
            LOGI("net", "%s: %s", c->peer, why);
            if (c->sink.failed) c->sink.failed(c->sink.ctx, 0, why);
        } else {
            c->handshaking = 1;
            c->connecting = 1;              /* hold virtual time until it is done */
            sm2_loop_hold(c->loop, 1);
            sm2_loop_watch(c->loop, c->s, on_readable, c);
            step_handshake(c);
        }
    } else {
        LOGD("net", "%s connected", c->peer);
        c->open = 1;
        start_reading(c);
        if (c->sink.connected) c->sink.connected(c->sink.ctx);
        if (!c->dead) flush(c);
    }
    leave(c);
}

static void step_handshake(sm2_conn *c)
{
    char why[400];
    int r;
    enter(c);
    r = c->sec->ops->handshake(c->sec, why, sizeof why);
    if (r == 0) {
        int w = c->sec->ops->wants_write(c->sec);
        if (w && !c->watching_w) { sm2_loop_watch_write(c->loop, c->s, on_writable, c); c->watching_w = 1; }
        else if (!w && c->watching_w) { sm2_loop_unwatch_write(c->loop, c->s); c->watching_w = 0; }
        leave(c);
        return;
    }
    c->handshaking = 0;
    c->connecting = 0;
    sm2_loop_hold(c->loop, -1);
    if (c->watching_w) { sm2_loop_unwatch_write(c->loop, c->s); c->watching_w = 0; }
    if (r < 0) {
        LOGI("net", "%s: %s", c->peer, why);
        sm2_loop_unwatch(c->loop, c->s);
        if (c->sink.failed) c->sink.failed(c->sink.ctx, 0, why);
        leave(c);
        return;
    }
    LOGD("net", "%s secure", c->peer);
    c->open = 1;
    if (c->paused) sm2_loop_watch(c->loop, c->s, NULL, NULL);
    if (c->sink.connected) c->sink.connected(c->sink.ctx);
    /* a paused caller is not ready for what the host said first (a login
     * prompt, or why it failed); it stays queued until the unpause */
    if (!c->dead && !c->paused) drain(c);
    else if (!c->dead) sec_hold(c);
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
    return sm2_conn_connect_secure(l, host, port, mode, NULL, sink, err, errlen);
}

sm2_conn *sm2_conn_connect_secure(sm2_loop *l, const char *host, int port, int mode,
                                  const sm2_conn_secure *sec, const sm2_conn_sink *sink,
                                  char *err, int errlen)
{
    sm2_conn *c;
    sm2_sock s;
    if (sec && sec->kind == SM2_SEC_TLS && !sm2_tls_available()) {
        snprintf(err, (size_t)errlen, "this build of synthmodem2 has no TLS (built without OpenSSL)");
        return NULL;
    }
    if (sec && sec->kind == SM2_SEC_SSH && !sm2_ssh_available()) {
        snprintf(err, (size_t)errlen, "this build of synthmodem2 has no SSH (built without libssh)");
        return NULL;
    }
    s = sm2_tcp_connect_start(host, port, err, errlen);
    if (s == SM2_BAD_SOCK) return NULL;
    c = alloc(l, mode, sink);
    c->s = s;
    c->port = port;
    snprintf(c->host, sizeof c->host, "%s", host);
    if (sec && sec->kind != SM2_SEC_NONE) {
        c->secure = *sec;
        c->secure.cfg = NULL; c->secure.user = c->secure.password = c->secure.term = NULL;
        if (sec->cfg) c->sec_cfg = *sec->cfg;
        else sm2_sec_cfg_default(&c->sec_cfg);
        snprintf(c->user, sizeof c->user, "%s", sec->user ? sec->user : "");
        snprintf(c->password, sizeof c->password, "%s", sec->password ? sec->password : "");
        snprintf(c->sterm, sizeof c->sterm, "%s", sec->term ? sec->term : "");
    }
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
