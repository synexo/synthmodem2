/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The resampler (see resamp.h).
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "jbuf.h"
#include "resamp.h"

#define HIST 4096

struct sm2_resamp {
    float h[HIST];
    int n;            /* samples held */
    double t;         /* the next output's place among them */
};

sm2_resamp *sm2_resamp_new(void)
{
    sm2_resamp *r = (sm2_resamp *)calloc(1, sizeof *r);
    if (!r) abort();
    r->n = SM2_INTERP_HALF - 1;      /* silence behind the first sample */
    r->t = SM2_INTERP_HALF - 1;
    return r;
}

void sm2_resamp_free(sm2_resamp *r) { free(r); }

int sm2_resamp_run(sm2_resamp *r, const float *in, int n, double ratio, float *out, int max)
{
    int k = 0, drop;
    double step = fabs(ratio - 1.0) < 1e-6 ? 1.0 : 1.0 / ratio;
    if (n > HIST - r->n) n = HIST - r->n;
    memcpy(r->h + r->n, in, (size_t)n * sizeof *in);
    r->n += n;
    while (k < max && r->t + SM2_INTERP_HALF < r->n) {
        int i = (int)r->t;
        double f = r->t - i;
        out[k++] = f < 1e-12 ? r->h[i] : sm2_interp(r->h + i, f);
        r->t += step;
        if (step == 1.0) r->t = floor(r->t + 0.5);
    }
    drop = (int)r->t - (SM2_INTERP_HALF - 1);
    if (drop > 0) {
        memmove(r->h, r->h + drop, (size_t)(r->n - drop) * sizeof *r->h);
        r->n -= drop;
        r->t -= drop;
    }
    return k;
}
