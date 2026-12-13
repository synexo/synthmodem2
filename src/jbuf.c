/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The playout buffer (see jbuf.h).  The control loop follows synthlink's
 * RTP jitter buffer, which held real V.34 and V.90 calls across the
 * internet: a PI loop on a ten-second average of the depth, limited to
 * 500 ppm.
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "jbuf.h"

#define RING    16384                 /* two seconds; a power of two */
#define MASK    (RING - 1)
#define TAPS    (2 * SM2_INTERP_HALF)  /* interpolator: HALF - 1 behind, HALF ahead */
#define BEHIND  (SM2_INTERP_HALF - 1)
#define PHASES  256
#define SR      8000.0
#define MAX_PPM 500.0
#define KP      2.0                   /* ppm per sample of depth error */
#define KI      0.05
#define SMOOTH  10.0                  /* seconds the depth is averaged over */
#define FAR     (RING / 2)            /* a jump this far is a new stream */

#ifndef M_PI
#  define M_PI 3.14159265358979323846
#endif

static float taps[PHASES + 1][TAPS];
static int taps_made;

/* I0, for the Kaiser window. */
static double bessel0(double x)
{
    double sum = 1.0, term = 1.0;
    int k;
    for (k = 1; k < 40; k++) {
        term *= (x / (2.0 * k)) * (x / (2.0 * k));
        sum += term;
    }
    return sum;
}

/* Windowed sinc (Kaiser), one row per fractional position.  Long enough to
 * keep modem audio clean up to about 3.7 kHz: V.34's top band passes. */
static void make_taps(void)
{
    const double beta = 8.0, half = SM2_INTERP_HALF;
    int p, k;
    for (p = 0; p <= PHASES; p++) {
        double f = (double)p / PHASES, sum = 0, row[TAPS];
        for (k = 0; k < TAPS; k++) {
            double t = (k - BEHIND) - f, w, s, u = t / half;
            s = fabs(t) < 1e-12 ? 1.0 : sin(M_PI * t) / (M_PI * t);
            w = fabs(u) >= 1.0 ? 0.0 : bessel0(beta * sqrt(1.0 - u * u)) / bessel0(beta);
            row[k] = s * w;
            sum += row[k];
        }
        for (k = 0; k < TAPS; k++) taps[p][k] = (float)(row[k] / sum);
    }
    taps_made = 1;
}

float sm2_interp(const float *x, double frac)
{
    double ph;
    int p, k;
    float w, v = 0.0f;
    if (!taps_made) make_taps();
    if (frac <= 0.0) return x[0];
    ph = frac * PHASES;
    p = (int)ph;
    if (p >= PHASES) return x[1];
    w = (float)(ph - p);
    for (k = 0; k < TAPS; k++) v += (taps[p][k] + w * (taps[p + 1][k] - taps[p][k])) * x[k - BEHIND];
    return v;
}

struct sm2_jbuf {
    float s[RING];
    unsigned long tag[RING];          /* the stream time each slot holds */
    unsigned char have[RING];
    int depth, max;
    int based, started;
    unsigned long pos, end;           /* playout point (whole samples) and the newest end */
    double frac;                      /* playout point: the fraction past pos */
    double ppm, integ, depthf;
    double target;                    /* the depth the loop holds: as read when play began */
    int smoothed, timed;
    double played;                    /* our clock: samples played so far */
    double last_meas;                 /* our clock at the last depth reading */
    sm2_jbuf_stats st;
};

static long rel(unsigned long a, unsigned long b)   /* a - b, signed, wrapping */
{
    return (long)(int32_t)(uint32_t)(a - b);
}

sm2_jbuf *sm2_jbuf_new(int depth, int max)
{
    sm2_jbuf *j = (sm2_jbuf *)calloc(1, sizeof *j);
    if (!j) abort();
    if (!taps_made) make_taps();
    j->depth = depth > 0 ? depth : 0;
    j->max = max > j->depth ? max : j->depth + 1920;
    if (j->max > FAR - 2 * TAPS) j->max = FAR - 2 * TAPS;
    return j;
}

void sm2_jbuf_free(sm2_jbuf *j) { free(j); }

static int level(const sm2_jbuf *j)
{
    long l = j->based ? rel(j->end, j->pos) : 0;
    return l > 0 ? (int)l : 0;
}

static void restart(sm2_jbuf *j, unsigned long ts)
{
    memset(j->have, 0, sizeof j->have);
    j->based = 1;
    j->started = 0;
    j->pos = j->end = ts & 0xffffffffUL;
    j->frac = 0;
    j->smoothed = 0;
    j->timed = 0;
}

void sm2_jbuf_put(sm2_jbuf *j, unsigned long ts, const float *s, int n, int since)
{
    long r;
    int i;
    ts &= 0xffffffffUL;
    if (n <= 0) return;
    if (!j->based) restart(j, ts);
    r = rel(ts, j->pos);
    if (r < -FAR || r > FAR) { j->st.resyncs++; restart(j, ts); r = 0; }   /* a new stream */
    if (r + n <= 0) {
        j->st.late++;
        /* Late into an empty buffer: our playout ran ahead of the stream, and
         * every packet from here would be late too.  Wait for the depth again. */
        if (j->started && level(j) == 0) { j->started = 0; j->st.reprimes++; j->pos = ts; j->end = ts; j->frac = 0; j->smoothed = 0; j->timed = 0; }
        return;
    }
    j->st.packets++;
    for (i = 0; i < n; i++) {
        unsigned long t = (ts + (unsigned long)i) & 0xffffffffUL;
        if (rel(t, j->pos) < -TAPS) continue;
        j->s[t & MASK] = s[i];
        j->tag[t & MASK] = t;
        j->have[t & MASK] = 1;
    }
    if (rel(ts + (unsigned long)n, j->end) > 0) {
        j->end = (ts + (unsigned long)n) & 0xffffffffUL;
        if (j->started && since >= 0) {
            /* Read the depth as this packet lands, where the playout is at that
             * moment: free of the 20 ms steps a reading at our tick would see. */
            double now = j->played + since;
            double meas = (double)rel(j->end, j->pos) - j->frac - since * (1.0 + j->ppm * 1e-6);
            if (!j->smoothed) { j->depthf = j->target = meas; j->smoothed = 1; }
            else {
                double a = (now - j->last_meas) / (SR * SMOOTH);
                j->depthf += (a > 1.0 ? 1.0 : a) * (meas - j->depthf);
            }
            j->last_meas = now;
            j->timed = 1;
        }
    }
}

static float at(const sm2_jbuf *j, unsigned long t, int *miss)
{
    unsigned long i = t & MASK;
    if (j->have[i] && j->tag[i] == (t & 0xffffffffUL)) return j->s[i];
    if (miss) *miss = 1;
    return 0.0f;
}

/* The PI loop: play a little fast while the buffer is deep, slow while shallow. */
static void control(sm2_jbuf *j, int n)
{
    double dt = n / SR, lvl = level(j), err;
    if (!j->timed) {                     /* no arrival times: read the depth at our tick */
        if (!j->smoothed) { j->depthf = j->target = lvl; j->smoothed = 1; }
        else j->depthf += dt / SMOOTH * (lvl - j->depthf);
    }
    if (!j->smoothed) return;
    err = j->depthf - j->target;
    j->integ += err * dt;
    if (j->integ > MAX_PPM / KI) j->integ = MAX_PPM / KI;
    if (j->integ < -MAX_PPM / KI) j->integ = -MAX_PPM / KI;
    j->ppm = KP * err + KI * j->integ;
    if (j->ppm > MAX_PPM) j->ppm = MAX_PPM;
    if (j->ppm < -MAX_PPM) j->ppm = -MAX_PPM;
}

void sm2_jbuf_get(sm2_jbuf *j, float *out, int n)
{
    int i, gap = 0, lvl;
    double step;
    if (!j->started) {
        if (!j->based || level(j) < j->depth || level(j) < TAPS) { memset(out, 0, (size_t)n * sizeof *out); return; }
        j->started = 1;
    }
    lvl = level(j);
    if (lvl > j->max) {                  /* a burst past the ceiling: drop back to the depth */
        j->pos = (j->pos + (unsigned long)(lvl - j->depth)) & 0xffffffffUL;
        j->st.slips++;
    }
    control(j, n);
    /* Below a part per million the clocks agree: hold the fraction still, so
     * an exact stream stays exact. */
    step = fabs(j->ppm) < 1.0 ? 1.0 : 1.0 + j->ppm * 1e-6;
    for (i = 0; i < n; i++) {
        int miss = 0;
        if (j->frac == 0.0) out[i] = at(j, j->pos, &miss);
        else {
            double ph = j->frac * PHASES;
            int p = (int)ph, k;
            float w = (float)(ph - p), v = 0.0f;
            for (k = 0; k < TAPS; k++) {
                float h = taps[p][k] + w * (taps[p + 1][k] - taps[p][k]);
                v += h * at(j, (j->pos + (unsigned long)k - (unsigned long)BEHIND) & 0xffffffffUL, k == BEHIND ? &miss : NULL);
            }
            out[i] = v;
        }
        if (miss) gap++;
        j->frac += step;
        while (j->frac >= 1.0) { j->frac -= 1.0; j->pos = (j->pos + 1) & 0xffffffffUL; }
        if (j->frac < 1e-12) j->frac = 0.0;
    }
    if (rel(j->end, j->pos) < 0) j->end = j->pos;
    if (gap) { j->st.gaps++; j->st.gap_samples += gap; }
    j->played += n;
}

void sm2_jbuf_stats_of(const sm2_jbuf *j, sm2_jbuf_stats *st)
{
    *st = j->st;
    st->ppm = j->ppm;
    st->level = level(j);
}
