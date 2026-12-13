/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Line impairments: the settings, then each impairment measured on its own
 * (loss, noise level, the telephone band, echo and its delay, hits), then
 * whole calls on a bad line: V.32bis through loss, noise, the band and an
 * echo, and V.22bis with error correction through hits.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "impair.h"
#include "log.h"
#include "loop.h"
#include "phonebook.h"
#include "port.h"
#include "test.h"
#include "harness.h"

#ifndef M_PI
#  define M_PI 3.14159265358979323846
#endif

#define N 160

static sm2_impair_cfg parse(const char *text, int *ok)
{
    sm2_cfg *c = sm2_cfg_new();
    sm2_impair_cfg ic;
    char err[200];
    sm2_cfg_load_string(c, text, "t", err, sizeof err);
    *ok = sm2_impair_read_cfg(c, &ic, err, sizeof err) == 0;
    sm2_cfg_free(c);
    return ic;
}

static double rms(const float *b, int n)
{
    double s = 0;
    int i;
    for (i = 0; i < n; i++) s += (double)b[i] * b[i];
    return sqrt(s / n);
}

/* A tone through one way of the line for a second; the RMS of its last half. */
static double through(sm2_impair *im, double hz, double amp)
{
    float b[N], q[N];
    double s = 0;
    int blk, i, n = 0;
    for (blk = 0; blk < 50; blk++) {
        for (i = 0; i < N; i++) b[i] = (float)(amp * sin(2 * M_PI * hz * (blk * N + i) / 8000));
        memset(q, 0, sizeof q);
        sm2_impair_run(im, 0, b, N);
        sm2_impair_run(im, 1, q, N);
        if (blk >= 25) { for (i = 0; i < N; i++) s += (double)b[i] * b[i]; n += N; }
    }
    return sqrt(s / n);
}

static double db(double a, double b) { return 20 * log10(a / b); }

static void parts(void)
{
    sm2_impair_cfg ic;
    sm2_impair *im;
    char d[200];
    float b[N], q[N];
    int ok, blk, i, hits, prev;
    double r;

    /* ---- settings ---- */
    ic = parse("", &ok);
    CHECK(ok && !sm2_impair_active(&ic));
    ic = parse("[line]\nloss = 6\nnoise = -45\nband = yes\necho = 20\necho_delay = 40\nhits = 3\n", &ok);
    CHECK(ok && sm2_impair_active(&ic));
    sm2_impair_describe(&ic, d, sizeof d);
    CHECK(!strcmp(d, "6 dB loss, noise at -45 dBm0, 300 to 3400 Hz, echo 20 dB down after 40 ms, 3 hits a minute"));
    parse("[line]\nloss = 41\n", &ok);
    CHECK(!ok);
    parse("[line]\nnoise = loud\n", &ok);
    CHECK(!ok);
    parse("[line]\nband = maybe\n", &ok);
    CHECK(!ok);
    parse("[line]\necho = 3\n", &ok);
    CHECK(!ok);
    parse("[line]\necho_delay = 10\n", &ok);
    CHECK(!ok);
    ic = parse("[line]\nnoise = off\necho = off\n", &ok);
    CHECK(ok && !sm2_impair_active(&ic));

    /* ---- loss ---- */
    memset(&ic, 0, sizeof ic);
    ic.loss = 6;
    im = sm2_impair_new(&ic, 1);
    r = through(im, 1000, 0.5);
    CHECK(fabs(db(r, 0.5 / sqrt(2.0)) + 6) < 0.05);
    sm2_impair_free(im);

    /* ---- noise: -40 dBm0 is 40 dB under a 0 dBm0 sine's RMS ---- */
    memset(&ic, 0, sizeof ic);
    ic.noise_on = 1;
    ic.noise = -40;
    im = sm2_impair_new(&ic, 2);
    r = through(im, 1000, 0);
    CHECK(fabs(db(r, 0.4914) + 40) < 0.3);
    sm2_impair_free(im);

    /* ---- the band: 1 kHz passes, 100 Hz and 3.8 kHz do not ---- */
    memset(&ic, 0, sizeof ic);
    ic.band = 1;
    im = sm2_impair_new(&ic, 3);
    CHECK(fabs(db(through(im, 1000, 0.5), 0.5 / sqrt(2.0))) < 0.5);
    sm2_impair_free(im);
    im = sm2_impair_new(&ic, 3);
    CHECK(db(through(im, 100, 0.5), 0.5 / sqrt(2.0)) < -30);
    sm2_impair_free(im);
    im = sm2_impair_new(&ic, 3);
    CHECK(db(through(im, 3800, 0.5), 0.5 / sqrt(2.0)) < -4);
    sm2_impair_free(im);

    /* ---- echo: one way's talker comes back the other way, late and quiet ---- */
    memset(&ic, 0, sizeof ic);
    ic.echo_on = 1;
    ic.echo = 20;
    ic.echo_delay = 100;
    im = sm2_impair_new(&ic, 4);
    for (blk = 0; blk < 20; blk++) {
        for (i = 0; i < N; i++) b[i] = (float)(0.5 * sin(2 * M_PI * 1000 * (blk * N + i) / 8000));
        memset(q, 0, sizeof q);
        sm2_impair_run(im, 0, b, N);
        sm2_impair_run(im, 1, q, N);
        if (blk < 5) CHECK(rms(q, N) == 0);                        /* nothing for the first 100 ms */
        if (blk > 6) CHECK(fabs(db(rms(q, N), 0.5 / sqrt(2.0)) + 20) < 0.1);
    }
    sm2_impair_free(im);

    /* ---- hits: about ten a second at 600 a minute ---- */
    memset(&ic, 0, sizeof ic);
    ic.hits = 600;
    im = sm2_impair_new(&ic, 5);
    hits = 0;
    prev = 0;
    for (blk = 0; blk < 500; blk++) {
        memset(b, 0, sizeof b);
        sm2_impair_run(im, 0, b, N);
        sm2_impair_run(im, 1, q, N);
        for (i = 0; i < N; i++) {
            int on = b[i] != 0;
            if (on && !prev) hits++;
            prev = on;
        }
    }
    CHECK(hits > 70 && hits < 130);
    sm2_impair_free(im);
}

/* A call to the echo over a line with these [line] settings. */
static int call_over(const char *line, const char *ms, const char *want, const char *payload)
{
    static harness h;
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_exchange *x;
    char err[200], text[512], at[64];
    int ok = 1;

    snprintf(text, sizeof text, "[phonebook]\n1 = echo\n[line]\n%s", line);
    CHECK(sm2_cfg_load_string(c, text, "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    memset(&h, 0, sizeof h);
    h.loop = sm2_loop_new(1);
    x = sm2_exchange_new(h.loop, pb, c, err, sizeof err);
    CHECK(x != NULL);
    if (!x) { fprintf(stderr, "%s\n", err); return 0; }
    h.port = sm2_port_new(x, "test", c, NULL, err, sizeof err);
    h_attach(&h, h.loop, h.port);
    snprintf(at, sizeof at, "AT+MS=%s\r", ms);
    ok &= run_until(&h, at, "OK", 2);
    ok &= run_until(&h, "ATDT1\r", want, 40);
    ok &= run_until(&h, payload, payload, 20);
    wait_ms(&h, 1200);
    ok &= run_until(&h, "+++", "OK", 5);
    ok &= run_until(&h, "ATH\r", "OK", 5);
    sm2_port_free(h.port);
    sm2_exchange_free(x);
    sm2_loop_free(h.loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);
    return ok;
}

int main(void)
{
    sm2_log_init(getenv("V") ? SM_LOG_INFO : SM_LOG_WARN);
    parts();
    CHECK(call_over("loss = 10\nnoise = -50\nband = yes\necho = 15\necho_delay = 60\n", "V32B",
                    "CONNECT 14400", "through a long, noisy line\r\n"));
    {
        /* about 6 s of data at 2400 bit/s, with a hit every 3 s on average */
        static char longer[1601];
        int i;
        for (i = 0; i < 1600; i++) longer[i] = (char)('a' + i % 26);
        CHECK(call_over("loss = 6\nhits = 20\n", "V22B", "CONNECT 2400", longer));
    }
    return TEST_DONE();
}
