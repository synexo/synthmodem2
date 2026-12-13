/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A modem port (see port.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "conn.h"
#include "line.h"
#include "log.h"
#include "net.h"
#include "port.h"

#define RING_MS 6000

struct sm2_port {
    char name[64];
    sm2_loop *loop;
    const sm2_phonebook *pb;
    sm_hayes *h;
    sm2_dte_out dte;
    int ticker;
    char init[256];
    /* settings */
    int bypass, listen_raw, rings_max;
    long speed;
    char term[32];
    /* the call */
    sm2_line *line;          /* an audio call */
    sm2_conn *conn;          /* a bypass (data) call */
    int drop_pending;        /* the line went away during an audio step */
    int busy_pending;
    int fail_pending;        /* a dial that could not start: NO CARRIER on the next tick */
    int data_up_pending;     /* an answered bypass call: CONNECT on the next tick */
    int conn_paused;
    /* incoming */
    sm2_sock lsock;
    sm2_conn *caller;        /* ringing */
    int rings;
    long long next_ring;
    int quit_when_idle;
};

/* ---- the audio line's reports ---- */

static void line_answered(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    LOGD(p->name, "line answered");
    sm_hayes_line_up(p->h);
}

/* acted on after the audio step, outside the line's own code */
static void line_busy(void *ctx) { ((sm2_port *)ctx)->busy_pending = 1; }
static void line_dropped(void *ctx) { ((sm2_port *)ctx)->drop_pending = 1; }

static sm2_line_sink line_sink(sm2_port *p)
{
    sm2_line_sink s;
    s.answered = line_answered;
    s.busy = line_busy;
    s.dropped = line_dropped;
    s.ctx = p;
    return s;
}

static void close_call(sm2_port *p)
{
    if (p->line) { p->line->ops->free(p->line); p->line = NULL; }
    if (p->conn) { sm2_conn_close_after_flush(p->conn); p->conn = NULL; }
    p->conn_paused = 0;
}

/* ---- a bypass call's connection ---- */

static void dc_connected(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    LOGI(p->name, "%s answered", sm2_conn_peer(p->conn));
    sm_hayes_data_up(p->h, p->speed);
}

static void dc_failed(void *ctx, int refused, const char *why)
{
    sm2_port *p = (sm2_port *)ctx;
    (void)why;
    if (refused) sm_hayes_line_busy(p->h);
    else sm_hayes_line_dropped(p->h);
}

static void dc_data(void *ctx, const unsigned char *d, int n)
{
    sm2_port *p = (sm2_port *)ctx;
    sm_hayes_from_line(p->h, d, (sm_i32)n);
}

static void dc_closed(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    LOGI(p->name, "%s hung up", sm2_conn_peer(p->conn));
    sm_hayes_line_dropped(p->h);
}

static sm2_conn_sink data_sink(sm2_port *p)
{
    sm2_conn_sink s;
    s.connected = dc_connected;
    s.failed = dc_failed;
    s.data = dc_data;
    s.closed = dc_closed;
    s.ctx = p;
    return s;
}

/* ---- incoming callers ---- */

static void caller_data(void *ctx, const unsigned char *d, int n)
{
    (void)ctx; (void)d; (void)n;       /* typing at a ringing line goes nowhere */
}

static void drop_caller(sm2_port *p)
{
    if (!p->caller) return;
    sm2_conn_free(p->caller);
    p->caller = NULL;
    sm_hayes_line_dropped(p->h);       /* the ring count starts again */
}

static void caller_closed(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    LOGI(p->name, "caller %s hung up before the answer", sm2_conn_peer(p->caller));
    drop_caller(p);
}

static void on_accept(void *ctx, sm2_sock l)
{
    sm2_port *p = (sm2_port *)ctx;
    char peer[80];
    sm2_conn_sink cs;
    sm2_conn *c;
    sm2_sock s = sm2_tcp_accept(l, peer, sizeof peer);
    if (s == SM2_BAD_SOCK) return;

    memset(&cs, 0, sizeof cs);
    c = sm2_conn_adopt(p->loop, s, p->listen_raw ? SM2_CONN_RAW : SM2_CONN_TELNET_SERVER, peer, &cs);
    if (p->caller || sm_hayes_offhook(p->h)) {
        LOGI(p->name, "caller %s: busy", peer);
        sm2_conn_send_text(c, "BUSY\r\n");
        sm2_conn_close_after_flush(c);
        return;
    }
    LOGI(p->name, "caller %s: ringing", peer);
    cs.data = caller_data;
    cs.closed = caller_closed;
    cs.ctx = p;
    sm2_conn_set_sink(c, &cs);
    p->caller = c;
    p->rings = 1;
    p->next_ring = sm2_loop_now(p->loop) + RING_MS;
    sm_hayes_ring(p->h);               /* S0 may answer it here */
}

/* ---- the sm_hayes_io callbacks ---- */

static int on_dial(void *ctx, const char *number)
{
    sm2_port *p = (sm2_port *)ctx;
    sm2_target t;
    sm2_line_sink sink = line_sink(p);
    char err[200], desc[300];
    int telnet;

    if (sm2_phonebook_lookup(p->pb, number, &t, err, sizeof err)) {
        LOGI(p->name, "dial %s: %s", number, err);
        return SM_LINE_FAIL;
    }
    sm2_target_format(&t, desc, sizeof desc);
    LOGI(p->name, "dial %s -> %s%s", number, desc,
         p->bypass && (t.kind == SM2_T_TELNET || t.kind == SM2_T_TCP) ? " (bypass)" : "");

    switch (t.kind) {
    case SM2_T_ECHO:
        p->line = sm2_line_echo_new(&sink);
        return SM_LINE_RINGING;          /* it answers on its first audio block */
    case SM2_T_TELNET:
    case SM2_T_TCP:
        telnet = t.kind == SM2_T_TELNET;
        if (p->bypass) {
            sm2_conn_sink cs = data_sink(p);
            p->conn = sm2_conn_connect(p->loop, t.host, t.port,
                                       telnet ? SM2_CONN_TELNET_CLIENT : SM2_CONN_RAW, &cs, err, sizeof err);
            if (p->conn) sm2_conn_set_term(p->conn, p->term);
        } else {
            p->line = sm2_line_net_dial(p->loop, p->name, t.host, t.port, telnet, &sink, err, sizeof err);
        }
        if (!p->line && !p->conn) {
            LOGI(p->name, "dial %s: %s", number, err);
            p->fail_pending = 1;
        }
        return SM_LINE_RINGING;
    default:
        LOGW(p->name, "%s lines are not built yet", sm2_target_kind_name(t.kind));
        return SM_LINE_FAIL;
    }
}

static int on_answer(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    sm2_line_sink sink = line_sink(p);
    sm2_conn *c = p->caller;

    if (!c) return 0;                  /* nobody is calling */
    p->caller = NULL;
    LOGI(p->name, "answering %s", sm2_conn_peer(c));
    if (p->bypass) {
        sm2_conn_sink cs = data_sink(p);
        p->conn = c;
        sm2_conn_set_sink(c, &cs);
        p->data_up_pending = 1;
        return SM_LINE_DATA;
    }
    p->line = sm2_line_net_answer(p->loop, p->name, c, &sink);
    return 1;
}

static void on_hangup(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    LOGD(p->name, "on hook");
    close_call(p);
    p->drop_pending = p->busy_pending = p->fail_pending = p->data_up_pending = 0;
}

static void to_dte(void *ctx, const sm_u8 *data, sm_i32 n)
{
    sm2_port *p = (sm2_port *)ctx;
    if (p->dte.write) p->dte.write(p->dte.ctx, data, (int)n);
}

static sm_i32 to_line(void *ctx, const sm_u8 *data, sm_i32 n)
{
    sm2_port *p = (sm2_port *)ctx;
    return p->conn ? (sm_i32)sm2_conn_write(p->conn, data, (int)n) : n;
}

static void on_event(void *ctx, const sm_modem_event *e)
{
    sm2_port *p = (sm2_port *)ctx;
    if (e->type == SM_EVT_CONNECTED)
        LOGI(p->name, "connected: %ld %s %s%s%s", (long)e->info->bps, sm_protocol_name(e->info->protocol),
             e->info->error_control, e->info->compression ? "/" : "",
             e->info->compression ? e->info->compression : "");
    else if (e->type == SM_EVT_FAILED || e->type == SM_EVT_CARRIER_LOST)
        LOGI(p->name, "call ended: %s", e->reason ? e->reason : "");
}

/* ---- the 20 ms clock ---- */

static void tick(void *ctx, long long now)
{
    sm2_port *p = (sm2_port *)ctx;
    float out[SM_BLOCK], in[SM_BLOCK];

    if (p->fail_pending) { p->fail_pending = 0; sm_hayes_line_dropped(p->h); }
    if (p->data_up_pending) { p->data_up_pending = 0; sm_hayes_data_up(p->h, p->speed); }

    if (!sm_hayes_offhook(p->h)) {
        if (p->caller && now >= p->next_ring) {
            if (p->rings >= p->rings_max) {
                LOGI(p->name, "caller %s: no answer", sm2_conn_peer(p->caller));
                sm2_conn_send_text(p->caller, "NO ANSWER\r\n");
                sm2_conn_close_after_flush(p->caller);
                p->caller = NULL;
                sm_hayes_line_dropped(p->h);
            } else {
                p->rings++;
                p->next_ring = now + RING_MS;
                sm_hayes_ring(p->h);
            }
        }
        sm_hayes_tick(p->h, 20);
        if (p->quit_when_idle && !sm_hayes_offhook(p->h) && !p->caller) sm2_loop_stop(p->loop);
        return;
    }

    if (p->conn) {                      /* a bypass call: no audio */
        int room = p->dte.room ? p->dte.room(p->dte.ctx) : 1 << 20;
        int pause = room < 4096;
        if (pause != p->conn_paused) { p->conn_paused = pause; sm2_conn_pause(p->conn, pause); }
        sm_hayes_tick(p->h, 20);
        return;
    }

    sm_hayes_tx(p->h, out, SM_BLOCK);
    if (p->line) p->line->ops->audio(p->line, out, in, SM_BLOCK);
    else memset(in, 0, sizeof in);
    sm_hayes_rx(p->h, in, SM_BLOCK);

    if (p->busy_pending) {
        p->busy_pending = 0;
        sm_hayes_line_busy(p->h);
    }
    if (p->drop_pending) {
        p->drop_pending = 0;
        sm_hayes_line_dropped(p->h);
    }
}

/* ---- public ---- */

static int yes(const char *v) { return sm2_strcaseeq(v, "yes") || sm2_strcaseeq(v, "on") || sm2_strcaseeq(v, "true") || !strcmp(v, "1"); }
static int no(const char *v) { return sm2_strcaseeq(v, "no") || sm2_strcaseeq(v, "off") || sm2_strcaseeq(v, "false") || !strcmp(v, "0"); }

sm2_port *sm2_port_new(sm2_loop *loop, const char *name, const sm2_phonebook *pb,
                       const sm2_cfg *cfg, const char *section, char *err, int errlen)
{
    static const sm_hayes_io IO = { on_dial, on_answer, on_hangup, to_dte, on_event, to_line };
    sm2_port *p = (sm2_port *)calloc(1, sizeof *p);
    const char *v;
    int bad = 0;
    if (!p) abort();
    snprintf(p->name, sizeof p->name, "%s", name);
    p->loop = loop;
    p->pb = pb;
    p->lsock = SM2_BAD_SOCK;
    p->speed = 38400;
    p->rings_max = 10;
    snprintf(p->term, sizeof p->term, "ANSI");

    if (cfg && section) {
        v = sm2_cfg_get(cfg, section, "init", "");
        snprintf(p->init, sizeof p->init, "%s", v);
        v = sm2_cfg_get(cfg, section, "bypass", "no");
        if (yes(v)) p->bypass = 1;
        else if (!no(v)) { snprintf(err, (size_t)errlen, "[%s] bypass: use yes or no", section); goto fail; }
        p->speed = sm2_cfg_get_int(cfg, section, "speed", 38400, &bad);
        if (bad || p->speed < 0) { snprintf(err, (size_t)errlen, "[%s] speed: not a rate", section); goto fail; }
        p->rings_max = (int)sm2_cfg_get_int(cfg, section, "rings", 10, &bad);
        if (bad || p->rings_max < 1) { snprintf(err, (size_t)errlen, "[%s] rings: a number from 1", section); goto fail; }
        snprintf(p->term, sizeof p->term, "%s", sm2_cfg_get(cfg, section, "term", "ANSI"));
        v = sm2_cfg_get(cfg, section, "listen_mode", "telnet");
        if (sm2_strcaseeq(v, "raw")) p->listen_raw = 1;
        else if (!sm2_strcaseeq(v, "telnet")) { snprintf(err, (size_t)errlen, "[%s] listen_mode: use telnet or raw", section); goto fail; }
        v = sm2_cfg_get(cfg, section, "listen", "");
        if (v[0]) {
            char host[256], why[200];
            int port;
            if (sm2_parse_hostport(v, host, sizeof host, &port)) {
                snprintf(err, (size_t)errlen, "[%s] listen = %s: use [host:]port", section, v);
                goto fail;
            }
            p->lsock = sm2_tcp_listen(host, port, why, sizeof why);
            if (p->lsock == SM2_BAD_SOCK) {
                snprintf(err, (size_t)errlen, "[%s] listen = %s: %s", section, v, why);
                goto fail;
            }
            LOGI(p->name, "callers ring this port on %s port %d", host[0] ? host : "every address",
                 sm2_sock_local_port(p->lsock));
        }
    }
    p->h = sm_hayes_new(&IO, p);
    p->ticker = sm2_loop_add_ticker(loop, 20, tick, p);
    if (p->lsock != SM2_BAD_SOCK) sm2_loop_watch(loop, p->lsock, on_accept, p);
    return p;
fail:
    free(p);
    return NULL;
}

void sm2_port_free(sm2_port *p)
{
    if (!p) return;
    sm2_loop_remove_ticker(p->loop, p->ticker);
    if (p->lsock != SM2_BAD_SOCK) { sm2_loop_unwatch(p->loop, p->lsock); sm2_sock_close(p->lsock); }
    if (p->caller) sm2_conn_free(p->caller);
    close_call(p);
    sm_hayes_free(p->h);
    free(p);
}

const char *sm2_port_name(const sm2_port *p) { return p->name; }

void sm2_port_set_dte(sm2_port *p, const sm2_dte_out *out) { p->dte = *out; }

void sm2_port_init(sm2_port *p)
{
    if (p->init[0]) {
        char cmd[264];
        int n = snprintf(cmd, sizeof cmd, "%s%s\r",
                         (p->init[0] == 'A' || p->init[0] == 'a') && (p->init[1] == 'T' || p->init[1] == 't') ? "" : "AT",
                         p->init);
        LOGD(p->name, "init: %s", p->init);
        sm_hayes_from_dte(p->h, (const sm_u8 *)cmd, (sm_i32)n);
    }
}

void sm2_port_from_dte(sm2_port *p, const unsigned char *data, int n)
{
    sm_hayes_from_dte(p->h, data, (sm_i32)n);
}

void sm2_port_dtr(sm2_port *p, int on) { sm_hayes_dtr(p->h, on); }
int  sm2_port_dcd(const sm2_port *p) { return sm_hayes_dcd(p->h); }
int  sm2_port_ri(const sm2_port *p) { return sm_hayes_ri(p->h); }
int  sm2_port_offhook(const sm2_port *p) { return sm_hayes_offhook(p->h); }
int  sm2_port_online(const sm2_port *p) { return sm_hayes_online(p->h); }
int  sm2_port_listen_port(const sm2_port *p) { return p->lsock == SM2_BAD_SOCK ? -1 : sm2_sock_local_port(p->lsock); }
void sm2_port_quit_when_idle(sm2_port *p) { p->quit_when_idle = 1; }
