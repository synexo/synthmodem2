/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Peer lines (see peer.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "callerid.h"
#include "conn.h"
#include "exchange.h"
#include "log.h"
#include "net.h"
#include "peer.h"
#include "synthmdm.h"

#define VERSION   1
#define MAX_FRAME 1024
#define BLOCK     160
#define JB_SIZE   8000           /* one second */
#define JB_PRIME  (3 * BLOCK)    /* 60 ms held before playing: the network's jitter */
#define JB_HIGH   (15 * BLOCK)   /* more than this: the far clock runs fast; drop back */

enum { F_CALL = 'C', F_ANSWERED = 'A', F_BUSY = 'B', F_NOANSWER = 'N', F_FAILED = 'F',
       F_AUDIO = 'P', F_HANGUP = 'X' };

/* ---- the jitter buffer ---- */

typedef struct {
    short s[JB_SIZE];
    int head, fill, primed;
} jitter;

static void jb_put(jitter *j, const unsigned char *d, int n)
{
    int i;
    for (i = 0; i + 1 < n; i += 2) {
        if (j->fill == JB_SIZE) { j->head = (j->head + 1) % JB_SIZE; j->fill--; }
        j->s[(j->head + j->fill) % JB_SIZE] = (short)(d[i] | d[i + 1] << 8);
        j->fill++;
    }
    if (j->fill > JB_HIGH) {             /* keep the delay down: drop the oldest */
        int drop = j->fill - 2 * JB_PRIME;
        j->head = (j->head + drop) % JB_SIZE;
        j->fill -= drop;
    }
}

static void jb_get(jitter *j, float *out, int n)
{
    int i;
    if (!j->primed && j->fill >= JB_PRIME) j->primed = 1;
    if (!j->primed || j->fill < n) {      /* nothing yet, or an underrun: silence, and wait again */
        memset(out, 0, (size_t)n * sizeof *out);
        j->primed = 0;
        return;
    }
    for (i = 0; i < n; i++) {
        out[i] = j->s[j->head] / 32768.0f;
        j->head = (j->head + 1) % JB_SIZE;
    }
    j->fill -= n;
}

/* ---- a peer line: one call, one connection ---- */

struct sm2_peer_server {
    struct sm2_exchange *x;
    sm2_loop *loop;
    sm2_sock sock;
    char target[128];
    int max, active;
};

typedef struct {
    sm2_end end;
    char tag[96];
    int *count;
    sm2_conn *conn;
    sm2_peer_server *srv;    /* answer side here: the listener it came in on */
    int outgoing;            /* we called them: our end answers on this exchange */
    int connected, failed, joined, gone;
    char number[128];
    char cid_number[24], cid_name[24];   /* answer side here: who called, as the far side said */
    unsigned char in[MAX_FRAME + 3];
    int nin;
    jitter jb;
} peer;

static void peer_free(peer *p)
{
    sm2_conn_close_after_flush(p->conn);   /* the last frame goes; a dead one is just freed */
    if (p->count) (*p->count)--;
    free(p);
}

static int send_frame(peer *p, int type, const void *d, int n)
{
    unsigned char f[MAX_FRAME + 3];
    if (!p->conn || !p->connected || n > MAX_FRAME) return -1;
    if (sm2_conn_room(p->conn) < n + 3) return -1;   /* never half a frame: drop it */
    f[0] = (unsigned char)type;
    f[1] = (unsigned char)(n >> 8);
    f[2] = (unsigned char)n;
    if (n) memcpy(f + 3, d, (size_t)n);
    return sm2_conn_write(p->conn, f, n + 3) == n + 3 ? 0 : -1;
}

/* The line is gone (hang-up frame, or the connection closed). */
static void line_gone(peer *p, const char *why)
{
    sm2_call *c = p->end.call;
    LOGI(p->tag, "%s", why);
    p->gone = 1;
    if (c && p->outgoing && sm2_call_state_of(c) == SM2_CALL_RINGING) {
        sm2_call_refuse(c, SM2_END_FAILED);   /* the exchange tells us ended(); we go then */
        return;
    }
    if (c) sm2_call_leave(c, &p->end);
    peer_free(p);
}

/* ---- the end's operations ---- */

static void e_tx(sm2_end *e, float *out, int n) { jb_get(&((peer *)e)->jb, out, n); }

static void e_rx(sm2_end *e, const float *in, int n)
{
    peer *p = (peer *)e;
    unsigned char d[2 * BLOCK];
    int i;
    if (n > BLOCK) n = BLOCK;
    if (!p->end.call || sm2_call_state_of(p->end.call) != SM2_CALL_UP) return;   /* ring-back stays local */
    for (i = 0; i < n; i++) {
        float v = in[i] * 32767.0f;
        int s = v > 32767.0f ? 32767 : v < -32768.0f ? -32768 : (int)v;
        d[2 * i] = (unsigned char)(s & 0xff);
        d[2 * i + 1] = (unsigned char)((s >> 8) & 0xff);
    }
    send_frame(p, F_AUDIO, d, 2 * n);
}

static void e_answered(sm2_end *e)
{
    peer *p = (peer *)e;
    LOGI(p->tag, "answered; telling the caller");
    send_frame(p, F_ANSWERED, NULL, 0);
}

static void e_ended(sm2_end *e, sm2_end_why why)
{
    peer *p = (peer *)e;
    if (!p->gone) {
        if (p->outgoing || why == SM2_END_HANGUP) send_frame(p, F_HANGUP, NULL, 0);
        else if (why == SM2_END_BUSY) send_frame(p, F_BUSY, NULL, 0);
        else if (why == SM2_END_NOANSWER) send_frame(p, F_NOANSWER, NULL, 0);
        else send_frame(p, F_FAILED, "no connection", 13);
    }
    peer_free(p);
}

static const sm2_end_ops OPS = { e_tx, e_rx, NULL, NULL, NULL, NULL, e_answered, e_ended, NULL };

/* ---- frames ---- */

/* Answer side here: the far instance asks us to dial. */
static int on_call_frame(peer *p, const unsigned char *d, int n)
{
    char err[200], num[256];
    const char *dial;
    int len = n - 2;
    if (n < 3 || d[0] != VERSION) {
        send_frame(p, F_FAILED, "unknown peer version", 20);
        LOGW(p->tag, "a peer that speaks another version; refused");
        peer_free(p);
        return -1;
    }
    if (d[1] & 1) {   /* the bypass flag: reserved for data calls */
        send_frame(p, F_FAILED, "data calls not taken", 20);
        peer_free(p);
        return -1;
    }
    if (len >= (int)sizeof num) len = (int)sizeof num - 1;
    memcpy(num, d + 2, (size_t)len);
    num[len] = 0;
    {
        /* after the number, a 0 and the caller's ID: number, 0, name (a
         * version 1 peer without it ends at the number, and one that only
         * knows the number reads up to the 0) */
        char rest[128];
        int at = (int)strlen(num) + 1, k = 0;
        if (at < len) {
            while (at < len && num[at] && k < (int)sizeof rest - 1) rest[k++] = num[at++];
            rest[k] = 0;
            if (!strcmp(rest, "P")) strcpy(p->cid_number, "P");
            else sm2_cid_number_from(p->cid_number, sizeof p->cid_number, rest);
            at++;
            k = 0;
            while (at < len && num[at] && k < (int)sizeof rest - 1) rest[k++] = num[at++];
            rest[k] = 0;
            sm2_cid_name_from(p->cid_name, sizeof p->cid_name, rest);
        }
    }
    dial = sm2_inbound_target(p->srv->target);
    /* a peer line rings its target, whatever the far modem dialled */
    LOGI(p->tag, "a call (the far side dialled %s); ringing %s", num, dial);
    if (!sm2_exchange_dial(p->srv->x, &p->end, dial, err, sizeof err)) {
        LOGI(p->tag, "%s", err);
        send_frame(p, F_FAILED, err, (int)strlen(err));
        peer_free(p);
        return -1;
    }
    p->joined = 1;
    return 0;
}

/* One frame; -1 when p was freed. */
static int on_frame(peer *p, int type, const unsigned char *d, int n)
{
    sm2_call *c = p->end.call;
    switch (type) {
    case F_AUDIO:
        if (c) jb_put(&p->jb, d, n);
        return 0;
    case F_CALL:
        if (p->outgoing || p->joined) return 0;
        return on_call_frame(p, d, n);
    case F_HANGUP:
        line_gone(p, "the far side hung up");
        return -1;
    default:
        break;
    }
    if (!p->outgoing || !c || sm2_call_state_of(c) != SM2_CALL_RINGING) return 0;
    switch (type) {
    case F_ANSWERED:
        sm2_call_answer(c);
        break;
    case F_BUSY:
        LOGI(p->tag, "busy at the far side");
        p->gone = 1;
        sm2_call_refuse(c, SM2_END_BUSY);
        break;
    case F_NOANSWER:
        LOGI(p->tag, "no answer at the far side");
        p->gone = 1;
        sm2_call_refuse(c, SM2_END_NOANSWER);
        break;
    case F_FAILED:
        LOGI(p->tag, "the far side: %.*s", n, (const char *)d);
        p->gone = 1;
        sm2_call_refuse(c, SM2_END_FAILED);
        break;
    default:
        break;
    }
    return 0;
}

static void conn_data(void *ctx, const unsigned char *d, int n)
{
    peer *p = (peer *)ctx;
    while (n > 0) {
        int k = (int)sizeof p->in - p->nin, used = 0;
        if (k > n) k = n;
        memcpy(p->in + p->nin, d, (size_t)k);
        p->nin += k;
        d += k;
        n -= k;
        for (;;) {
            int len;
            if (p->nin - used < 3) break;
            len = p->in[used + 1] << 8 | p->in[used + 2];
            if (len > MAX_FRAME) { line_gone(p, "the far side sent nonsense; hanging up"); return; }
            if (p->nin - used < 3 + len) break;
            if (on_frame(p, p->in[used], p->in + used + 3, len)) return;
            used += 3 + len;
        }
        memmove(p->in, p->in + used, (size_t)(p->nin - used));
        p->nin -= used;
    }
}

static void conn_closed(void *ctx)
{
    peer *p = (peer *)ctx;
    p->connected = 0;
    line_gone(p, "the line to the far side closed");
}

static void conn_connected(void *ctx)
{
    peer *p = (peer *)ctx;
    unsigned char d[2 + sizeof p->number + 2 * 24];
    const char *cn = p->end.call ? sm2_call_cid_number(p->end.call) : "";
    const char *cm = p->end.call ? sm2_call_cid_name(p->end.call) : "";
    int n = (int)strlen(p->number);
    p->connected = 1;
    LOGI(p->tag, "connected; calling its line (we dialled %s)", p->number);
    d[0] = VERSION;
    d[1] = 0;                       /* flags: an audio call */
    memcpy(d + 2, p->number, (size_t)n);
    n += 2;
    if (cn[0] || cm[0]) {           /* the caller's ID, after a 0 */
        d[n++] = 0;
        memcpy(d + n, cn, strlen(cn) + 1);
        n += (int)strlen(cn) + 1;
        memcpy(d + n, cm, strlen(cm));
        n += (int)strlen(cm);
    }
    send_frame(p, F_CALL, d, n);
}

static void conn_failed(void *ctx, int refused, const char *why)
{
    peer *p = (peer *)ctx;
    (void)refused;
    LOGI(p->tag, "%s", why);
    p->failed = 1;
    p->gone = 1;
    if (p->joined && p->end.call) sm2_call_refuse(p->end.call, SM2_END_FAILED);
}

static void set_sink(peer *p)
{
    sm2_conn_sink s;
    s.connected = conn_connected;
    s.failed = conn_failed;
    s.data = conn_data;
    s.closed = conn_closed;
    s.ctx = p;
    sm2_conn_set_sink(p->conn, &s);
}

static peer *alloc(const char *tag, int *count)
{
    peer *p = (peer *)calloc(1, sizeof *p);
    if (!p) abort();
    snprintf(p->tag, sizeof p->tag, "%s", tag);
    p->end.ops = &OPS;
    p->end.name = p->tag;
    p->end.term = "ANSI";
    p->end.cid_number = p->cid_number;
    p->end.cid_name = p->cid_name;
    p->count = count;
    if (count) (*count)++;
    return p;
}

/* ---- call side here ---- */

sm2_end *sm2_peer_call(sm2_loop *loop, const char *host, int port, const char *number,
                       int *count, char *err, int errlen)
{
    char tag[96];
    peer *p;
    sm2_conn_sink s;
    snprintf(tag, sizeof tag, "peer %s:%d", host, port);
    p = alloc(tag, count);
    p->outgoing = 1;
    snprintf(p->number, sizeof p->number, "%s", number);
    memset(&s, 0, sizeof s);
    p->conn = sm2_conn_connect(loop, host, port, SM2_CONN_RAW, &s, err, errlen);
    if (!p->conn) { peer_free(p); return NULL; }
    set_sink(p);
    return &p->end;
}

void sm2_peer_joined(sm2_end *e)
{
    peer *p = (peer *)e;
    p->joined = 1;
    if (p->failed && p->end.call) sm2_call_refuse(p->end.call, SM2_END_FAILED);
}

/* ---- answer side here ---- */

static void on_accept(void *ctx, sm2_sock ls)
{
    sm2_peer_server *srv = (sm2_peer_server *)ctx;
    char addr[80], tag[96];
    sm2_conn_sink none;
    sm2_conn *conn;
    peer *p;
    sm2_sock s = sm2_tcp_accept(ls, addr, sizeof addr);
    if (s == SM2_BAD_SOCK) return;
    memset(&none, 0, sizeof none);
    conn = sm2_conn_adopt(srv->loop, s, SM2_CONN_RAW, addr, &none);
    snprintf(tag, sizeof tag, "peer %s", addr);
    if (srv->active >= srv->max) {
        unsigned char busy[3] = { F_BUSY, 0, 0 };
        LOGI(tag, "all %d peer lines in use", srv->max);
        sm2_conn_write(conn, busy, 3);
        sm2_conn_close_after_flush(conn);
        return;
    }
    p = alloc(tag, &srv->active);
    p->srv = srv;
    p->conn = conn;
    p->connected = 1;
    set_sink(p);
    LOGI(tag, "a peer line called in");
}

sm2_peer_server *sm2_peer_listen(struct sm2_exchange *x, const char *address, const char *target,
                                 int calls, char *err, int errlen)
{
    char host[256], why[200];
    int port;
    sm2_peer_server *s;
    if (sm2_parse_hostport(address, host, sizeof host, &port)) {
        snprintf(err, (size_t)errlen, "%s: use [host:]port", address);
        return NULL;
    }
    s = (sm2_peer_server *)calloc(1, sizeof *s);
    if (!s) abort();
    s->x = x;
    s->loop = sm2_exchange_loop(x);
    s->max = calls > 0 ? calls : 4;
    snprintf(s->target, sizeof s->target, "%s", target ? target : "");
    s->sock = sm2_tcp_listen(host, port, why, sizeof why);
    if (s->sock == SM2_BAD_SOCK) {
        snprintf(err, (size_t)errlen, "%s: %s", address, why);
        free(s);
        return NULL;
    }
    sm2_loop_watch(s->loop, s->sock, on_accept, s);
    LOGI("peer", "peer lines on %s port %d ring %s", host[0] ? host : "every address",
         sm2_sock_local_port(s->sock), s->target[0] ? s->target : "menu");
    return s;
}

void sm2_peer_server_free(sm2_peer_server *s)
{
    if (!s) return;
    sm2_loop_unwatch(s->loop, s->sock);
    sm2_sock_close(s->sock);
    free(s);
}

int sm2_peer_server_port(const sm2_peer_server *s) { return s ? sm2_sock_local_port(s->sock) : -1; }
