/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The far-end modem (see far.h).
 */
#include <string.h>
#include "far.h"
#include "log.h"

static void on_event(void *ctx, const sm_modem_event *e)
{
    sm2_far *f = (sm2_far *)ctx;
    switch (e->type) {
    case SM_EVT_CONNECTED:
        f->up = 1;
        LOGI(f->tag, "far end connected: %ld %s %s%s%s", (long)e->info->bps,
             sm_protocol_name(e->info->protocol), e->info->error_control,
             e->info->compression ? "/" : "", e->info->compression ? e->info->compression : "");
        if (f->sink.connected) f->sink.connected(f->sink.ctx, (long)e->info->bps);
        break;
    case SM_EVT_DATA:
        if (f->sink.data) f->sink.data(f->sink.ctx, e->data, (int)e->len);
        break;
    case SM_EVT_FAILED:
    case SM_EVT_CARRIER_LOST:
    case SM_EVT_SILENCE_HANGUP:
        if (!f->gone) {
            f->gone = 1;
            LOGI(f->tag, "far end: %s", e->reason ? e->reason : "silence");
            if (f->sink.lost) f->sink.lost(f->sink.ctx, e->reason ? e->reason : "silence");
        }
        break;
    default:
        break;
    }
}

void sm2_far_init(sm2_far *f, sm_role role, int analog, const char *tag, const sm2_far_sink *sink)
{
    static const sm_protocol ALL[] = { SM_V90, SM_V34, SM_V32BIS, SM_V32, SM_V22BIS, SM_V22, SM_V21, SM_BELL103, SM_V23 };
    sm_protocol list[sizeof ALL / sizeof ALL[0]];
    sm_config cfg;
    int i, n = 0;

    memset(f, 0, sizeof *f);
    f->tag = tag;
    if (sink) f->sink = *sink;
    for (i = 0; i < (int)(sizeof ALL / sizeof ALL[0]); i++)
        if (sm_protocol_available(ALL[i]) && !(analog && ALL[i] == SM_V90)) list[n++] = ALL[i];
    sm_config_default(&cfg, SM_V34);
    sm_config_set_list(&cfg, list, n);     /* meet whatever the port's modem asks for */
    f->m = sm_modem_new(role, &cfg, on_event, f);
    sm_modem_start(f->m, 0);
}

void sm2_far_done(sm2_far *f)
{
    if (f->m) sm_modem_free(f->m);
    f->m = NULL;
}

static void feed(sm2_far *f)
{
    sm_i32 bps, lim, room;
    if (!f->up || f->gone || !f->ql) return;
    /* a quarter second ahead of the carrier, so the service's flow control holds */
    bps = sm_modem_bps(f->m);
    lim = bps / 32 > 64 ? bps / 32 : 64;
    room = lim - sm_modem_tx_pending(f->m);
    while (room > 0 && f->ql) {
        int chunk = f->ql < SM2_FAR_QCAP - f->qh ? f->ql : SM2_FAR_QCAP - f->qh;
        sm_i32 took;
        if (chunk > room) chunk = (int)room;
        took = sm_modem_write(f->m, f->q + f->qh, chunk);
        if (took <= 0) break;
        f->qh = (f->qh + (int)took) % SM2_FAR_QCAP;
        f->ql -= (int)took;
        room -= took;
    }
}

void sm2_far_audio_tx(sm2_far *f, float *out, int n)
{
    feed(f);
    sm_modem_tx(f->m, out, n);
}

void sm2_far_audio_rx(sm2_far *f, const float *in, int n)
{
    sm_modem_rx(f->m, in, n);
}

int sm2_far_write(sm2_far *f, const unsigned char *d, int n)
{
    int i;
    for (i = 0; i < n && f->ql < SM2_FAR_QCAP; i++) {
        f->q[(f->qh + f->ql) % SM2_FAR_QCAP] = d[i];
        f->ql++;
    }
    return i;
}

int sm2_far_room(const sm2_far *f) { return SM2_FAR_QCAP - f->ql; }

int sm2_far_drained(const sm2_far *f) { return !f->ql && (!f->up || f->gone || !sm_modem_tx_pending(f->m)); }
