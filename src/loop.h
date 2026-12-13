/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The main loop: one thread waits on sockets and runs periodic tickers.
 * libsynthmodem is single-threaded, so every modem is driven from here.
 *
 * With virtual time the clock jumps straight to the next ticker instead of
 * sleeping, so a whole call runs as fast as the CPU allows.  Tests and
 * scripted runs use it; the modems cannot tell the difference, because they
 * count samples, not milliseconds.
 */
#ifndef SM2_LOOP_H
#define SM2_LOOP_H

#include "plat.h"

typedef struct sm2_loop sm2_loop;
typedef void (*sm2_io_fn)(void *ctx, sm2_sock s);
typedef void (*sm2_tick_fn)(void *ctx, long long now_ms);

sm2_loop *sm2_loop_new(int virtual_time);
void      sm2_loop_free(sm2_loop *l);

/* Call on_read whenever s is readable (or closed).  0 on success. */
int       sm2_loop_watch(sm2_loop *l, sm2_sock s, sm2_io_fn on_read, void *ctx);
void      sm2_loop_unwatch(sm2_loop *l, sm2_sock s);      /* both directions */
/* Call on_write whenever s is writable (or a connect finished); clear it once
 * there is nothing left to send, or a virtual-time loop never moves on. */
int       sm2_loop_watch_write(sm2_loop *l, sm2_sock s, sm2_io_fn on_write, void *ctx);
void      sm2_loop_unwatch_write(sm2_loop *l, sm2_sock s);
void      sm2_loop_unwatch_read(sm2_loop *l, sm2_sock s);   /* keeps a write watch */

/* While a hold is taken (a TCP connect in progress), virtual time stands
 * still and the loop waits for the network in real time, so a call does not
 * time out before the far end could possibly answer.  No effect in real time. */
void      sm2_loop_hold(sm2_loop *l, int delta);

/* Call fn every period_ms, first one period from now.  Returns an id (>0). */
int       sm2_loop_add_ticker(sm2_loop *l, int period_ms, sm2_tick_fn fn, void *ctx);
void      sm2_loop_remove_ticker(sm2_loop *l, int id);

long long sm2_loop_now(const sm2_loop *l);
void      sm2_loop_run(sm2_loop *l);     /* until sm2_loop_stop */
void      sm2_loop_stop(sm2_loop *l);    /* safe from callbacks and signal handlers */

#endif
