/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The echo line (see line.h): an answering sm_modem on the far end of the
 * call that writes every byte it receives straight back.  It makes the whole
 * audio path testable with nothing outside the process.
 */
#include <stdlib.h>
#include <string.h>
#include "line.h"
#include "log.h"

typedef struct {
    sm2_line base;
    sm_modem *m;
    int answered, dead;
} echo_line;

static void on_event(void *ctx, const sm_modem_event *e)
{
    echo_line *x = (echo_line *)ctx;
    switch (e->type) {
    case SM_EVT_CONNECTED:
        LOGI("echo", "far end connected: %ld %s", (long)e->info->bps, sm_protocol_name(e->info->protocol));
        break;
    case SM_EVT_DATA:
        sm_modem_write(x->m, e->data, e->len);
        break;
    case SM_EVT_FAILED:
    case SM_EVT_CARRIER_LOST:
    case SM_EVT_SILENCE_HANGUP:
        LOGI("echo", "far end hangs up: %s", e->reason ? e->reason : "silence");
        x->dead = 1;
        break;
    default:
        break;
    }
}

static void echo_audio(sm2_line *l, const float *from_port, float *to_port, int n)
{
    echo_line *x = (echo_line *)l;
    if (x->dead) { memset(to_port, 0, (size_t)n * sizeof *to_port); return; }
    sm_modem_tx(x->m, to_port, n);
    sm_modem_rx(x->m, from_port, n);
    if (!x->answered) { x->answered = 1; l->sink.answered(l->sink.ctx); }
    if (x->dead) l->sink.dropped(l->sink.ctx);
}

static void echo_free(sm2_line *l)
{
    echo_line *x = (echo_line *)l;
    sm_modem_free(x->m);
    free(x);
}

static const sm2_line_ops OPS = { echo_audio, echo_free };

sm2_line *sm2_line_echo_new(const sm2_line_sink *sink)
{
    static const sm_protocol ALL[] = { SM_V90, SM_V34, SM_V32BIS, SM_V32, SM_V22BIS, SM_V22, SM_V21, SM_BELL103, SM_V23 };
    echo_line *x = (echo_line *)calloc(1, sizeof *x);
    sm_config cfg;
    int i, n = 0;
    sm_protocol list[sizeof ALL / sizeof ALL[0]];
    if (!x) abort();
    for (i = 0; i < (int)(sizeof ALL / sizeof ALL[0]); i++)
        if (sm_protocol_available(ALL[i])) list[n++] = ALL[i];
    sm_config_default(&cfg, SM_V34);
    sm_config_set_list(&cfg, list, n);   /* answer whatever the caller offers */
    x->base.ops = &OPS;
    x->base.sink = *sink;
    x->m = sm_modem_new(SM_ANSWER, &cfg, on_event, x);
    sm_modem_start(x->m, 0);
    return &x->base;
}
