/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The echo line (see line.h): a far-end modem that answers and writes every
 * byte it receives straight back.  It makes the whole audio path testable
 * with nothing outside the process.
 */
#include <stdlib.h>
#include <string.h>
#include "far.h"
#include "line.h"
#include "log.h"

typedef struct {
    sm2_line base;
    sm2_far fm;
    int answered, dead;
} echo_line;

static void on_data(void *ctx, const unsigned char *d, int n)
{
    echo_line *x = (echo_line *)ctx;
    sm2_far_write(&x->fm, d, n);
}

static void on_lost(void *ctx, const char *why)
{
    echo_line *x = (echo_line *)ctx;
    (void)why;
    x->dead = 1;
}

static void echo_audio(sm2_line *l, const float *from_port, float *to_port, int n)
{
    echo_line *x = (echo_line *)l;
    if (x->dead) { memset(to_port, 0, (size_t)n * sizeof *to_port); return; }
    sm2_far_audio(&x->fm, from_port, to_port, n);
    if (!x->answered) { x->answered = 1; l->sink.answered(l->sink.ctx); }
    if (x->dead) l->sink.dropped(l->sink.ctx);
}

static void echo_free(sm2_line *l)
{
    echo_line *x = (echo_line *)l;
    sm2_far_done(&x->fm);
    free(x);
}

static const sm2_line_ops OPS = { echo_audio, echo_free };

sm2_line *sm2_line_echo_new(const sm2_line_sink *sink)
{
    echo_line *x = (echo_line *)calloc(1, sizeof *x);
    sm2_far_sink fs;
    if (!x) abort();
    x->base.ops = &OPS;
    x->base.sink = *sink;
    fs.connected = NULL;
    fs.data = on_data;
    fs.lost = on_lost;
    fs.ctx = x;
    sm2_far_init(&x->fm, SM_ANSWER, "echo", &fs);
    return &x->base;
}
