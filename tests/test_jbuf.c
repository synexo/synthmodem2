/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The playout buffer: exact while the clocks agree, steady when they do
 * not, and calm through jitter, loss and reordering.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "g711.h"
#include "jbuf.h"
#include "test.h"

#define B 160
#define PI 3.14159265358979323846

static float tone(double t, double hz) { return (float)(0.5 * sin(2 * PI * hz * t / 8000.0)); }

/* Goertzel power at hz over n samples, as a share of all the power. */
static double purity(const float *x, int n, double hz)
{
    double w = 2 * PI * hz / 8000.0, c = 2 * cos(w), s1 = 0, s2 = 0, all = 0, p;
    int i;
    for (i = 0; i < n; i++) {
        double s0 = x[i] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
        all += x[i] * x[i];
    }
    p = s1 * s1 + s2 * s2 - c * s1 * s2;
    return all > 0 ? 2.0 * p / (n * all) : 0;
}

static void exact(void)
{
    sm2_jbuf *j = sm2_jbuf_new(480, 2400);
    float in[B], out[B];
    unsigned long ts = 0xffffff00UL;     /* wraps during the test */
    int k, i, bad = 0;
    sm2_jbuf_stats st;
    for (k = 0; k < 500; k++) {
        for (i = 0; i < B; i++) in[i] = sm2_g711_decode(SM2_PCMU, (unsigned char)((k * B + i) * 7));
        sm2_jbuf_put(j, ts, in, B, -1);
        ts += B;
        sm2_jbuf_get(j, out, B);
        if (k >= 3)
            for (i = 0; i < B; i++)
                if (out[i] != sm2_g711_decode(SM2_PCMU, (unsigned char)(((k - 2) * B + i) * 7))) bad++;
    }
    sm2_jbuf_stats_of(j, &st);
    CHECK(bad == 0);
    CHECK(st.gaps == 0 && st.slips == 0 && st.ppm == 0.0);
    sm2_jbuf_free(j);
}

/* The far clock runs ppm fast (or slow): ten minutes, no slips, no gaps. */
static void drift(double ppm)
{
    sm2_jbuf *j = sm2_jbuf_new(480, 2400);
    float pk[B], out[B], tail[2000];
    double want = 1.0 + ppm * 1e-6, next = B / want;
    unsigned long ts = 12345;
    long k, sent = 0, ntail = 0;
    sm2_jbuf_stats st;
    for (k = 1; k <= 30000; k++) {             /* ten minutes of 20 ms blocks */
        /* the far end's packets, landing at the moments its clock makes them */
        while (next <= (double)B * k) {
            int i;
            for (i = 0; i < B; i++) pk[i] = tone((double)(sent + i), 1800);
            sm2_jbuf_put(j, ts, pk, B, (int)(next - (double)B * (k - 1)));
            ts += B;
            sent += B;
            next = (double)(sent + B) / want;
        }
        sm2_jbuf_get(j, out, B);
        if (k > 30000 - 12) { memcpy(tail + ntail, out, sizeof out); ntail += B; }
    }
    sm2_jbuf_stats_of(j, &st);
    CHECK(st.slips == 0);
    CHECK(st.reprimes == 0);
    CHECK(st.gaps == 0);
    CHECK(fabs(st.ppm - ppm) < 25);
    CHECK(purity(tail, (int)ntail, 1800 * (1.0 + st.ppm * 1e-6)) > 0.999);
    if (fabs(st.ppm - ppm) >= 25) fprintf(stderr, "drift %g: settled at %g ppm\n", ppm, st.ppm);
    sm2_jbuf_free(j);
}

/* Packets late by up to 40 ms, two of them swapped, one lost. */
static void rough(void)
{
    enum { N = 3000 };
    sm2_jbuf *j = sm2_jbuf_new(480, 2400);
    static float pk[N][B];
    int due[N], k, i;
    sm2_jbuf_stats st;
    float out[B];
    srand(7);
    for (k = 0; k < N; k++) {
        for (i = 0; i < B; i++) pk[k][i] = tone((double)(k * B + i), 1000);
        due[k] = k + rand() % 3;               /* 0 to 40 ms late */
    }
    due[100] = 102; due[101] = 101;            /* arrive swapped */
    due[200] = -1;                             /* lost */
    for (k = 0; k < N; k++) {
        for (i = 0; i < N; i++)
            if (due[i] == k) sm2_jbuf_put(j, (unsigned long)i * B, pk[i], B, 0);
        sm2_jbuf_get(j, out, B);
    }
    sm2_jbuf_stats_of(j, &st);
    if (st.gaps < 1 || st.gaps > 2) fprintf(stderr, "rough: %ld gaps, %ld samples, late %ld\n", st.gaps, st.gap_samples, st.late);
    CHECK(st.gaps >= 1 && st.gaps <= 2);     /* the lost packet, played as silence */
    CHECK(st.gap_samples == B);
    CHECK(st.slips == 0 && st.reprimes == 0 && st.late == 0);
    sm2_jbuf_free(j);
}

/* A new stream (another SSRC's timestamps) is followed, not waited for. */
static void jump(void)
{
    sm2_jbuf *j = sm2_jbuf_new(480, 2400);
    float in[B], out[B];
    int k;
    sm2_jbuf_stats st;
    for (k = 0; k < B; k++) in[k] = 0.25f;
    for (k = 0; k < 50; k++) { sm2_jbuf_put(j, (unsigned long)k * B, in, B, 0); sm2_jbuf_get(j, out, B); }
    for (k = 0; k < 50; k++) { sm2_jbuf_put(j, 900000UL + (unsigned long)k * B, in, B, 0); sm2_jbuf_get(j, out, B); }
    sm2_jbuf_stats_of(j, &st);
    CHECK(st.resyncs == 1);
    CHECK(out[0] == 0.25f);
    sm2_jbuf_free(j);
}

int main(void)
{
    exact();
    drift(200);
    drift(-200);
    drift(450);
    rough();
    jump();
    return TEST_DONE();
}
