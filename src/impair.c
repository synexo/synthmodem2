/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Line impairments (see impair.h).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "impair.h"

#ifndef M_PI
#  define M_PI 3.14159265358979323846
#endif

#define RATE      8000
#define DBM0_RMS  0.4914     /* a 0 dBm0 sine's RMS, with full scale at +3.17 dBm0 */
#define HIST      8192       /* a power of two past the longest echo delay and a block */
#define HIT_DBM0  (-6.0)     /* how loud a hit is */

/* ---- configuration ---- */

static int number(const char *v, double lo, double hi, double *out)
{
    char *end;
    double d = strtod(v, &end);
    while (*end == ' ') end++;
    if (end == v || *end || d < lo || d > hi) return -1;
    *out = d;
    return 0;
}

static int off(const char *v) { return !*v || !strcmp(v, "off") || !strcmp(v, "no"); }

int sm2_impair_read_cfg(const sm2_cfg *cfg, sm2_impair_cfg *ic, char *err, int errlen)
{
    const char *v;
    double d;
    memset(ic, 0, sizeof *ic);
    ic->echo_delay = 30;
    if (!cfg) return 0;
    if (number(sm2_cfg_get(cfg, "line", "loss", "0"), 0, 40, &ic->loss)) {
        snprintf(err, (size_t)errlen, "[line] loss: 0 to 40 (dB)");
        return -1;
    }
    v = sm2_cfg_get(cfg, "line", "noise", "off");
    if (!off(v)) {
        if (number(v, -90, 0, &ic->noise)) { snprintf(err, (size_t)errlen, "[line] noise: -90 to 0 (dBm0), or off"); return -1; }
        ic->noise_on = 1;
    }
    v = sm2_cfg_get(cfg, "line", "band", "no");
    if (!strcmp(v, "yes")) ic->band = 1;
    else if (strcmp(v, "no")) { snprintf(err, (size_t)errlen, "[line] band: use yes or no"); return -1; }
    v = sm2_cfg_get(cfg, "line", "echo", "off");
    if (!off(v)) {
        if (number(v, 6, 60, &ic->echo)) { snprintf(err, (size_t)errlen, "[line] echo: 6 to 60 (dB below the talker), or off"); return -1; }
        ic->echo_on = 1;
    }
    if (number(sm2_cfg_get(cfg, "line", "echo_delay", "30"), 20, 500, &d)) {
        snprintf(err, (size_t)errlen, "[line] echo_delay: 20 to 500 (ms)");
        return -1;
    }
    ic->echo_delay = (int)d;
    if (number(sm2_cfg_get(cfg, "line", "hits", "0"), 0, 600, &ic->hits)) {
        snprintf(err, (size_t)errlen, "[line] hits: 0 to 600 (a minute)");
        return -1;
    }
    return 0;
}

int sm2_impair_active(const sm2_impair_cfg *ic)
{
    return ic->loss > 0 || ic->noise_on || ic->band || ic->echo_on || ic->hits > 0;
}

void sm2_impair_describe(const sm2_impair_cfg *ic, char *out, int len)
{
    int n = 0;
    out[0] = 0;
#define ADD(...) do { if (n < len) n += snprintf(out + n, (size_t)(len - n), __VA_ARGS__); } while (0)
    if (ic->loss > 0) ADD("%s%g dB loss", n ? ", " : "", ic->loss);
    if (ic->noise_on) ADD("%snoise at %g dBm0", n ? ", " : "", ic->noise);
    if (ic->band) ADD("%s300 to 3400 Hz", n ? ", " : "");
    if (ic->echo_on) ADD("%secho %g dB down after %d ms", n ? ", " : "", ic->echo, ic->echo_delay);
    if (ic->hits > 0) ADD("%s%g hits a minute", n ? ", " : "", ic->hits);
    if (!n) ADD("a clean line");
#undef ADD
}

/* ---- the line ---- */

typedef struct { double b0, b1, b2, a1, a2, z1, z2; } biquad;

/* RBJ's cookbook filters */
static void bq_set(biquad *f, int high, double hz, double q)
{
    double w = 2 * M_PI * hz / RATE, c = cos(w), al = sin(w) / (2 * q), a0 = 1 + al;
    if (high) { f->b0 = (1 + c) / 2; f->b1 = -(1 + c); }
    else { f->b0 = (1 - c) / 2; f->b1 = 1 - c; }
    f->b2 = f->b0;
    f->b0 /= a0; f->b1 /= a0; f->b2 /= a0;
    f->a1 = -2 * c / a0;
    f->a2 = (1 - al) / a0;
    f->z1 = f->z2 = 0;
}

static double bq_run(biquad *f, double x)
{
    double y = f->b0 * x + f->z1;
    f->z1 = f->b1 * x - f->a1 * y + f->z2;
    f->z2 = f->b2 * x - f->a2 * y;
    return y;
}

typedef struct {
    biquad bp[4];            /* fourth-order Butterworth high-pass, then low-pass */
    float hist[HIST];        /* what this way's talker sent, for the echo the other way */
    unsigned long sent;      /* samples into hist */
    int hit_left;            /* samples of a hit still to come */
    double hit_level;
} way;

struct sm2_impair {
    sm2_impair_cfg cfg;
    double gain, noise_rms, echo_gain, hit_p;
    unsigned long rng;
    int have_spare;
    double spare;
    way w[2];
};

static double uniform(sm2_impair *im)     /* (0, 1) */
{
    im->rng ^= im->rng << 13;
    im->rng &= 0xFFFFFFFFUL;
    im->rng ^= im->rng >> 17;
    im->rng ^= im->rng << 5;
    im->rng &= 0xFFFFFFFFUL;
    return ((double)im->rng + 0.5) / 4294967296.0;
}

static double gauss(sm2_impair *im)
{
    double u, v, r;
    if (im->have_spare) { im->have_spare = 0; return im->spare; }
    u = uniform(im);
    v = uniform(im);
    r = sqrt(-2 * log(u));
    im->spare = r * sin(2 * M_PI * v);
    im->have_spare = 1;
    return r * cos(2 * M_PI * v);
}

sm2_impair *sm2_impair_new(const sm2_impair_cfg *ic, unsigned long seed)
{
    sm2_impair *im = (sm2_impair *)calloc(1, sizeof *im);
    int d;
    if (!im) abort();
    im->cfg = *ic;
    im->gain = pow(10, -ic->loss / 20);
    im->noise_rms = ic->noise_on ? DBM0_RMS * pow(10, ic->noise / 20) : 0;
    im->echo_gain = ic->echo_on ? pow(10, -ic->echo / 20) : 0;
    im->hit_p = ic->hits / (60.0 * RATE);
    im->rng = (seed * 2654435761UL + 0x9E3779B9UL) & 0xFFFFFFFFUL;
    if (!im->rng) im->rng = 1;
    for (d = 0; d < 2; d++) {
        /* the poles of a fourth-order Butterworth: two sections at these Qs */
        bq_set(&im->w[d].bp[0], 1, 300, 0.5412);
        bq_set(&im->w[d].bp[1], 1, 300, 1.3066);
        bq_set(&im->w[d].bp[2], 0, 3400, 0.5412);
        bq_set(&im->w[d].bp[3], 0, 3400, 1.3066);
    }
    return im;
}

void sm2_impair_free(sm2_impair *im) { free(im); }

void sm2_impair_run(sm2_impair *im, int dir, float *buf, int n)
{
    way *w = &im->w[dir], *o = &im->w[!dir];
    unsigned long delay = (unsigned long)im->cfg.echo_delay * (RATE / 1000);
    int i, k;
    for (i = 0; i < n; i++) {
        double x = buf[i];
        unsigned long t = w->sent;
        w->hist[t & (HIST - 1)] = buf[i];
        w->sent++;
        x *= im->gain;
        /* the other way's talker, come back: its samples from delay ago, once
         * the other way has sent that far */
        if (im->echo_gain > 0 && t >= delay && t - delay < o->sent && o->sent - (t - delay) <= HIST)
            x += im->echo_gain * o->hist[(t - delay) & (HIST - 1)];
        if (im->noise_rms > 0) x += im->noise_rms * gauss(im);
        if (im->hit_p > 0) {
            if (!w->hit_left && uniform(im) < im->hit_p) {
                w->hit_left = 16 + (int)(uniform(im) * 48);              /* 2 to 8 ms */
                w->hit_level = DBM0_RMS * pow(10, HIT_DBM0 / 20) * sqrt(2.0);
            }
            if (w->hit_left) {
                x += w->hit_level * (uniform(im) < 0.5 ? -1 : 1);
                w->hit_left--;
            }
        }
        if (im->cfg.band) for (k = 0; k < 4; k++) x = bq_run(&w->bp[k], x);
        if (x > 1) x = 1;
        if (x < -1) x = -1;
        buf[i] = (float)x;
    }
}
