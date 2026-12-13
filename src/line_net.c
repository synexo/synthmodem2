/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A TCP service on the far side of an audio call (see line.h).  The far-end
 * modem carries the call's audio; its data side is a TCP connection to a
 * telnet host, or a caller who reached this port from the network.  This is
 * the synthmodem gateway: the port's modem trains against a real modem
 * signal, at the speed its AT+MS settings allow, before a byte flows.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "conn.h"
#include "far.h"
#include "line.h"
#include "log.h"

#define DRAIN_BLOCKS 500     /* after the service closes, up to 10 s to send what it said last */

typedef struct {
    sm2_line base;
    sm2_loop *loop;
    char tag[64];
    sm2_conn *conn;
    sm2_far fm;
    int far_on, paused, warned;
    int ev_answered, ev_busy, ev_dropped;
    int conn_gone, drain;
} net_line;

/* ---- the far modem ---- */

static void far_data(void *ctx, const unsigned char *d, int n)
{
    net_line *x = (net_line *)ctx;
    int took;
    if (!x->conn || x->conn_gone) return;
    took = sm2_conn_write(x->conn, d, n);
    if (took < n && !x->warned) {
        LOGW(x->tag, "network is not keeping up; data lost");
        x->warned = 1;
    }
}

static void far_lost(void *ctx, const char *why)
{
    net_line *x = (net_line *)ctx;
    (void)why;
    x->ev_dropped = 1;
}

static void start_far(net_line *x, sm_role role)
{
    sm2_far_sink fs;
    fs.connected = NULL;
    fs.data = far_data;
    fs.lost = far_lost;
    fs.ctx = x;
    sm2_far_init(&x->fm, role, x->tag, &fs);
    x->far_on = 1;
}

/* ---- the connection ---- */

static void conn_connected(void *ctx)
{
    net_line *x = (net_line *)ctx;
    LOGI(x->tag, "%s answered", sm2_conn_peer(x->conn));
    start_far(x, SM_ANSWER);
    x->ev_answered = 1;
}

static void conn_failed(void *ctx, int refused, const char *why)
{
    net_line *x = (net_line *)ctx;
    (void)why;
    if (refused) x->ev_busy = 1;
    else x->ev_dropped = 1;
}

static void conn_data(void *ctx, const unsigned char *d, int n)
{
    net_line *x = (net_line *)ctx;
    int took;
    if (!x->far_on) return;            /* a caller typing while it rings */
    took = sm2_far_write(&x->fm, d, n);
    if (took < n) LOGW(x->tag, "far modem queue full; data lost");
    if (sm2_far_room(&x->fm) < 4096 && !x->paused) {
        x->paused = 1;
        sm2_conn_pause(x->conn, 1);
    }
}

static void conn_closed(void *ctx)
{
    net_line *x = (net_line *)ctx;
    LOGI(x->tag, "%s hung up", sm2_conn_peer(x->conn));
    x->conn_gone = 1;
}

static void set_sink(net_line *x)
{
    sm2_conn_sink cs;
    cs.connected = conn_connected;
    cs.failed = conn_failed;
    cs.data = conn_data;
    cs.closed = conn_closed;
    cs.ctx = x;
    sm2_conn_set_sink(x->conn, &cs);
}

/* ---- the line ---- */

static void net_audio(sm2_line *l, const float *from_port, float *to_port, int n)
{
    net_line *x = (net_line *)l;

    if (x->ev_busy) { x->ev_busy = 0; l->sink.busy(l->sink.ctx); return; }
    if (!x->far_on) {
        memset(to_port, 0, (size_t)n * sizeof *to_port);
        if (x->ev_dropped) { x->ev_dropped = 0; l->sink.dropped(l->sink.ctx); }
        return;
    }
    if (x->ev_answered) { x->ev_answered = 0; l->sink.answered(l->sink.ctx); }
    sm2_far_audio(&x->fm, from_port, to_port, n);
    if (x->paused && x->conn && sm2_far_room(&x->fm) > SM2_FAR_QCAP / 2) {
        x->paused = 0;
        sm2_conn_pause(x->conn, 0);
    }
    if (x->conn_gone && (sm2_far_drained(&x->fm) || ++x->drain > DRAIN_BLOCKS)) x->ev_dropped = 1;
    if (x->ev_dropped) { x->ev_dropped = 0; l->sink.dropped(l->sink.ctx); }
}

static void net_free(sm2_line *l)
{
    net_line *x = (net_line *)l;
    if (x->conn) sm2_conn_close_after_flush(x->conn);
    if (x->far_on) sm2_far_done(&x->fm);
    free(x);
}

static const sm2_line_ops OPS = { net_audio, net_free };

static net_line *alloc(sm2_loop *loop, const char *tag, const sm2_line_sink *sink)
{
    net_line *x = (net_line *)calloc(1, sizeof *x);
    if (!x) abort();
    x->base.ops = &OPS;
    x->base.sink = *sink;
    x->loop = loop;
    snprintf(x->tag, sizeof x->tag, "%s", tag);
    return x;
}

sm2_line *sm2_line_net_dial(sm2_loop *loop, const char *tag, const char *host, int port,
                            int telnet, const sm2_line_sink *sink, char *err, int errlen)
{
    net_line *x = alloc(loop, tag, sink);
    sm2_conn_sink cs;
    memset(&cs, 0, sizeof cs);
    x->conn = sm2_conn_connect(loop, host, port, telnet ? SM2_CONN_TELNET_CLIENT : SM2_CONN_RAW,
                               &cs, err, errlen);
    if (!x->conn) { free(x); return NULL; }
    set_sink(x);
    return &x->base;
}

sm2_line *sm2_line_net_answer(sm2_loop *loop, const char *tag, struct sm2_conn *conn,
                              const sm2_line_sink *sink)
{
    net_line *x = alloc(loop, tag, sink);
    x->conn = conn;
    set_sink(x);
    start_far(x, SM_ORIGINATE);
    return &x->base;
}
