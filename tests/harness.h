/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Driving a modem port from a test: a DTE that captures what the modem says,
 * and helpers that run the loop until some text appears or time has passed.
 */
#ifndef SM2_HARNESS_H
#define SM2_HARNESS_H

#include <stdio.h>
#include <string.h>
#include "loop.h"
#include "port.h"

typedef struct {
    sm2_loop *loop;
    sm2_port *port;
    char seen[16384];
    int nseen;
    const char *want;
    int (*cond)(void *ctx);   /* or stop when this says so */
    void *cond_ctx;
    long long deadline;
    int found;
} harness;

static inline void h_capture(void *ctx, const unsigned char *d, int n)
{
    harness *h = (harness *)ctx;
    int room = (int)sizeof h->seen - 1 - h->nseen;
    if (n > room) n = room;
    memcpy(h->seen + h->nseen, d, (size_t)n);
    h->nseen += n;
    h->seen[h->nseen] = 0;
}

static inline void h_attach(harness *h, sm2_loop *loop, sm2_port *port)
{
    sm2_dte_out out;
    h->loop = loop;
    h->port = port;
    out.write = h_capture;
    out.room = NULL;
    out.ctx = h;
    sm2_port_set_dte(port, &out);
}

static inline void h_watch(void *ctx, long long now)
{
    harness *h = (harness *)ctx;
    if ((h->want && strstr(h->seen, h->want)) || (h->cond && h->cond(h->cond_ctx))) {
        h->found = 1;
        sm2_loop_stop(h->loop);
    } else if (now >= h->deadline) sm2_loop_stop(h->loop);
}

static inline int h_run(harness *h, int ms)
{
    int id;
    h->found = 0;
    h->deadline = sm2_loop_now(h->loop) + ms;
    id = sm2_loop_add_ticker(h->loop, 20, h_watch, h);
    sm2_loop_run(h->loop);
    sm2_loop_remove_ticker(h->loop, id);
    return h->found;
}

static inline void h_clear(harness *h) { h->nseen = 0; h->seen[0] = 0; }

/* Type at the modem, then run line time until `want` appears (or `secs` pass). */
static inline int run_until(harness *h, const char *typed, const char *want, int secs)
{
    h_clear(h);
    h->want = want;
    h->cond = NULL;
    if (typed) sm2_port_from_dte(h->port, (const unsigned char *)typed, (int)strlen(typed));
    if (h_run(h, secs * 1000)) return 1;
    fprintf(stderr, "wanted \"%s\", saw:\n%s\n", want, h->seen);
    return 0;
}

/* Run until cond(ctx) is true, keeping what the DTE has seen. */
static inline int run_cond(harness *h, int (*cond)(void *), void *ctx, int secs)
{
    h->want = NULL;
    h->cond = cond;
    h->cond_ctx = ctx;
    return h_run(h, secs * 1000);
}

/* Let line time pass with nothing typed (for the escape's guard times). */
static inline void wait_ms(harness *h, int ms)
{
    h->want = "\x01never";
    h->cond = NULL;
    h_run(h, ms);
}

#endif
