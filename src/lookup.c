/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Name lookups on a thread (see lookup.h).
 *
 * The thread owns a job (the name and its end of the pair) and frees it;
 * the loop owns the lookup (its end, the callback).  The only thing they
 * share is the socket pair, so either may go first.
 */
#include <stdlib.h>
#include <string.h>
#include "lookup.h"
#include "net.h"

#ifdef _WIN32
#  include <windows.h>
#  include <process.h>
#else
#  include <pthread.h>
#endif

typedef struct {
    char name[256];
    sm2_sock s;
} job;

struct sm2_lookup {
    sm2_loop *loop;
    sm2_sock s;
    sm2_lookup_fn fn;
    void *ctx;
};

static void run(job *j)
{
    unsigned char r[5];
    sm2_addr a;
    char err[200];
    memset(r, 0, sizeof r);
    if (sm2_resolve4(j->name, 0, &a, err, sizeof err) == 0) {
        r[0] = 1;
        r[1] = (unsigned char)(a.ip >> 24);
        r[2] = (unsigned char)(a.ip >> 16);
        r[3] = (unsigned char)(a.ip >> 8);
        r[4] = (unsigned char)a.ip;
    }
    sm2_sock_write(j->s, r, 5);       /* fails quietly if the lookup was cancelled */
    sm2_sock_close(j->s);
    free(j);
}

#ifdef _WIN32
static unsigned __stdcall thread_main(void *arg) { run((job *)arg); return 0; }
#else
static void *thread_main(void *arg) { run((job *)arg); return NULL; }
#endif

static void finish(sm2_lookup *k)
{
    sm2_loop_unwatch(k->loop, k->s);
    sm2_sock_close(k->s);
    sm2_loop_hold(k->loop, -1);
    free(k);
}

static void on_answer(void *ctx, sm2_sock s)
{
    sm2_lookup *k = (sm2_lookup *)ctx;
    unsigned char r[5];
    int n = sm2_sock_read(s, r, 5);
    sm2_lookup_fn fn = k->fn;
    void *fctx = k->ctx;
    if (n < 0 && sm2_sock_would_block()) return;
    finish(k);
    if (n == 5 && r[0]) fn(fctx, 1, (unsigned long)r[1] << 24 | (unsigned long)r[2] << 16 | (unsigned long)r[3] << 8 | r[4]);
    else fn(fctx, 0, 0);
}

sm2_lookup *sm2_lookup_start(sm2_loop *loop, const char *name, sm2_lookup_fn fn, void *ctx)
{
    sm2_sock sv[2];
    sm2_lookup *k;
    job *j;
    int started;

    if (sm2_socketpair(sv)) return NULL;
    k = (sm2_lookup *)calloc(1, sizeof *k);
    j = (job *)calloc(1, sizeof *j);
    if (!k || !j) abort();
    k->loop = loop;
    k->s = sv[0];
    k->fn = fn;
    k->ctx = ctx;
    j->s = sv[1];
    strncpy(j->name, name, sizeof j->name - 1);
    sm2_sock_nonblock(sv[0]);
#ifdef _WIN32
    {
        HANDLE h = (HANDLE)_beginthreadex(NULL, 0, thread_main, j, 0, NULL);
        started = h != 0;
        if (h) CloseHandle(h);
    }
#else
    {
        pthread_t t;
        pthread_attr_t at;
        pthread_attr_init(&at);
        pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
        started = pthread_create(&t, &at, thread_main, j) == 0;
        pthread_attr_destroy(&at);
    }
#endif
    if (!started) {
        sm2_sock_close(sv[0]);
        sm2_sock_close(sv[1]);
        free(j);
        free(k);
        return NULL;
    }
    sm2_loop_hold(loop, 1);
    sm2_loop_watch(loop, k->s, on_answer, k);
    return k;
}

void sm2_lookup_cancel(sm2_lookup *k)
{
    if (k) finish(k);
}
