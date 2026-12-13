/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * C port of SynthLink's V90Mapper.js, V90Dil.js, V90Phase2.js, V90Phase3.js
 * and V90Phase4.js: the PCM modulus encoder with spectral shaping, the
 * digital impairment learning analysis, and V.90's INFO, Jd, DIL, CP and MP
 * frames.  Ring counts past 2^31 are carried in doubles, as the JavaScript's
 * Numbers carry them.
 *
 * The DIL design, its analysis, the constellations chosen from it and Table
 * 15's limits (V90Dil.js) are ported from BinModem
 * <https://github.com/CasualArclamp/BinModem>, crates/datapump/src/v90/dil.rs
 * and v90/mod.rs, at commit 623f935e28fe6de3a8a4f41492feb46e1bb86c3a of
 * <https://github.com/synexo/BinModem>. Copyright the BinModem authors;
 * GPL-3.0-or-later. See NOTICE.
 */
#include "v90int.h"

const i32 V90_MAG[128] = {
    0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22,
    24, 26, 28, 30, 33, 37, 41, 45, 49, 53, 57, 61,
    65, 69, 73, 77, 81, 85, 89, 93, 99, 107, 115, 123,
    131, 139, 147, 155, 163, 171, 179, 187, 195, 203, 211, 219,
    231, 247, 263, 279, 295, 311, 327, 343, 359, 375, 391, 407,
    423, 439, 455, 471, 495, 527, 559, 591, 623, 655, 687, 719,
    751, 783, 815, 847, 879, 911, 943, 975, 1023, 1087, 1151, 1215,
    1279, 1343, 1407, 1471, 1535, 1599, 1663, 1727, 1791, 1855, 1919, 1983,
    2079, 2207, 2335, 2463, 2591, 2719, 2847, 2975, 3103, 3231, 3359, 3487,
    3615, 3743, 3871, 3999, 4191, 4447, 4703, 4959, 5215, 5471, 5727, 5983,
    6239, 6495, 6751, 7007, 7263, 7519, 7775, 8031
};
const i32 V90_AMAG[128] = {
    2, 6, 10, 14, 18, 22, 26, 30, 34, 38, 42, 46,
    50, 54, 58, 62, 66, 70, 74, 78, 82, 86, 90, 94,
    98, 102, 106, 110, 114, 118, 122, 126, 132, 140, 148, 156,
    164, 172, 180, 188, 196, 204, 212, 220, 228, 236, 244, 252,
    264, 280, 296, 312, 328, 344, 360, 376, 392, 408, 424, 440,
    456, 472, 488, 504, 528, 560, 592, 624, 656, 688, 720, 752,
    784, 816, 848, 880, 912, 944, 976, 1008, 1056, 1120, 1184, 1248,
    1312, 1376, 1440, 1504, 1568, 1632, 1696, 1760, 1824, 1888, 1952, 2016,
    2112, 2240, 2368, 2496, 2624, 2752, 2880, 3008, 3136, 3264, 3392, 3520,
    3648, 3776, 3904, 4032, 4224, 4480, 4736, 4992, 5248, 5504, 5760, 6016,
    6272, 6528, 6784, 7040, 7296, 7552, 7808, 8064
};

/* ---- V90Mapper.js: the frame's rungs ---------------------------------------------- */
#define D_MIN 21
#define D_MAX 42
#define K_MIN 15
#define S_MIN 3
#define S_MAX 6

double v90_rate_for_d(int D) { return D * 8000.0 / V90_SYMS; }

static int legal_pair(int K, int S)
{
    return K >= K_MIN && S >= S_MIN && S <= S_MAX && K + S >= D_MIN && K + S <= D_MAX;
}

static void layout(v90_cfg *c)
{
    if (!c->Sr) { c->frames = c->width = c->dpf = 0; return; }
    c->width = V90_SYMS / c->Sr; c->frames = c->Sr; c->dpf = c->width - 1;
}

int v90_legal_rates(double *out)
{
    int D, n = 0;
    for (D = D_MIN; D <= D_MAX; D++) {
        int S, any = 0;
        for (S = S_MAX; S >= S_MIN; S--) if (legal_pair(D - S, S)) any = 1;
        if (any) out[n++] = v90_rate_for_d(D);
    }
    return n;
}

int v90_make_config(double rate, int Sr, v90_cfg *c)
{
    int D = (int)JSROUND(rate * V90_SYMS / 8000), S = -1, K;
    if (fabs(v90_rate_for_d(D) - rate) > 1) return 0;
    if (Sr < 0) { int cand; for (cand = S_MIN; cand <= S_MAX; cand++) if (legal_pair(D - cand, cand)) { S = cand; break; } }
    else S = V90_SYMS - Sr;
    K = D - S;
    if (S < 0 || !legal_pair(K, S)) return 0;
    c->rate = v90_rate_for_d(D); c->K = K; c->S = S; c->D = D; c->Sr = V90_SYMS - S; c->drn = D - 20;
    layout(c);
    return 1;
}

int v90_config_from_cp(int drn, int Sr, v90_cfg *c) { return v90_make_config(v90_rate_for_d(drn + 20), Sr, c); }

/* §Table 17: Phase 4's training constellation, its drn counted from 8 */
int v90_training_config(int drn, int Sr, v90_cfg *c)
{
    int D = drn + 8, S = V90_SYMS - Sr, K = D - S;
    if (K < 6 || K > V90_KT_MAX || S < S_MIN || S > S_MAX) return 0;
    c->rate = v90_rate_for_d(D); c->K = K; c->S = S; c->D = D; c->Sr = Sr; c->drn = drn;
    layout(c);
    return 1;
}

/* ---- constellations ----------------------------------------------------------------- */
void v90_mask_from(u8 *mask, const u8 *ucodes, int n)
{
    int k;
    memset(mask, 0, 16);
    for (k = 0; k < n; k++) mask[ucodes[k] >> 3] |= (u8)(1 << (ucodes[k] & 7));
}

void v90_mask_range(u8 *mask, int min)
{
    int u;
    if (min < 0) min = 0;
    if (min > V90_UCODES - 1) min = V90_UCODES - 1;
    memset(mask, 0, 16);
    for (u = min; u < V90_UCODES; u++) mask[u >> 3] |= (u8)(1 << (u & 7));
}

/* buildConstellation: labels loudest first; the slicer reads the levels as they arrive */
void v90_cons_build(v90_cons *c, const u8 *mask, const double *arrived)
{
    int u, k, j;
    c->M = 0;
    for (u = 0; u < V90_UCODES; u++) c->label[u] = -1;
    for (u = V90_UCODES - 1; u >= 0; u--) if (mask[u >> 3] & (1 << (u & 7))) {
        c->label[u] = (short)c->M;
        c->members[c->M++] = (u8)u;
    }
    for (k = 0; k < c->M; k++) {
        v90_am a;
        a.u = c->members[k]; a.l = (u8)k; a.mag = arrived ? arrived[a.u] : (double)V90_MAG[a.u];
        for (j = k; j > 0 && c->asc[j - 1].mag > a.mag; j--) c->asc[j] = c->asc[j - 1];   /* stable */
        c->asc[j] = a;
    }
    c->dmin = c->M ? 2 * c->asc[0].mag : 0;
    for (k = 1; k < c->M; k++) c->dmin = SM_MIN(c->dmin, c->asc[k].mag - c->asc[k - 1].mag);
}

static int slice_level(const v90_cons *C, double value, int *positive, double *err)
{
    double mag = fabs(value);
    int lo = 0, hi = C->M - 1, best;
    *positive = value >= 0;
    while (lo < hi) {
        int mid = (lo + hi) >> 1;
        if (C->asc[mid].mag < mag) lo = mid + 1; else hi = mid;
    }
    best = lo;
    if (lo > 0 && fabs(C->asc[lo - 1].mag - mag) <= fabs(C->asc[lo].mag - mag)) best = lo - 1;
    *err = mag - C->asc[best].mag;
    return C->asc[best].l;
}

double v90_quant_coef(double v)
{
    double q = JSROUND(v * 64);
    if (q > 127) q = 127;
    if (q < -128) q = -128;
    return q / 64;
}

/* ---- the spectral shaper (§5.4.5) ------------------------------------------------------ */
enum { RULE_A, RULE_B, RULE_C, RULE_D };
static const int ALLOWED[2][2] = { { RULE_A, RULE_B }, { RULE_C, RULE_D } };
static const int NEXT_STATE[4] = { 0, 1, 0, 1 };

static void apply_rule(const u8 *in, int n, int rule, u8 *out)
{
    int k;
    for (k = 0; k < n; k++) {
        out[k] = in[k];
        if (rule == RULE_B) out[k] = !out[k];
        else if (rule == RULE_C && k % 2 == 0) out[k] = !out[k];
        else if (rule == RULE_D && k % 2 == 1) out[k] = !out[k];
    }
}

static double shaper_step(v90_shaper *f, double x)
{
    double y = x - f->b1 * f->x + f->a1 * f->y;
    double v = y - f->b2 * f->y + f->a2 * f->v;
    f->x = x; f->y = y; f->v = v;
    return v * v;
}

static void shaper_reset(v90_coder *c)
{
    c->f.a1 = v90_quant_coef(c->coefs.a1); c->f.b1 = v90_quant_coef(c->coefs.b1);
    c->f.a2 = v90_quant_coef(c->coefs.a2); c->f.b2 = v90_quant_coef(c->coefs.b2);
    c->f.x = c->f.y = c->f.v = 0;
}

void v90_coder_init(v90_coder *c, const v90_cfg *cfg, const v90_cons *const *C6, const v90_coefs *co,
                    int lookahead, const i32 *mag)
{
    int k;
    c->cfg = *cfg;
    for (k = 0; k < 6; k++) c->C[k] = *C6[k];
    if (co) c->coefs = *co; else { c->coefs.a1 = 0; c->coefs.b1 = -1; c->coefs.a2 = 0; c->coefs.b2 = 0; }
    c->mag = mag ? mag : V90_MAG;
    c->lookahead = lookahead < 0 ? 0 : lookahead > 3 ? 3 : lookahead;
    v90_coder_reset(c);
}

void v90_coder_reset(v90_coder *c)
{
    c->txSign = c->rxSign = c->txState = 0;
    shaper_reset(c);
    c->npend = 0; c->dfHead = c->dfTail = 0;
    c->txOdd = 0; c->haveTxT = 0; c->rxOdd = 0; c->haveRxT = 0;
}

static double branch_cost(v90_coder *c, int idx, int depth, int rule, const v90_shaper *filter)
{
    const v90_sf *sf = &c->pend[idx];
    const v90_df *df = &c->df[sf->df % V90_DONE];
    v90_shaper f = *filter;
    u8 s[6];
    double cost = 0, best = HUGE_VAL;
    int k, ns, r;
    apply_rule(sf->init, sf->width, rule, s);
    for (k = 0; k < sf->width; k++) {
        int pos = sf->slot * sf->width + k;
        cost += shaper_step(&f, s[k] ? (double)df->mags[pos] : -(double)df->mags[pos]);
    }
    ns = NEXT_STATE[rule];
    if (idx + 1 >= depth) return cost;
    for (r = 0; r < 2; r++) best = SM_MIN(best, branch_cost(c, idx + 1, depth, ALLOWED[ns][r], &f));
    return cost + best;
}

/* commit the oldest shaping frames whose rule the lookahead has settled */
static void commit(v90_coder *c)
{
    while (c->npend > c->lookahead) {
        int depth = SM_MIN(c->npend, c->lookahead + 1), r, bestRule = RULE_A, k;
        double bestCost = HUGE_VAL;
        v90_sf sf;
        v90_df *df;
        u8 s[6];
        for (r = 0; r < 2; r++) {
            double cost = branch_cost(c, 0, depth, ALLOWED[c->txState][r], &c->f);
            if (cost < bestCost) { bestCost = cost; bestRule = ALLOWED[c->txState][r]; }
        }
        sf = c->pend[0];
        memmove(c->pend, c->pend + 1, sizeof(v90_sf) * (size_t)(--c->npend));
        df = &c->df[sf.df % V90_DONE];
        apply_rule(sf.init, sf.width, bestRule, s);
        for (k = 0; k < sf.width; k++) {
            int pos = sf.slot * sf.width + k;
            df->signs[pos] = s[k];
            shaper_step(&c->f, s[k] ? (double)df->mags[pos] : -(double)df->mags[pos]);
        }
        df->remaining--;
        c->txState = NEXT_STATE[bestRule];
    }
}

static int pop_done(v90_coder *c, i32 *out)
{
    v90_df *f;
    int i;
    if (c->dfHead == c->dfTail || c->df[c->dfHead % V90_DONE].remaining != 0) return 0;
    f = &c->df[c->dfHead++ % V90_DONE];
    for (i = 0; i < 6; i++) out[i] = f->signs[i] ? f->mags[i] : -f->mags[i];
    return 1;
}

int v90_encode(v90_coder *c, const u8 *bits, i32 *out)
{
    const v90_cfg *g = &c->cfg;
    double R = 0;
    i32 mags[6];
    int i, j, k;
    for (i = 0; i < g->K; i++) if (bits[g->S + i]) R += ldexp(1.0, i);
    for (i = 0; i < 6; i++) {
        double M = c->C[i].M, kk = fmod(R, M);
        mags[i] = c->mag[c->C[i].members[(int)kk]];
        R = (R - kk) / M;
    }
    if (g->Sr == 0) {
        int prev = c->txSign;
        for (i = 0; i < 6; i++) { prev = (bits[i] ? 1 : 0) ^ prev; out[i] = prev ? mags[i] : -mags[i]; }
        c->txSign = prev;
        return 1;
    }
    {
        v90_df *df = &c->df[c->dfTail % V90_DONE];
        i32 id = c->dfTail++;
        for (i = 0; i < 6; i++) { df->mags[i] = mags[i]; df->signs[i] = 1; }
        df->remaining = g->frames;
        for (j = 0; j < g->frames; j++) {
            u8 p[6];
            v90_sf *sf = &c->pend[c->npend++];
            memset(p, 0, sizeof p);
            for (k = 1; k < g->width; k++) p[k] = (u8)(bits[j * g->dpf + (k - 1)] != 0);
            for (k = 1; k < g->width; k += 2) { p[k] = (u8)(p[k] != c->txOdd); c->txOdd = p[k]; }
            for (k = 0; k < g->width; k++) sf->init[k] = (u8)(p[k] != (c->haveTxT ? c->txT[k] : 0));
            memcpy(c->txT, sf->init, 6); c->haveTxT = 1;
            sf->df = id; sf->slot = j; sf->width = g->width;
        }
    }
    commit(c);
    return pop_done(c, out);
}

int v90_flush(v90_coder *c, i32 *out, int max)
{
    int saved = c->lookahead, n = 0;
    c->lookahead = 0;
    commit(c);
    while (n + 6 <= max && pop_done(c, out + n)) n += 6;
    c->lookahead = saved;
    return n;
}

void v90_decode(v90_coder *c, const i32 *v, u8 *bits)
{
    const v90_cfg *g = &c->cfg;
    int labels[6], signs[6], i, j, k;
    double e = 0, R0 = 0;
    for (i = 0; i < 6; i++) {
        double err;
        labels[i] = slice_level(&c->C[i], (double)v[i], &signs[i], &err);
        e += err * err;
    }
    c->frameErr = e;
    memset(bits, 0, (size_t)g->D);
    if (g->Sr == 0) {
        int prev = c->rxSign;
        for (i = 0; i < g->S; i++) { int d = signs[i] ? 1 : 0; bits[i] = (u8)(d ^ prev); prev = d; }
        c->rxSign = prev;
    } else {
        for (j = 0; j < g->frames; j++) {
            u8 t[6] = {0}, p[6] = {0};
            int off;
            for (k = 0; k < g->width; k++) {
                t[k] = (u8)signs[j * g->width + k];
                p[k] = (u8)(t[k] != (c->haveRxT ? c->rxT[k] : 0));
            }
            memcpy(c->rxT, t, 6); c->haveRxT = 1;
            off = p[0];
            for (k = 1; k < g->width; k++) {
                int bit;
                if (k % 2 == 1) bit = ((p[k] != (k == 1 ? c->rxOdd : p[k - 2])) != (k == 1 ? off : 0));
                else bit = p[k] != off;
                bits[j * g->dpf + (k - 1)] = (u8)bit;
            }
            c->rxOdd = p[g->width % 2 == 0 ? g->width - 1 : g->width - 2];
        }
    }
    for (i = 5; i >= 0; i--) R0 = R0 * c->C[i].M + labels[i];
    for (i = 0; i < g->K; i++) bits[g->S + i] = (u8)fmod(floor(ldexp(R0, -i)), 2.0);
}

/* ---- V90Dil.js ----------------------------------------------------------------------- */
#define INTERVALS 6
#define LOUDEST 0.3
#define NOISE_FLOOR (2.0 / 32768)
#define FINITE(x) ((x) < HUGE_VAL && (x) > -HUGE_VAL)
static const i32 POWER_LIMITS[32] = {
    15124, 14276, 13480, 12724, 12012, 11340, 10708, 10108, 9544, 9008, 8504, 8028, 7580, 7156, 6756, 6380, 6020,
    5684, 5368, 5068, 4784, 4516, 4264, 4024, 3800, 3588, 3388, 3196, 3020, 2852, 2692, 2540
};
static const int CHORD_ORDER[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

i32 v90_linear(int alaw, int u)
{
    i32 chord = u >> 4, step = u & 15;
    if (!alaw) return 4 * (((2 * step + 33) << chord) - 33);
    return u < 32 ? 16L * u + 8 : ((2 * step + 33) << (chord - 1)) * 8;
}
static double level(int alaw, int u) { return v90_linear(alaw, u) / 32768.0; }

void v90_dil_design(int alaw, int uinfo, v90_dil *d)
{
    int r = 0x41, i, c, first, u, k, len[8], more;
    u8 by[8][16];
    memset(d, 0, sizeof *d);
    d->lsp = d->ltp = (V90_DIL_H + 1) * INTERVALS;
    for (i = 0; i < d->lsp; i++) {
        int b = ((r >> 6) ^ r) & 1;
        r = ((r << 1) | b) & 0x7f;
        d->sp[i] = (u8)b;
        d->tp[i] = (u8)(i >= INTERVALS);
    }
    for (c = 0; c < 8; c++) {
        len[c] = 0;
        for (first = 0; first < 3; first++)
            for (u = c * 16 + first; u < c * 16 + 16; u += 3)
                if (u != uinfo && level(alaw, u) <= LOUDEST) by[c][len[c]++] = (u8)u;
    }
    for (k = 0, more = 1; more; k++) {
        more = 0;
        for (c = 0; c < 8; c++) if (k < len[c]) more = 1;
        if (!more) break;
        for (i = 0; i < 8; i++) if (k < len[CHORD_ORDER[i]]) d->ucodes[d->n++] = by[CHORD_ORDER[i]][k];
    }
    for (i = 0; i < 8; i++) { d->h[i] = V90_DIL_H; d->ref[i] = uinfo; }
}

void v90_analysis_feed(v90_analysis *a, int ucode, int positive, int interval, double value)
{
    double v = positive ? value : -value;
    int i = interval % INTERVALS, u = ucode % V90_UCODES;
    a->sum[i][u] += v; a->sq[i][u] += v * v; a->count[i][u]++;
}

void v90_analysis_route(const v90_analysis *a, v90_route *r)
{
    int u, i;
    memset(r, 0, sizeof *r);
    for (u = 0; u < V90_UCODES; u++) {
        double variance = 0, degrees = 0;
        for (i = 0; i < INTERVALS; i++) {
            u32 n = a->count[i][u];
            double mean;
            if (!n) continue;
            mean = a->sum[i][u] / n;
            r->levels[i][u] = mean;
            variance += a->sq[i][u] - n * mean * mean;
            degrees += SM_MAX(0.0, (double)n - 1);
        }
        r->spread[u] = degrees > 0 ? sqrt(SM_MAX(0.0, variance) / degrees) : HUGE_VAL;
        for (i = 0; i < INTERVALS; i++) r->readings[i][u] = a->count[i][u];
    }
}

static void sort_asc(double *x, int n)
{
    int k, j;
    for (k = 1; k < n; k++) { double v = x[k]; for (j = k; j > 0 && x[j - 1] > v; j--) x[j] = x[j - 1]; x[j] = v; }
}

static double route_noise(const v90_route *r)
{
    double s[V90_UCODES];
    int n = 0, u;
    for (u = 0; u < V90_UCODES; u++) if (FINITE(r->spread[u])) s[n++] = r->spread[u];
    sort_asc(s, n);
    return n ? SM_MAX(NOISE_FLOOR, s[n >> 1]) : HUGE_VAL;
}

static double route_noise_at(const v90_route *r, int alaw, double rms)
{
    double px[V90_UCODES], py[V90_UCODES], mx = 0, my = 0, sxx = 0, sxy = 0, slope, floor_;
    int n = 0, u, k;
    for (u = 0; u < V90_UCODES; u++) if (FINITE(r->spread[u]) && level(alaw, u) <= LOUDEST) {
        px[n] = level(alaw, u) * level(alaw, u); py[n] = r->spread[u] * r->spread[u]; n++;
    }
    if (n < 2) return route_noise(r);
    for (k = 0; k < n; k++) mx += px[k];
    mx /= n;
    for (k = 0; k < n; k++) my += py[k];
    my /= n;
    for (k = 0; k < n; k++) { sxx += (px[k] - mx) * (px[k] - mx); sxy += (px[k] - mx) * (py[k] - my); }
    slope = sxx > 0 ? SM_MAX(0.0, sxy / sxx) : 0;
    floor_ = SM_MAX(0.0, my - slope * mx);
    return SM_MAX(sqrt(floor_ + slope * rms * rms), route_noise(r));
}

/* the levels of interval i a slicer can tell apart at this spacing, quietest first */
static int ladder(const v90_route *r, int alaw, int i, double spacing, u8 *chosen)
{
    u8 order[V90_UCODES], levels[V90_UCODES];
    int n = 0, nl = 0, nc = 0, u, k, j;
    double bottom = -HUGE_VAL;
    const double *lv = r->levels[i];
    for (u = 0; u < V90_UCODES; u++) if (r->readings[i][u] > 0 && 2 * r->spread[u] <= spacing) {
        for (j = n; j > 0 && lv[order[j - 1]] > lv[u]; j--) order[j] = order[j - 1];
        order[j] = (u8)u; n++;
    }
    for (k = 0; k < n; k++) {
        u = order[k];
        if (nl && lv[u] - bottom < 0.3 * spacing) {
            int last = levels[nl - 1];
            if (fabs(lv[u] - level(alaw, u)) < fabs(lv[last] - level(alaw, last))) levels[nl - 1] = (u8)u;
        } else { bottom = lv[u]; levels[nl++] = (u8)u; }
    }
    for (k = 0; k < nl; k++) {
        u = levels[k];
        if (2 * lv[u] < spacing) continue;
        if (!nc || lv[u] - lv[chosen[nc - 1]] >= spacing) chosen[nc++] = (u8)u;
    }
    return nc;
}

static int fits_with_room(const int *sizes, int k)
{
    double p = 1;
    int i;
    for (i = 0; i < INTERVALS; i++) p *= sizes[i];
    return k < 120 && p * 4 >= 5 * sm_pow(2.0, k);
}

static double average_power(int alaw, const u8 (*sets)[128], const int *size, int k)
{
    double total, r, a = 1, power = 0;
    int s, j;
    if (k >= 52) return HUGE_VAL;
    for (s = 0; s < INTERVALS; s++) if (!size[s]) return HUGE_VAL;
    total = sm_pow(2.0, k); r = total - 1;
    for (s = 0; s < INTERVALS; s++) {
        double m = size[s], ki = fmod(r, m), next = floor(r / m);
        u8 pts[128];
        int q;
        for (j = 0; j < size[s]; j++) {     /* loudest Ucode first */
            u8 v = sets[s][j];
            for (q = j; q > 0 && pts[q - 1] < v; q--) pts[q] = pts[q - 1];
            pts[q] = v;
        }
        for (j = 0; j < size[s]; j++) {
            double n = j < ki ? a * (next + 1) : j == ki ? total - a * (r - next) : a * next;
            double l = v90_linear(alaw, pts[j]);
            power += l * l * n;
        }
        r = next; a *= m;
    }
    return power / (INTERVALS * total);
}

typedef struct { u8 lad[INTERVALS][128]; int len[INTERVALS]; } ladders;

static int quietest(const v90_route *r, int alaw, int k, double spacing, double limit, ladders *L, int *size)
{
    int i;
    double even = ceil(sm_pow(2.0, k / (double)INTERVALS) - 1e-9);
    for (i = 0; i < INTERVALS; i++) {
        L->len[i] = ladder(r, alaw, i, spacing, L->lad[i]);
        size[i] = (int)SM_MIN(even, (double)L->len[i]);
    }
    while (!fits_with_room(size, k)) {
        int cheapest = -1;
        for (i = 0; i < INTERVALS; i++) {
            if (size[i] >= L->len[i]) continue;
            if (cheapest < 0 || r->levels[i][L->lad[i][size[i]]] < r->levels[cheapest][L->lad[cheapest][size[cheapest]]]) cheapest = i;
        }
        if (cheapest < 0) return 0;
        size[cheapest]++;
    }
    return average_power(alaw, (const u8 (*)[128])L->lad, size, k) <= limit;
}

static int widest(const v90_route *r, int alaw, int k, double least, double limit, v90_choice_part *out)
{
    double noise = route_noise_at(r, alaw, sqrt(limit) / 32768), low = least, high = 64 * least;
    ladders L;
    int size[INTERVALS], n, i;
    if (!quietest(r, alaw, k, least * noise, limit, &L, size)) return 0;
    for (i = 0; i < INTERVALS; i++) { out->size[i] = size[i]; memcpy(out->set[i], L.lad[i], (size_t)size[i]); }
    for (n = 0; n < 24; n++) {
        double mid = 0.5 * (low + high);
        if (quietest(r, alaw, k, mid * noise, limit, &L, size)) {
            for (i = 0; i < INTERVALS; i++) { out->size[i] = size[i]; memcpy(out->set[i], L.lad[i], (size_t)size[i]); }
            low = mid;
        } else high = mid;
    }
    return 1;
}

/* choose: the fastest data constellations the route carries, and Phase 4's training ones */
int v90_dil_choose(const v90_route *r, int alaw, int maxPower, int (*enabled)(void *, int), void *ctx, v90_choice *out)
{
    int mp = maxPower < 0 ? 0 : maxPower > 31 ? 31 : maxPower, k, s = 6, haveData = 0, haveTrain = 0;
    double limit = (double)POWER_LIMITS[mp] * POWER_LIMITS[mp], dataPower;
    v90_choice_part *part = SM_NEW(v90_choice_part);
    for (k = SM_MIN(39, 42 - s); k >= 21 - s && !haveData; k--) {
        if (!enabled(ctx, k + s - 20)) continue;
        if (widest(r, alaw, k, V90_SPACING, limit, &out->data)) { out->data.K = k; out->data.drn = k + s - 20; haveData = 1; }
    }
    if (!haveData) { free(part); return 0; }
    dataPower = average_power(alaw, (const u8 (*)[128])out->data.set, out->data.size, out->data.K);
    for (k = 24; k >= 6 && !haveTrain; k--)
        if (widest(r, alaw, k, 2 * V90_SPACING, limit, part) &&
            2 * average_power(alaw, (const u8 (*)[128])part->set, part->size, k) >= dataPower) {
            out->training = *part; out->training.K = k; out->training.drn = k + s - 8; haveTrain = 1;
        }
    for (k = 24; k >= 6 && !haveTrain; k--)
        if (widest(r, alaw, k, 2 * V90_SPACING, limit, part)) {
            out->training = *part; out->training.K = k; out->training.drn = k + s - 8; haveTrain = 1;
        }
    free(part);
    return haveTrain;
}

/* ---- V90Phase2.js: Tables 13 and 10 -------------------------------------------------- */
const v34_infospec V90_INFO0D = {
    "INFO0d", 62, { { 0, 3 }, { 58, 61 } }, 4, { 42, 57 }, { 12, 41 }, -1, I0D_ACK, I0D_N,
    { { 12, 12, 0 }, { 13, 13, 0 }, { 14, 14, 0 }, { 15, 15, 0 }, { 16, 16, 0 }, { 17, 17, 0 },
      { 18, 18, 0 }, { 19, 19, 0 }, { 20, 20, 0 }, { 21, 23, 0 }, { 24, 24, 0 }, { 25, 25, 0 },
      { 26, 27, 0 }, { 28, 28, 0 }, { 29, 32, 0 }, { 33, 37, 0 }, { 38, 38, 0 }, { 39, 39, 0 },
      { 40, 40, 0 }, { 41, 41, 0 } }
};
const v34_infospec V90_INFO1A = {
    "INFO1a(V.90)", 70, { { 0, 3 }, { 66, 69 } }, 4, { 50, 65 }, { 12, 49 }, I1V_MD, -1, I1V_N,
    { { 12, 17, 0 }, { 18, 24, 0 }, { 25, 31, 0 }, { 32, 33, 0 }, { 34, 36, 0 }, { 37, 39, 0 }, { 40, 49, 1 } }
};

/* ---- V90Phase3.js -------------------------------------------------------------------- */
#define GROUP 17
static const int JD_STARTS[3] = { 17, 34, 51 };
static double jd_rate(int n) { return JSROUND(28000 + n * (4000.0 / 3)); }
static int jd_rate_bit(int n) { return n < 16 ? 18 + n : 35 + (n - 16); }

void v90_jd_build(const double *rates, int nrates, int lookahead, u8 *bits)
{
    int k, n;
    bf_new_seq(bits, V90_JD_BITS, JD_STARTS, 3);
    for (k = 0; k < nrates; k++)
        for (n = 0; n < V90_JD_RATES; n++) if (fabs(jd_rate(n) - rates[k]) <= (4000.0 / 3) / 2) bits[jd_rate_bit(n)] = 1;
    bits[47] = 0; bits[48] = 0;
    bf_put(bits, 49, 50, (u32)SM_MAX(1, SM_MIN(3, lookahead)));
    bf_put(bits, 52, 67, bf_crc(bits, JD_STARTS, 3, BF_SYNC_BITS, 52, 0));
}

void v90_jd_parse(const u8 *bits, v90_jd *jd)
{
    int k, n;
    jd->sync = 1;
    for (k = 0; k < BF_SYNC_BITS; k++) if (bits[k] != 1) jd->sync = 0;
    jd->nrates = 0;
    for (n = 0; n < V90_JD_RATES; n++) if (bits[jd_rate_bit(n)]) jd->rates[jd->nrates++] = jd_rate(n);
    jd->crcOk = bf_get(bits, 52, 67) == bf_crc(bits, JD_STARTS, 3, BF_SYNC_BITS, 52, 0);
    jd->cpConst = bits[47]; jd->rrConst = bits[48];
    jd->lookahead = (int)bf_get(bits, 49, 50);
}

static int ceil_div(int a, int b) { return (a + b - 1) / b; }
static int dil_alpha(int lsp) { return ceil_div(lsp, 16) * GROUP; }
static int dil_beta(int lsp, int ltp) { return dil_alpha(lsp) + ceil_div(ltp, 16) * GROUP; }

int v90_dil_length(int lsp, int ltp, int n)
{
    int through = 205 + dil_beta(lsp, ltp) + ceil_div(n, 2) * GROUP;
    return through % 2 == 0 ? through : through + 1;
}

static int dil_starts(int len, int *out)
{
    int p, n = 0;
    for (p = BF_SYNC_BITS; p + GROUP <= len + GROUP - 1; p += GROUP) out[n++] = p;
    return n;
}

#define DIL_MAXSTARTS 160
int v90_dil_build(const v90_dil *d, u8 *bits)
{
    int alpha = dil_alpha(d->lsp), beta = dil_beta(d->lsp, d->ltp), len = v90_dil_length(d->lsp, d->ltp, d->n);
    int starts[DIL_MAXSTARTS], ns = dil_starts(len, starts), i, crcLo;
    bf_new_seq(bits, len, starts, ns);
    bf_put(bits, 18, 25, (u32)d->n);
    bf_put(bits, 35, 41, (u32)(d->lsp - 1));
    bf_put(bits, 43, 49, (u32)(d->ltp - 1));
    for (i = 0; i < d->lsp; i++) bits[52 + (i / 16) * GROUP + i % 16] = (u8)(d->sp[i] ? 1 : 0);
    for (i = 0; i < d->ltp; i++) bits[52 + alpha + (i / 16) * GROUP + i % 16] = (u8)(d->tp[i] ? 1 : 0);
    for (i = 0; i < 8; i++) { int lo = 52 + beta + (i / 2) * GROUP + (i % 2) * 8; bf_put(bits, lo, lo + 6, (u32)d->h[i]); }
    for (i = 0; i < 8; i++) { int lo = 120 + beta + (i / 2) * GROUP + (i % 2) * 8; bf_put(bits, lo, lo + 6, (u32)d->ref[i]); }
    for (i = 0; i < d->n; i++) { int lo = 188 + beta + (i / 2) * GROUP + (i % 2) * 8; bf_put(bits, lo, lo + 6, d->ucodes[i]); }
    crcLo = 188 + beta + ceil_div(d->n, 2) * GROUP;
    bf_put(bits, crcLo, crcLo + 15, bf_crc(bits, starts, ns, BF_SYNC_BITS, crcLo, 0));
    return len;
}

int v90_dil_parse(const u8 *bits, v90_dil *d, int *sync, int *crcOk)
{
    int alpha, beta, i, crcLo, starts[DIL_MAXSTARTS], ns;
    *sync = 1;
    for (i = 0; i < BF_SYNC_BITS; i++) if (bits[i] != 1) *sync = 0;
    d->n = (int)bf_get(bits, 18, 25);
    d->lsp = (int)bf_get(bits, 35, 41) + 1;
    d->ltp = (int)bf_get(bits, 43, 49) + 1;
    alpha = dil_alpha(d->lsp); beta = dil_beta(d->lsp, d->ltp);
    for (i = 0; i < d->lsp; i++) d->sp[i] = (u8)(bits[52 + (i / 16) * GROUP + i % 16] ? 1 : 0);
    for (i = 0; i < d->ltp; i++) d->tp[i] = (u8)(bits[52 + alpha + (i / 16) * GROUP + i % 16] ? 1 : 0);
    for (i = 0; i < 8; i++) { int lo = 52 + beta + (i / 2) * GROUP + (i % 2) * 8; d->h[i] = (int)bf_get(bits, lo, lo + 6); }
    for (i = 0; i < 8; i++) { int lo = 120 + beta + (i / 2) * GROUP + (i % 2) * 8; d->ref[i] = (int)bf_get(bits, lo, lo + 6); }
    for (i = 0; i < d->n; i++) { int lo = 188 + beta + (i / 2) * GROUP + (i % 2) * 8; d->ucodes[i] = (u8)bf_get(bits, lo, lo + 6); }
    crcLo = 188 + beta + ceil_div(d->n, 2) * GROUP;
    ns = dil_starts(v90_dil_length(d->lsp, d->ltp, d->n), starts);
    *crcOk = bf_get(bits, crcLo, crcLo + 15) == bf_crc(bits, starts, ns, BF_SYNC_BITS, crcLo, 0);
    return 1;
}

int v90_dil_seg_len(const v90_dil *d, int s) { return (d->h[d->ucodes[s] / 16] + 1) * V90_SYMS; }

void v90_dil_sym(const v90_dil *d, int s, int i, int *ucode, int *sign)
{
    int train = d->ucodes[s], c = train / 16;
    *sign = d->sp[i % d->lsp] ? 1 : -1;
    *ucode = d->tp[i % d->ltp] ? train : d->ref[c];
}

i32 v90_dil_count(const v90_dil *d)
{
    i32 t = 0; int s;
    for (s = 0; s < d->n; s++) t += v90_dil_seg_len(d, s);
    return t;
}

/* ---- V90Phase4.js -------------------------------------------------------------------- */
static void put_q16(u8 *bits, int lo, double v)
{
    double q = JSROUND(v * 64);
    if (q > 127) q = 127;
    if (q < -128) q = -128;
    bf_put(bits, lo, lo + 7, (u32)((long)q & 0xff));
}
static double get_q16(const u8 *bits, int lo)
{
    long v = (long)bf_get(bits, lo, lo + 7);
    if (v > 127) v -= 256;
    return v / 64.0;
}
static void put_q313(u8 *bits, int lo, double v)
{
    double q = JSROUND(v * 8192);
    if (q > 65535) q = 65535;
    if (q < 0) q = 0;
    bf_put(bits, lo, lo + 15, (u32)q);
}

int v90_up_rates_bits(const i32 *rates, int n)
{
    int m = 0, i, k;
    for (i = 0; i < 13; i++) for (k = 0; k < n; k++) if (rates[k] == (i + 2) * 2400L) m |= 1 << i;
    return m;
}

int v90_cp_length(int n) { return V90_CP_FIXED_END + n * V90_CP_CONST_BITS + GROUP + 3; }

static int cp_starts(int n, int *s)
{
    int k = 0, c, ch;
    for (c = 1; c <= 8; c++) s[k++] = 17 * c;
    for (c = 0; c < n; c++) for (ch = 0; ch < 8; ch++) s[k++] = V90_CP_FIXED_END + c * V90_CP_CONST_BITS + ch * GROUP;
    s[k++] = V90_CP_FIXED_END + n * V90_CP_CONST_BITS;
    return k;
}

int v90_cp_count(const u8 *bits, i32 nbits, i32 at)
{
    int hi = 0, i;
    if (at + V90_CP_FIXED_END > nbits) return -1;
    for (i = 0; i < 6; i++) {
        int lo = i < 4 ? 103 + i * 4 : 120 + (i - 4) * 4;
        int v = (int)bf_get(bits, (int)at + lo, (int)at + lo + 3);
        if (v > 5) return 0;
        hi = SM_MAX(hi, v);
    }
    return (hi + 1) * (bits[at + 128] ? 2 : 1);
}

u32 v90_cp_crc(const u8 *bits, int n, i32 at)
{
    int s[112], ns = cp_starts(n, s);
    return bf_crc(bits, s, ns, BF_SYNC_BITS, V90_CP_FIXED_END + n * V90_CP_CONST_BITS, (int)at);
}

int v90_cp_build(const v90_cp_opts *o, u8 *bits)
{
    int n = o->ncons, s[64], ns = cp_starts(n, s), len = v90_cp_length(n), i, c, ch, k, crcStart;
    bf_new_seq(bits, len, s, ns);
    bits[19] = (u8)(o->cpt ? 0 : 1);
    bf_put(bits, 20, 24, (u32)o->drn);
    bits[30] = (u8)(o->silent ? 1 : 0);
    bf_put(bits, 31, 32, (u32)o->Sr);
    bits[33] = (u8)(o->ack ? 1 : 0);
    bits[35] = (u8)(o->aLaw ? 1 : 0);
    for (i = 0; i < 13; i++) bits[36 + i] = (u8)((o->upRates >> i) & 1);
    bf_put(bits, 49, 50, (u32)o->ld);
    put_q313(bits, 52, o->trnRatio);
    put_q16(bits, 69, o->coefs.a1);
    put_q16(bits, 77, o->coefs.a2);
    put_q16(bits, 86, o->coefs.b1);
    put_q16(bits, 94, o->coefs.b2);
    for (i = 0; i < 4; i++) bf_put(bits, 103 + i * 4, 106 + i * 4, (u32)o->intervalIndex[i]);
    for (i = 0; i < 2; i++) bf_put(bits, 120 + i * 4, 123 + i * 4, (u32)o->intervalIndex[4 + i]);
    bits[128] = (u8)(o->differ ? 1 : 0);
    for (c = 0; c < n; c++) for (ch = 0; ch < 8; ch++) {
        int base = V90_CP_FIXED_END + c * V90_CP_CONST_BITS + ch * GROUP + 1;
        for (k = 0; k < 16; k++) { int u = ch * 16 + k; bits[base + k] = (u8)((o->cons[c][u >> 3] >> (u & 7)) & 1); }
    }
    crcStart = V90_CP_FIXED_END + n * V90_CP_CONST_BITS;
    bf_put(bits, crcStart + 1, crcStart + 16, v90_cp_crc(bits, n, 0));
    return len;
}

void v90_cp_parse(const u8 *bits, int n, v90_cp *cp)
{
    int crcStart = V90_CP_FIXED_END + n * V90_CP_CONST_BITS, i, c, ch, k;
    memset(cp, 0, sizeof *cp);
    cp->crcOk = v90_cp_crc(bits, n, 0) == bf_get(bits, crcStart + 1, crcStart + 16);
    cp->sync = 1;
    for (i = 0; i < 17; i++) if (bits[i] != 1) cp->sync = 0;
    cp->isCP = bits[19] == 1;
    cp->drn = (int)bf_get(bits, 20, 24);
    cp->silent = bits[30];
    cp->Sr = (int)bf_get(bits, 31, 32);
    cp->ack = bits[33]; cp->aLaw = bits[35];
    for (i = 0; i < 13; i++) if (bits[36 + i]) cp->upRates |= 1 << i;
    cp->ld = (int)bf_get(bits, 49, 50);
    cp->trnRatio = bf_get(bits, 52, 67) / 8192.0;
    cp->coefs.a1 = get_q16(bits, 69); cp->coefs.a2 = get_q16(bits, 77);
    cp->coefs.b1 = get_q16(bits, 86); cp->coefs.b2 = get_q16(bits, 94);
    for (i = 0; i < 4; i++) cp->intervalIndex[i] = (int)bf_get(bits, 103 + i * 4, 106 + i * 4);
    for (i = 0; i < 2; i++) cp->intervalIndex[4 + i] = (int)bf_get(bits, 120 + i * 4, 123 + i * 4);
    cp->differ = bits[128];
    cp->ncons = cp->differ && n % 2 == 0 ? n / 2 : n;
    if (cp->ncons > 6) cp->ncons = 6;
    for (c = 0; c < cp->ncons; c++) for (ch = 0; ch < 8; ch++) {
        int base = V90_CP_FIXED_END + c * V90_CP_CONST_BITS + ch * GROUP + 1;
        for (k = 0; k < 16; k++) if (bits[base + k]) { int u = ch * 16 + k; cp->cons[c][u >> 3] |= (u8)(1 << (u & 7)); }
    }
}

static const int MP_STARTS[4] = { 17, 34, 51, 68 };
int v90_mp_length(int D) { return ceil_div(86, D) * D; }
u32 v90_mp_crc(const u8 *bits, i32 at) { return bf_crc(bits, MP_STARTS, 4, BF_SYNC_BITS, V90_MP_CRC_START, (int)at); }

int v90_mp_build(int D, int drn, int ack, int upRates, u8 *bits)
{
    int len = v90_mp_length(D), i;
    bf_new_seq(bits, len, MP_STARTS, 4);
    bits[18] = 0;
    bf_put(bits, 24, 27, (u32)drn);
    bf_put(bits, 29, 30, 0);
    bits[31] = 0; bits[32] = 0;
    bits[33] = (u8)(ack ? 1 : 0);
    for (i = 0; i < 13; i++) bits[36 + i] = (u8)((upRates >> i) & 1);
    bf_put(bits, V90_MP_CRC_START + 1, V90_MP_CRC_START + 16, v90_mp_crc(bits, 0));
    return len;
}

void v90_mp_parse(const u8 *bits, v90_mp *mp)
{
    int i;
    memset(mp, 0, sizeof *mp);
    mp->crcOk = v90_mp_crc(bits, 0) == bf_get(bits, V90_MP_CRC_START + 1, V90_MP_CRC_START + 16);
    mp->sync = 1;
    for (i = 0; i < 17; i++) if (bits[i] != 1) mp->sync = 0;
    mp->type = bits[18]; mp->drn = (int)bf_get(bits, 24, 27); mp->trellis = (int)bf_get(bits, 29, 30);
    mp->nonlinear = bits[31]; mp->expandedShaping = bits[32]; mp->ack = bits[33];
    for (i = 0; i < 13; i++) if (bits[36 + i]) mp->upRates |= 1 << i;
}

const u8 V90_R_SIGNS[6] = { 1, 1, 1, 0, 0, 0 };
const u8 V90_RBAR_SIGNS[6] = { 0, 0, 0, 1, 1, 1 };

i32 v90_find(const u8 *bits, i32 nbits, i32 from, i32 len, int sync, v90_accept acc, void *ctx, i32 *scanned)
{
    i32 i = from < 0 ? 0 : from;
    for (; i + len <= nbits; i++) {
        int k, ones = 1, r;
        if (bits[i + sync] != 0) continue;
        for (k = 0; k < sync; k++) if (bits[i + k] != 1) { ones = 0; break; }
        if (!ones) continue;
        r = acc(ctx, bits, nbits, i);
        if (r == 1) { *scanned = i; return i; }
        if (r < 0) { *scanned = i; return -1; }
    }
    *scanned = i;
    return -1;
}
