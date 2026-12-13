/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The load benchmark (see bench.h).
 */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "bench.h"
#include "config.h"
#include "exchange.h"
#include "log.h"
#include "loop.h"
#include "phonebook.h"
#include "port.h"

#define MAX_CALLS 256
#define CONNECT_SECS 90           /* line time allowed for every call to come up */

typedef struct {
    sm2_port *port;
    char said[256];               /* the last of what the modem said, for CONNECT */
    int nsaid;
    int up, dropped;
    long long sent, got;          /* payload bytes, once up */
} bcall;

typedef struct {
    sm2_loop *loop;
    bcall *c;
    int n;
    int phase;                    /* 0 connecting, 1 timing */
    long long until;
    int all_up;
} bench;

static void dte_write(void *ctx, const unsigned char *d, int n)
{
    bcall *b = (bcall *)ctx;
    int i;
    if (b->up) { b->got += n; return; }
    for (i = 0; i < n; i++) {
        if (b->nsaid == (int)sizeof b->said - 1) {
            memmove(b->said, b->said + 128, (size_t)(b->nsaid - 128));
            b->nsaid -= 128;
        }
        b->said[b->nsaid++] = (char)d[i];
        b->said[b->nsaid] = 0;
    }
    if (strstr(b->said, "CONNECT")) b->up = 1;
    if (strstr(b->said, "NO CARRIER") || strstr(b->said, "BUSY")) b->dropped = 1;
}

static void tick(void *ctx, long long now)
{
    bench *k = (bench *)ctx;
    static const unsigned char FILL[64] = "The quick brown fox jumps over the lazy dog 0123456789 ABCDEFGH";
    int i, up = 0;
    for (i = 0; i < k->n; i++) {
        bcall *b = &k->c[i];
        if (b->dropped) { if (b->up) b->up = 0; continue; }
        if (!b->up) continue;
        up++;
        if (k->phase == 1) {
            /* keep about 512 bytes in flight: the line stays busy, nothing piles up */
            int room = sm2_port_dte_room(b->port);
            if (b->sent - b->got > 512) room = 0;
            if (room > (int)sizeof FILL) room = (int)sizeof FILL;
            if (room > 0) { sm2_port_from_dte(b->port, FILL, room); b->sent += room; }
        }
    }
    k->all_up = up == k->n;
    if (k->phase == 0 && (k->all_up || now >= k->until)) sm2_loop_stop(k->loop);
    if (k->phase == 1 && now >= k->until) sm2_loop_stop(k->loop);
}

int sm2_bench_parse(const char *s, sm2_bench_opts *o, char *err, int errlen)
{
    char buf[64], *p, *q;
    long v;
    o->calls = 8;
    snprintf(o->mod, sizeof o->mod, "V32B");
    o->secs = 20;
    if (!s || !*s) return 0;
    if (strlen(s) >= sizeof buf) { snprintf(err, (size_t)errlen, "--bench: too long"); return -1; }
    strcpy(buf, s);
    p = strchr(buf, ',');
    if (p) *p++ = 0;
    v = strtol(buf, &q, 10);
    if (q == buf || *q || v < 1 || v > MAX_CALLS) {
        snprintf(err, (size_t)errlen, "--bench: calls from 1 to %d", MAX_CALLS);
        return -1;
    }
    o->calls = (int)v;
    if (!p) return 0;
    q = strchr(p, ',');
    if (q) *q++ = 0;
    if (*p) {
        size_t i, n = strlen(p);
        if (n >= sizeof o->mod) { snprintf(err, (size_t)errlen, "--bench: modulation too long"); return -1; }
        for (i = 0; i < n; i++) {
            if (!isalnum((unsigned char)p[i])) { snprintf(err, (size_t)errlen, "--bench: a modulation like V22B, V32B or V34"); return -1; }
            o->mod[i] = (char)toupper((unsigned char)p[i]);
        }
        o->mod[n] = 0;
    }
    if (q) {
        char *e;
        v = strtol(q, &e, 10);
        if (e == q || *e || v < 1 || v > 3600) { snprintf(err, (size_t)errlen, "--bench: seconds from 1 to 3600"); return -1; }
        o->secs = (int)v;
    }
    return 0;
}

int sm2_bench_run(const sm2_bench_opts *o, FILE *out)
{
    sm2_cfg *cfg = sm2_cfg_new();
    sm2_phonebook *pb = NULL;
    sm2_exchange *x = NULL;
    bench k;
    char err[300], sec[32], v[32], init[48];
    int i, id, rc = 1, carried = 0;
    clock_t t0, t1;
    long long line0;
    double cpu, factor;

    memset(&k, 0, sizeof k);
    k.n = o->calls;
    k.c = (bcall *)calloc((size_t)k.n, sizeof *k.c);
    if (!k.c) abort();
    snprintf(v, sizeof v, "%d", k.n);
    sm2_cfg_set(cfg, "service echo", "nodes", v);
    sm2_cfg_set(cfg, "line", "tones", "no");
    snprintf(init, sizeof init, "+MS=%s", o->mod);
    for (i = 0; i < k.n; i++) {
        snprintf(sec, sizeof sec, "port b%d", i + 1);
        sm2_cfg_set(cfg, sec, "init", init);
    }
    pb = sm2_phonebook_new(cfg, err, sizeof err);
    k.loop = sm2_loop_new(1);
    if (pb) x = sm2_exchange_new(k.loop, pb, cfg, err, sizeof err);
    if (!x) { fprintf(out, "bench: %s\n", err); goto done; }
    for (i = 0; i < k.n; i++) {
        sm2_dte_out d;
        snprintf(sec, sizeof sec, "port b%d", i + 1);
        k.c[i].port = sm2_port_new(x, sec + 5, cfg, sec, err, sizeof err);
        if (!k.c[i].port) { fprintf(out, "bench: %s\n", err); goto done; }
        d.write = dte_write;
        d.room = NULL;
        d.ctx = &k.c[i];
        sm2_port_set_dte(k.c[i].port, &d);
        sm2_port_init(k.c[i].port);
        if (strstr(k.c[i].said, "ERROR")) {
            fprintf(out, "bench: the modem does not know +MS=%s\n", o->mod);
            goto done;
        }
    }

    fprintf(out, "%d call%s of %s to the echo service (two modems each), %d s of line time\n",
            k.n, k.n == 1 ? "" : "s", o->mod, o->secs);
    fflush(out);
    for (i = 0; i < k.n; i++) {
        k.c[i].nsaid = 0;
        k.c[i].said[0] = 0;
        sm2_port_from_dte(k.c[i].port, (const unsigned char *)"ATDTecho\r", 9);
    }

    /* every call up */
    id = sm2_loop_add_ticker(k.loop, 20, tick, &k);
    k.until = sm2_loop_now(k.loop) + CONNECT_SECS * 1000LL;
    t0 = clock();
    sm2_loop_run(k.loop);
    t1 = clock();
    if (!k.all_up) {
        int up = 0;
        for (i = 0; i < k.n; i++) up += k.c[i].up;
        fprintf(out, "bench: only %d of %d calls connected\n", up, k.n);
        sm2_loop_remove_ticker(k.loop, id);
        goto done;
    }
    {
        const char *s = strstr(k.c[0].said, "CONNECT");
        int n = 0;
        while (s && s[n] && s[n] != '\r' && s[n] != '\n' && n < 40) n++;
        fprintf(out, "all connected (%.*s) after %.1f s of line, %.2f s of CPU\n", n, s ? s : "",
                (double)(sm2_loop_now(k.loop) - (k.until - CONNECT_SECS * 1000LL)) / 1000.0,
                (double)(t1 - t0) / CLOCKS_PER_SEC);
    }

    /* the timed stretch, with data both ways */
    k.phase = 1;
    line0 = sm2_loop_now(k.loop);
    k.until = line0 + o->secs * 1000LL;
    t0 = clock();
    sm2_loop_run(k.loop);
    t1 = clock();
    sm2_loop_remove_ticker(k.loop, id);
    cpu = (double)(t1 - t0) / CLOCKS_PER_SEC;
    if (cpu < 0.001) cpu = 0.001;

    for (i = 0; i < k.n; i++) if (k.c[i].up && k.c[i].got > 0) carried++;
    factor = (double)o->secs / cpu;
    fprintf(out, "%d s of line took %.2f s of CPU: %.1fx real time\n", o->secs, cpu, factor);
    fprintf(out, "one core keeps up with about %d such calls at once (%d modems)\n",
            (int)(factor * k.n), (int)(factor * k.n) * 2);
    {
        long long sent = 0, got = 0;
        for (i = 0; i < k.n; i++) { sent += k.c[i].sent; got += k.c[i].got; }
        fprintf(out, "data: %lld bytes sent, %lld echoed back; %d of %d calls carried it\n", sent, got, carried, k.n);
    }
    rc = carried == k.n ? 0 : 1;

done:
    for (i = 0; i < k.n; i++) if (k.c[i].port) sm2_port_free(k.c[i].port);
    if (x) sm2_exchange_free(x);
    if (k.loop) sm2_loop_free(k.loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(cfg);
    free(k.c);
    return rc;
}
