/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * The line echo canceller (EchoCanceller.js): an NLMS near run, and a far
 * run placed by searching the training's residue for the remote reflection.
 * The decisions (no far run under a faintest score, training's decibels
 * removed under KEEP_DB undone, the quarter step) are ported from BinModem
 * <https://github.com/CasualArclamp/BinModem>, crates/dsp/src/echo.rs:
 * GPL-3.0-or-later, see NOTICE.
 *
 * The JavaScript runs its search and replays as generators stepped a budget
 * per sample; they are explicit state machines here with the same costs, so
 * the far run lands on the same sample as it does there.
 */
#include "v32int.h"

#define KEEP_DB   1.0
#define FLOOR     1e-9
#define REPLAYS   6
#define END_REPLAYS 8
#define BUDGET    12000.0
#define FAINTEST  0.05
#define BIG       1e300

void sm_echo_reset(sm_echo *e)
{
    e->job = 0;
    e->nruns = 1;
    e->runs[0].lag = 0;
    memset(e->runs[0].w, 0, sizeof e->runs[0].w);
    e->adapting = 0; e->kept = 0; e->have_db = 0; e->far_lag = -1; e->found_on = 0;
    e->heard = e->left = e->post_heard = e->post_left = 0; e->settled = 0; e->kp_on = 0;
}

void sm_echo_init(sm_echo *e)
{
    memset(e, 0, sizeof *e);
    e->mu = 0.25;
    e->find = 1;
    e->ring = SM_NEWN(ech_samp, ECH_RING);
    e->mask = ECH_RING - 1;
    e->frx = SM_NEWN(double, ECH_FIND);
    e->fe = SM_NEWN(double, ECH_FIND);
    e->fn = SM_NEWN(i32, ECH_FIND);
    e->kp_n = SM_NEWN(i32, 2 * ECH_KEEP_MAX);
    e->kp_x = SM_NEWN(double, 2 * ECH_KEEP_MAX);
    e->max_lag = ECH_MAX_LAG;
    e->far_score = -1;
    sm_echo_reset(e);
}

void sm_echo_free(sm_echo *e)
{
    SM_FREE(e->ring); SM_FREE(e->frx); SM_FREE(e->fe); SM_FREE(e->fn);
    SM_FREE(e->kp_n); SM_FREE(e->kp_x);
}

void sm_echo_set_reach(sm_echo *e, double samples)
{
    double s = ceil(samples) + 4 * ECH_FAR_TAPS;
    if (s != s) s = 4 * ECH_FAR_TAPS;
    if (s < ECH_MAX_LAG) s = ECH_MAX_LAG;
    if (s > ECH_REACH_MAX) s = ECH_REACH_MAX;
    e->max_lag = (i32)s;
}

void sm_echo_sent(sm_echo *e, i32 n, double x)
{
    e->ring[n & e->mask] = (ech_samp)x;
    e->tx_count = n + 1;
}

static double tx(const sm_echo *e, i32 m)
{
    return (m >= 0 && m < e->tx_count && m > e->tx_count - ECH_RING) ? (double)e->ring[m & e->mask] : 0.0;
}

static int in_ring(const sm_echo *e, i32 lo, i32 hi)
{
    return lo >= 0 && hi < e->tx_count && lo > e->tx_count - ECH_RING;
}

/* y and the power under the taps, summed run by run as the JavaScript does. */
static void predict(const sm_echo *e, i32 n, double *y, double *p)
{
    int r, k;
    double yy = 0, pp = FLOOR;
    for (r = 0; r < e->nruns; r++) {
        const double *w = e->runs[r].w;
        i32 base = n - e->runs[r].lag;
        if (in_ring(e, base - ECH_NEAR_TAPS + 1, base)) {
            for (k = 0; k < ECH_NEAR_TAPS; k++) {
                double t = (double)e->ring[(base - k) & e->mask];
                yy += w[k] * t; pp += t * t;
            }
        } else {
            for (k = 0; k < ECH_NEAR_TAPS; k++) {
                double t = tx(e, base - k);
                yy += w[k] * t; pp += t * t;
            }
        }
    }
    *y = yy; if (p) *p = pp;
}

static void adapt(sm_echo *e, i32 n, double g)
{
    int r, k;
    for (r = 0; r < e->nruns; r++) {
        double *w = e->runs[r].w;
        i32 base = n - e->runs[r].lag;
        if (in_ring(e, base - ECH_NEAR_TAPS + 1, base)) {
            for (k = 0; k < ECH_NEAR_TAPS; k++) w[k] += g * (double)e->ring[(base - k) & e->mask];
        } else {
            for (k = 0; k < ECH_NEAR_TAPS; k++) w[k] += g * tx(e, base - k);
        }
    }
}

static void update(sm_echo *e, i32 n, double x)
{
    double y, p;
    predict(e, n, &y, &p);
    adapt(e, n, e->mu * (x - y) / p);
}

static double cost(const sm_echo *e) { return 2.0 * ECH_NEAR_TAPS * e->nruns; }

/* One step of the job: returns the yield's cost, or -1 when it is done. */
static double job_next(sm_echo *e)
{
    if (e->job == 1) {                       /* _placeFar */
        int j;
        if (e->pc == 0) {
            e->jN = e->nfound; e->jrxe = 0;
            for (j = 0; j < e->jN; j++) e->jrxe += e->fe[j] * e->fe[j];
            e->jbest = -1; e->jbs = 0; e->jl = ECH_NEAR_TAPS; e->pc = 1;
        }
        if (e->pc == 1) {
            if (e->jl < e->max_lag) {
                double c = 0, te = 0, sc;
                i32 n0 = e->fn[0], L = e->jl, N = e->jN;
                if (in_ring(e, n0 - L, n0 + N - 1 - L)) {
                    for (j = 0; j < N; j++) { double t = (double)e->ring[(n0 + j - L) & e->mask]; c += e->fe[j] * t; te += t * t; }
                } else {
                    for (j = 0; j < N; j++) { double t = tx(e, n0 + j - L); c += e->fe[j] * t; te += t * t; }
                }
                sc = te > 1e-12 && e->jrxe > 1e-12 ? (c * c) / (te * e->jrxe) : 0;
                if (sc > e->jbs) { e->jbs = sc; e->jbest = L; }
                e->jl++;
                return 2.0 * N;
            }
            e->far_score = e->jbs;
            if (e->jbest < 0 || e->jbs < FAINTEST) return -1;
            {
                i32 lag = e->jbest - ECH_FAR_TAPS / 4;
                if (lag < ECH_NEAR_TAPS) lag = ECH_NEAR_TAPS;
                e->far_lag = lag;
                e->runs[1].lag = lag;
                memset(e->runs[1].w, 0, sizeof e->runs[1].w);
                e->nruns = 2;
            }
            e->settled = 0;
            e->jpass = 0; e->jj = 0; e->pc = 2;
        }
        if (e->jpass >= REPLAYS) return -1;
        update(e, e->fn[e->jj], e->frx[e->jj]);
        if (++e->jj >= e->jN) { e->jj = 0; e->jpass++; }
        return cost(e);
    }
    if (e->job == 2) {                       /* _endTraining */
        if (e->pc == 0) {
            if (e->jN > ECH_SETTLE) { e->pc = 1; e->jpass = 0; e->jj = 0; }
            else e->pc = 3;
        }
        if (e->pc == 1) {
            if (e->jpass < END_REPLAYS) {
                update(e, e->kp_n[e->jj], e->kp_x[e->jj]);
                if (++e->jj >= e->jN) { e->jj = 0; e->jpass++; }
                return cost(e);
            }
            e->jh = 0; e->jl2 = 0; e->jj = 0; e->pc = 2;
        }
        if (e->pc == 2) {
            if (e->jj < e->jN) {
                double x = e->kp_x[e->jj], y;
                predict(e, e->kp_n[e->jj], &y, 0);
                e->jh += x * x; e->jl2 += (x - y) * (x - y);
                e->jj++;
                return cost(e) / 2;
            }
            e->heard = e->jh; e->left = e->jl2; e->pc = 3;
        }
        {
            double h, l, db;
            if (e->heard > 1e-12) { h = e->heard; l = e->left; }
            else { h = e->post_heard; l = e->post_left; }
            db = h > 1e-12 ? 10 * log10(h / (l > 1e-30 ? l : 1e-30)) : 0;
            e->trained_db = db; e->have_db = 1;
            e->kept = db > KEEP_DB;
            if (!e->kept) {
                memset(e->runs[0].w, 0, sizeof e->runs[0].w);
                e->nruns = 1; e->far_lag = -1;
            }
        }
        return -1;
    }
    return -1;
}

static void step(sm_echo *e, double budget)
{
    double spent = 0;
    while (e->job && spent < budget) {
        double c = job_next(e);
        if (c < 0) e->job = 0; else spent += c;
    }
}

static void finish(sm_echo *e) { while (e->job) step(e, BIG); }

double sm_echo_process(sm_echo *e, i32 n, double x)
{
    double y, p, err;
    if (e->job) step(e, BUDGET);
    predict(e, n, &y, &p);
    err = x - y;
    if (e->adapting) {
        if (e->kp_on) {
            e->kp_n[e->kp_len] = n; e->kp_x[e->kp_len] = x; e->kp_len++;
            if (e->kp_len >= 2 * ECH_KEEP_MAX) {
                i32 cut = e->kp_len - ECH_KEEP_MAX;
                memmove(e->kp_n, e->kp_n + cut, sizeof(i32) * ECH_KEEP_MAX);
                memmove(e->kp_x, e->kp_x + cut, sizeof(double) * ECH_KEEP_MAX);
                e->kp_len = ECH_KEEP_MAX;
            }
        }
        adapt(e, n, e->mu * err / p);
        if (e->found_on) {
            int have = 1; i32 from = 0;
            if (e->found_from) { from = *e->found_from; have = from >= 0; }
            if (have && (!e->found_from || n >= from)) {
                e->frx[e->nfound] = x; e->fe[e->nfound] = err; e->fn[e->nfound] = n;
                if (++e->nfound >= ECH_FIND) {
                    e->found_on = 0;
                    finish(e);
                    e->job = 1; e->pc = 0;
                }
            }
        } else {
            e->post_heard += x * x; e->post_left += err * err;
            if (++e->settled > ECH_SETTLE) { e->heard += x * x; e->left += err * err; }
        }
    }
    return err;
}

void sm_echo_begin_training(sm_echo *e, const i32 *search_from)
{
    finish(e);
    e->adapting = 1;
    e->heard = e->left = 0; e->settled = 0; e->post_heard = e->post_left = 0;
    e->kp_on = 1; e->kp_len = 0;
    if (e->find && e->nruns == 1) { e->found_on = 1; e->nfound = 0; e->found_from = search_from; }
}

void sm_echo_end_training(sm_echo *e)
{
    int had;
    e->adapting = 0;
    finish(e);
    e->found_on = 0;
    had = e->kp_on;
    e->kp_on = 0;
    if (had && e->kp_len > ECH_KEEP_MAX) {
        i32 cut = e->kp_len - ECH_KEEP_MAX;
        memmove(e->kp_n, e->kp_n + cut, sizeof(i32) * ECH_KEEP_MAX);
        memmove(e->kp_x, e->kp_x + cut, sizeof(double) * ECH_KEEP_MAX);
        e->kp_len = ECH_KEEP_MAX;
    }
    finish(e);
    e->jN = had ? e->kp_len : 0;
    e->job = 2; e->pc = 0;
}
