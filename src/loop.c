/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The main loop (see loop.h).
 */
#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#  include <poll.h>
#endif
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include "loop.h"
#include "log.h"

#define MAX_WATCH  64
#define MAX_TICK   64
/* A real-time ticker this far behind (a stalled machine, a debugger) skips
 * ahead rather than firing a burst to catch up. */
#define MAX_LAG_MS 1000

typedef struct { sm2_sock s; sm2_io_fn fn; void *ctx; int used; } watch;
typedef struct { int id, period; long long next; sm2_tick_fn fn; void *ctx; } ticker;

struct sm2_loop {
    int virt;
    long long now;                   /* virtual clock, or the last real reading */
    watch w[MAX_WATCH];
    ticker t[MAX_TICK];
    int next_id;
    volatile sig_atomic_t stop;
};

sm2_loop *sm2_loop_new(int virtual_time)
{
    sm2_loop *l = (sm2_loop *)calloc(1, sizeof *l);
    if (!l) return NULL;
    l->virt = virtual_time;
    l->now = virtual_time ? 0 : sm2_now_ms();
    l->next_id = 1;
    return l;
}

void sm2_loop_free(sm2_loop *l) { free(l); }

int sm2_loop_watch(sm2_loop *l, sm2_sock s, sm2_io_fn fn, void *ctx)
{
    int i;
    for (i = 0; i < MAX_WATCH; i++)
        if (!l->w[i].used) {
            l->w[i].s = s; l->w[i].fn = fn; l->w[i].ctx = ctx; l->w[i].used = 1;
            return 0;
        }
    LOGE("loop", "too many watched sockets");
    return -1;
}

void sm2_loop_unwatch(sm2_loop *l, sm2_sock s)
{
    int i;
    for (i = 0; i < MAX_WATCH; i++)
        if (l->w[i].used && l->w[i].s == s) l->w[i].used = 0;
}

long long sm2_loop_now(const sm2_loop *l) { return l->virt ? l->now : sm2_now_ms(); }

int sm2_loop_add_ticker(sm2_loop *l, int period_ms, sm2_tick_fn fn, void *ctx)
{
    int i;
    for (i = 0; i < MAX_TICK; i++)
        if (!l->t[i].id) {
            l->t[i].id = l->next_id++;
            l->t[i].period = period_ms > 0 ? period_ms : 1;
            l->t[i].next = sm2_loop_now(l) + l->t[i].period;
            l->t[i].fn = fn;
            l->t[i].ctx = ctx;
            return l->t[i].id;
        }
    LOGE("loop", "too many tickers");
    return 0;
}

void sm2_loop_remove_ticker(sm2_loop *l, int id)
{
    int i;
    if (id <= 0) return;
    for (i = 0; i < MAX_TICK; i++)
        if (l->t[i].id == id) l->t[i].id = 0;
}

void sm2_loop_stop(sm2_loop *l) { l->stop = 1; }

static long long next_deadline(const sm2_loop *l, int *any)
{
    long long d = 0;
    int i;
    *any = 0;
    for (i = 0; i < MAX_TICK; i++)
        if (l->t[i].id && (!*any || l->t[i].next < d)) { d = l->t[i].next; *any = 1; }
    return d;
}

static void run_tickers(sm2_loop *l, long long now)
{
    int i;
    for (i = 0; i < MAX_TICK && !l->stop; i++) {
        ticker *t = &l->t[i];
        int id = t->id;
        while (id && t->id == id && t->next <= now && !l->stop) {
            if (!l->virt && now - t->next > MAX_LAG_MS) t->next = now;
            t->next += t->period;
            t->fn(t->ctx, l->virt ? t->next - t->period : now);
        }
    }
}

#ifdef _WIN32
typedef WSAPOLLFD pollfd_t;
#  define do_poll(p, n, ms) WSAPoll((p), (ULONG)(n), (ms))
#else
typedef struct pollfd pollfd_t;
#  define do_poll(p, n, ms) poll((p), (nfds_t)(n), (ms))
#endif

void sm2_loop_run(sm2_loop *l)
{
    pollfd_t p[MAX_WATCH];
    int map[MAX_WATCH];

    l->stop = 0;
    while (!l->stop) {
        int i, n = 0, any, timeout, r;
        long long now = sm2_loop_now(l), dl = next_deadline(l, &any);

        for (i = 0; i < MAX_WATCH; i++)
            if (l->w[i].used) {
                p[n].fd = l->w[i].s;
                p[n].events = POLLIN;
                p[n].revents = 0;
                map[n++] = i;
            }

        if (l->virt) timeout = 0;
        else if (!any) timeout = 1000;
        else timeout = dl > now ? (int)(dl - now) : 0;

        if (n) r = do_poll(p, n, timeout);
        else { if (timeout) sm2_sleep_ms(timeout); r = 0; }

        if (r > 0)
            for (i = 0; i < n && !l->stop; i++) {
                watch *w = &l->w[map[i]];
                if ((p[i].revents & (POLLIN | POLLHUP | POLLERR)) && w->used && w->s == p[i].fd)
                    w->fn(w->ctx, w->s);
            }

        if (l->virt) {
            if (r > 0) continue;               /* drain input before time moves */
            if (!any) {                        /* nothing scheduled: wait for input */
                if (!n) break;
                do_poll(p, n, 1000);
                continue;
            }
            l->now = dl;
        }
        run_tickers(l, sm2_loop_now(l));
    }
}
