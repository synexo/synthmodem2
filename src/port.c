/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A modem port (see port.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "line.h"
#include "log.h"
#include "port.h"

struct sm2_port {
    char name[64];
    sm2_loop *loop;
    const sm2_phonebook *pb;
    sm_hayes *h;
    sm2_dte_out dte;
    sm2_line *line;
    int ticker;
    int drop_pending;      /* the line went away during an audio step */
    int quit_when_idle;
    char init[256];
};

/* ---- the line's reports ---- */

static void line_answered(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    LOGD(p->name, "line answered");
    sm_hayes_line_up(p->h);
}

static void line_dropped(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    p->drop_pending = 1;     /* acted on after the audio step, outside the line's own code */
}

static void close_line(sm2_port *p)
{
    if (p->line) {
        p->line->ops->free(p->line);
        p->line = NULL;
    }
}

/* ---- the sm_hayes_io callbacks ---- */

static int on_dial(void *ctx, const char *number)
{
    sm2_port *p = (sm2_port *)ctx;
    sm2_target t;
    sm2_line_sink sink;
    char err[200], desc[300];

    if (sm2_phonebook_lookup(p->pb, number, &t, err, sizeof err)) {
        LOGI(p->name, "dial %s: %s", number, err);
        return SM_LINE_FAIL;
    }
    sm2_target_format(&t, desc, sizeof desc);
    LOGI(p->name, "dial %s -> %s", number, desc);

    sink.answered = line_answered;
    sink.dropped = line_dropped;
    sink.ctx = p;
    switch (t.kind) {
    case SM2_T_ECHO:
        p->line = sm2_line_echo_new(&sink);
        return SM_LINE_RINGING;          /* it answers on its first audio block */
    default:
        LOGW(p->name, "%s lines are not built yet", sm2_target_kind_name(t.kind));
        return SM_LINE_FAIL;
    }
}

static int on_answer(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    (void)p;
    return 0;                            /* no incoming calls until step 2 */
}

static void on_hangup(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    LOGD(p->name, "on hook");
    close_line(p);
    p->drop_pending = 0;
}

static void to_dte(void *ctx, const sm_u8 *data, sm_i32 n)
{
    sm2_port *p = (sm2_port *)ctx;
    if (p->dte.write) p->dte.write(p->dte.ctx, data, (int)n);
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
    (void)now;

    if (!sm_hayes_offhook(p->h)) {
        sm_hayes_tick(p->h, 20);
        if (p->quit_when_idle && !sm_hayes_offhook(p->h)) sm2_loop_stop(p->loop);
        return;
    }
    sm_hayes_tx(p->h, out, SM_BLOCK);
    if (p->line) p->line->ops->audio(p->line, out, in, SM_BLOCK);
    else memset(in, 0, sizeof in);
    sm_hayes_rx(p->h, in, SM_BLOCK);

    if (p->drop_pending) {
        p->drop_pending = 0;
        close_line(p);
        sm_hayes_line_dropped(p->h);
    }
}

/* ---- public ---- */

sm2_port *sm2_port_new(sm2_loop *loop, const char *name, const sm2_phonebook *pb,
                       const sm2_cfg *cfg, const char *section)
{
    static const sm_hayes_io IO = { on_dial, on_answer, on_hangup, to_dte, on_event };
    sm2_port *p = (sm2_port *)calloc(1, sizeof *p);
    if (!p) abort();
    snprintf(p->name, sizeof p->name, "%s", name);
    p->loop = loop;
    p->pb = pb;
    if (cfg && section)
        snprintf(p->init, sizeof p->init, "%s", sm2_cfg_get(cfg, section, "init", ""));
    p->h = sm_hayes_new(&IO, p);
    p->ticker = sm2_loop_add_ticker(loop, 20, tick, p);
    return p;
}

void sm2_port_free(sm2_port *p)
{
    if (!p) return;
    sm2_loop_remove_ticker(p->loop, p->ticker);
    close_line(p);
    sm_hayes_free(p->h);
    free(p);
}

const char *sm2_port_name(const sm2_port *p) { return p->name; }

void sm2_port_set_dte(sm2_port *p, const sm2_dte_out *out) { p->dte = *out; }

void sm2_port_init(sm2_port *p)
{
    if (p->init[0]) {
        char cmd[260];
        int n = snprintf(cmd, sizeof cmd, "%s\r", p->init);
        LOGD(p->name, "init: %s", p->init);
        sm_hayes_from_dte(p->h, (const sm_u8 *)cmd, (sm_i32)n);
    }
}

void sm2_port_from_dte(sm2_port *p, const unsigned char *data, int n)
{
    sm_hayes_from_dte(p->h, data, (sm_i32)n);
}

int  sm2_port_offhook(const sm2_port *p) { return sm_hayes_offhook(p->h); }
int  sm2_port_online(const sm2_port *p) { return sm_hayes_online(p->h); }
void sm2_port_quit_when_idle(sm2_port *p) { p->quit_when_idle = 1; }
