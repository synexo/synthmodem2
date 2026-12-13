/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The DTMF detector (see dtmf.h).
 */
#include <math.h>
#include <string.h>
#include "dtmf.h"

#define N 205
#ifndef M_PI
#  define M_PI 3.14159265358979323846
#endif

static const double ROW[4] = { 697, 770, 852, 941 };
static const double COL[4] = { 1209, 1336, 1477, 1633 };
static const char KEYS[4][5] = { "123A", "456B", "789C", "*0#D" };

static double power(const float *x, double f)
{
    double c = 2.0 * cos(2.0 * M_PI * f / 8000.0), s1 = 0, s2 = 0;
    int i;
    for (i = 0; i < N; i++) {
        double s0 = x[i] + c * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return s1 * s1 + s2 * s2 - c * s1 * s2;
}

/* The digit in one frame, or 0. */
static char frame(const float *x)
{
    double r[4], c[4], total = 0, rmax = 0, cmax = 0;
    int i, ri = 0, ci = 0;
    for (i = 0; i < N; i++) total += (double)x[i] * x[i];
    if (total < N * 1e-6) return 0;                       /* below -60 dBFS: nothing */
    for (i = 0; i < 4; i++) {
        r[i] = power(x, ROW[i]);
        c[i] = power(x, COL[i]);
        if (r[i] > rmax) { rmax = r[i]; ri = i; }
        if (c[i] > cmax) { cmax = c[i]; ci = i; }
    }
    for (i = 0; i < 4; i++) {
        if (i != ri && r[i] * 6.3 > rmax) return 0;       /* the strongest row by 8 dB */
        if (i != ci && c[i] * 6.3 > cmax) return 0;
    }
    if (rmax > cmax * 6.3 || cmax > rmax * 6.3) return 0; /* twist within 8 dB */
    /* the two tones carry most of the power (a Goertzel bin of a pure tone
     * holds about N/2 times its energy) */
    if ((rmax + cmax) * 2.0 / N < total * 0.6) return 0;
    return KEYS[ri][ci];
}

void sm2_dtmf_init(sm2_dtmf *d) { memset(d, 0, sizeof *d); }

int sm2_dtmf_feed(sm2_dtmf *d, const float *in, int n, char *out, int len)
{
    int k = 0;
    while (n > 0) {
        int take = N - d->nbuf;
        if (take > n) take = n;
        memcpy(d->buf + d->nbuf, in, (size_t)take * sizeof *in);
        d->nbuf += take;
        in += take;
        n -= take;
        if (d->nbuf == N) {
            char c = frame(d->buf);
            d->nbuf = 0;
            if (c && c == d->last) {
                if (++d->run == 1 && c != d->held) {      /* seen twice: a digit */
                    d->held = c;
                    if (k < len - 1) out[k++] = c;
                }
            } else {
                d->run = 0;
                if (!c) d->held = 0;                      /* a gap: the same digit may come again */
            }
            d->last = c;
        }
    }
    if (len > 0) out[k] = 0;
    return k;
}
