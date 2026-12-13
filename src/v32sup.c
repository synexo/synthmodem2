/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * V.32 family support: SymbolEqualizer.js, V32Startup.js, V32Preface.js, and
 * Resync.js.  The resync's loss watch and dense search are adapted from
 * BinModem <https://github.com/CasualArclamp/BinModem>,
 * crates/dsp/src/qam/resync.rs and qam/mod.rs: GPL-3.0-or-later, see NOTICE.
 */
#include "v32int.h"

/* ---- SymbolEqualizer.js ------------------------------------------------------ */
void sm_symeq_init(sm_symeq *q)
{
    memset(q, 0, sizeof *q);
    q->w[2 * 2 * SEQ_L] = 1;
}

const double *sm_symeq_run(sm_symeq *q, seq_get_fn get, void *ctx)
{
    double *x = q->x, *w = q->w, yi = 0, yq = 0, a[2];
    int j = 0, m, k;
    for (m = -SEQ_L; m <= SEQ_L; m++) {
        get(ctx, m, 0, a); x[j++] = a[0]; x[j++] = a[1];
        if (m < SEQ_L) { get(ctx, m, 1, a); x[j++] = a[0]; x[j++] = a[1]; }
    }
    for (k = 0; k < 2 * SEQ_N; k += 2) {
        yi += w[k] * x[k] - w[k + 1] * x[k + 1];
        yq += w[k] * x[k + 1] + w[k + 1] * x[k];
    }
    q->y[0] = yi; q->y[1] = yq;
    return q->y;
}

void sm_symeq_update(sm_symeq *q, double ti, double tq, double mu)
{
    double *x = q->x, *w = q->w, ei = ti - q->y[0], eq = tq - q->y[1], p = 1e-12, g;
    int k;
    for (k = 0; k < 2 * SEQ_N; k++) p += x[k] * x[k];
    g = mu / p;
    for (k = 0; k < 2 * SEQ_N; k += 2) {
        w[k] += g * (ei * x[k] + eq * x[k + 1]);
        w[k + 1] += g * (eq * x[k] - ei * x[k + 1]);
    }
}

/* ---- V32Startup.js ---------------------------------------------------------- */
const int V32_ROT_I[4] = { -3, 1, 3, -1 };
const int V32_ROT_Q[4] = { -1, -3, 1, 3 };
const int V32_Y_OF_ROT[4] = { 0, 1, 3, 2 };
const int V32_PHASE_CHANGE[4] = { 1, 0, 2, 3 };
const int V32_CHANGE_TO_DIBIT[4] = { 1, 0, 2, 3 };
static const int TRN_TABLE[4] = { ROT_A, ROT_B, ROT_D, ROT_C };

int v32_trn_rotation(i32 index, int b1, int b2)
{
    b1 &= 1; b2 &= 1;
    if (index < V32_TRN_ABS) return b1 ? ROT_C : ROT_A;
    return TRN_TABLE[(b1 << 1) | b2];
}

/* trnAxis: TRN's first 256 states lie on one axis (A or C); returns 1 with
 * the A reference when the symbols read so. */
int v32_trn_axis(const double (*s)[2], int n, double *out)
{
    double p = 0, zr = 0, zi = 0, th, u0, u1, m = 0, proj[64], sg;
    int flips = 0, neg = 0, j;
    for (j = 0; j < n; j++) {
        double i = s[j][0], q = s[j][1];
        p += i * i + q * q; zr += i * i - q * q; zi += 2 * i * q;
    }
    if (p < 1e-12 || sm_hypot(zr, zi) < 0.8 * p) return 0;
    th = atan2(zi, zr) / 2; u0 = cos(th); u1 = sin(th);
    for (j = 0; j < n; j++) proj[j] = s[j][0] * u0 + s[j][1] * u1;
    for (j = 0; j < n; j++) {
        m += fabs(proj[j]);
        if (proj[j] < 0) neg++;
        if (j && (proj[j] < 0) != (proj[j - 1] < 0)) flips++;
    }
    m /= n;
    if (neg < 2 || neg > n - 2 || flips >= n - 2) return 0;
    for (j = 0; j < n; j++) if (fabs(proj[j]) < 0.4 * m) return 0;
    sg = proj[0] < 0 ? -1 : 1;
    out[0] = sg * m * u0; out[1] = sg * m * u1;
    return 1;
}

static const i32 RATE_BPS[6] = { 2400, 4800, 7200, 9600, 12000, 14400 };
i32 v32_rate_bps(int bit) { int k; for (k = 0; k < 6; k++) if (bit == (1 << k)) return RATE_BPS[k]; return 0; }
int v32_rate_bit(i32 bps) { int k; for (k = 0; k < 6; k++) if (bps == RATE_BPS[k]) return 1 << k; return 0; }
int v32_rate_top(int set) { int k; for (k = 5; k >= 0; k--) if (set & (1 << k)) return 1 << k; return 0; }

static const signed char TABLE6[16] = { 0, 0, 0, 0, -1, -1, -1, 1, -1, 0, 0, 1, 0, 0, 0, 1 };
static const signed char TABLE5[16] = { 0, 0, 0, 0, 1, -1, -1, 1, 1, -1, -1, 1, -1, 0, 0, 1 };
const v32_codec V32_RATES = { TABLE6, V32R_2400 | V32R_4800 | V32R_9600, { 4, 5, -1, 6, -1, -1 } };
const v32_codec V32BIS_RATES = { TABLE5, V32R_4800 | V32R_7200 | V32R_9600 | V32R_12000 | V32R_14400,
                                 { -1, 5, 9, 6, 10, 12 } };
static const int SYNC_POS[3] = { 7, 11, 15 };

void v32_codec_build(const v32_codec *c, int set, int e_seq, u8 *bits)
{
    int k;
    for (k = 0; k < 16; k++) bits[k] = (u8)(c->tmpl[k] < 0 ? 0 : c->tmpl[k]);
    for (k = 0; k < 4; k++) bits[k] = (u8)(e_seq ? 1 : 0);
    for (k = 0; k < 6; k++) if ((set & (1 << k)) && c->pos[k] >= 0) bits[(int)c->pos[k]] = 1;
}

int v32_codec_kind(const v32_codec *c, const u8 *bits)
{
    int k;
    for (k = 0; k < 3; k++) if (bits[SYNC_POS[k]] != c->tmpl[SYNC_POS[k]]) return 0;
    if (!bits[0] && !bits[1] && !bits[2] && !bits[3]) return 1;
    if (bits[0] && bits[1] && bits[2] && bits[3]) return 2;
    return 0;
}

int v32_codec_decode(const v32_codec *c, const u8 *bits)
{
    int k, set = 0;
    for (k = 0; k < 6; k++) if ((c->rates & (1 << k)) && bits[(int)c->pos[k]] == 1) set |= 1 << k;
    return set;
}

void v32_framer_init(v32_framer *f, const v32_codec *c)
{
    memset(f, 0, sizeof *f);
    f->codec = c;
}

static int popcount6(int s) { int n = 0; while (s) { n += s & 1; s >>= 1; } return n; }

int v32_framer_push(v32_framer *f, int bit, v32_hit *hit)
{
    int b = bit & 1, k, kind;
    if (f->locked) {
        f->group[f->ngroup++] = (u8)b;
        if (f->ngroup < 16) return 0;
        f->ngroup = 0;
        kind = v32_codec_kind(f->codec, f->group);
        if (!kind) { f->have_last = 0; f->misses++; return 0; }
        f->misses = 0;
        if (kind == 1) {
            int had = f->have_last, same = had && !memcmp(f->last, f->group, 16);
            memcpy(f->last, f->group, 16); f->have_last = 1;
            if (!same) return 0;
        }
        hit->kind = kind; memcpy(hit->bits, f->group, 16);
        hit->advertised = v32_codec_decode(f->codec, f->group);
        hit->best = v32_rate_bps(v32_rate_top(hit->advertised));
        if (kind == 2 && popcount6(hit->advertised) != 1) { f->have_last = 0; return 0; }
        return 1;
    }
    if (f->nhist == 32) { memmove(f->hist, f->hist + 1, 31); f->nhist--; }
    f->hist[f->nhist++] = (u8)b;
    if (f->nhist < 32) return 0;
    for (k = 0; k < 16; k++) if (f->hist[k] != f->hist[16 + k]) return 0;
    if (v32_codec_kind(f->codec, f->hist + 16) != 1) return 0;
    f->locked = 1; f->ngroup = 0; f->nhist = 0;
    memcpy(f->last, f->hist + 16, 16); f->have_last = 1;
    hit->kind = 1; memcpy(hit->bits, f->last, 16);
    hit->advertised = v32_codec_decode(f->codec, f->last);
    hit->best = v32_rate_bps(v32_rate_top(hit->advertised));
    return 1;
}

int v32_ddec_bits(v32_ddec *d, int rot, int *b)
{
    int r = rot & 3, change, dd;
    if (d->prev < 0) { d->prev = r; return 0; }
    change = (r - d->prev + 4) & 3;
    d->prev = r;
    dd = V32_CHANGE_TO_DIBIT[change];
    b[0] = (dd >> 1) & 1; b[1] = dd & 1;
    return 1;
}

/* ---- V32Preface.js ---------------------------------------------------------- */
#define LEVEL_A 0.02
#define PF_FLOOR 1e-3
#define STAND 0.3
#define SIDE_STAND 0.2
#define TONE_STAND 0.8
#define RESPONSE 64
#define ECHO_GUARD 8
#define HEARD 64
#define AA_HEARD 192
#define ANSWER_TONE_S 1.0
#define ANSWER_GAP 160
#define TONE_GONE 8
#define REFRACTORY 16
#define DROP 4
#define DROP_HOLD 8
#define RETRAIN_CLEAR 0.3

static void tone_init(pf_tone *t, double freq)
{
    memset(t, 0, sizeof *t);
    t->w = 2 * SM_PI * freq / SR;
    t->n = -1;
}

static void tone_push(pf_tone *t, double x, i32 n)
{
    double ph = t->w * n, mr = x * cos(ph), mi = -x * sin(ph);
    int h;
    t->sr += mr - t->br[t->at]; t->si += mi - t->bi[t->at];
    t->br[t->at] = mr; t->bi[t->at] = mi;
    t->at = (t->at + 1) % PF_MA_LEN;
    t->zr = 2 * t->sr / PF_MA_LEN; t->zi = 2 * t->si / PF_MA_LEN;
    t->n = n;
    h = (int)(n % (PF_LAG + 1));
    t->hr[h] = t->zr; t->hi[h] = t->zi;
    if (t->filled < PF_LAG + 1) t->filled++;
}

static double tone_amp(const pf_tone *t) { return sm_hypot(t->zr, t->zi); }

/* A phase reversal in the last LAG samples: 1 with its line instant. */
static int tone_reversal(const pf_tone *t, double min_amp, double *at)
{
    int p, h;
    double pr, pi, pm, zm, prev;
    i32 m;
    if (t->filled < PF_LAG + 1) return 0;
    p = (int)((t->n - PF_LAG) % (PF_LAG + 1));
    pr = t->hr[p]; pi = t->hi[p];
    pm = sm_hypot(pr, pi); zm = tone_amp(t);
    if (pm < min_amp || zm < min_amp) return 0;
    if (t->zr * pr + t->zi * pi > -0.5 * pm * zm) return 0;
    prev = pm * pm;
    for (m = t->n - PF_LAG + 1; m <= t->n; m++) {
        double proj;
        h = (int)(m % (PF_LAG + 1));
        proj = t->hr[h] * pr + t->hi[h] * pi;
        if (proj <= 0) { *at = m - 1 + prev / (prev - proj) - (PF_MA_LEN - 1) / 2.0; return 1; }
        prev = proj;
    }
    *at = t->n - (PF_MA_LEN - 1) / 2.0;
    return 1;
}

void v32_preface_init(v32_preface *p, int call, double sps, i32 min_ac)
{
    memset(p, 0, sizeof *p);
    p->call = call; p->sps = sps;
    p->n = -1; p->last_k = -1;
    p->signal = PF_SILENT;
    p->refractory = -HUGE_VAL; p->arm_at = HUGE_VAL;
    tone_init(&p->carrier, 1800);
    if (call) {
        tone_init(&p->low, 600); tone_init(&p->high, 3000); tone_init(&p->answer, 2100);
        p->state = PC_LISTEN;
    } else {
        p->min_ac = min_ac;
        p->state = PA_AC;
        p->wants_tx = 1;
    }
}

void v32_preface_skip_listen(v32_preface *p)
{
    if (p->call && p->state == PC_LISTEN) {
        p->state = PC_AA; p->wants_tx = 1;
        if (LOG_ON(4)) sm_log(4, "V32", "preface: V.8 - straight to AA");
    }
}

void v32_preface_begin(v32_preface *p, i32 s0) { p->s0 = s0; p->have_s0 = 1; }

static double pf_level(v32_preface *p, double x)
{
    p->level += LEVEL_A * (fabs(x) - p->level);
    return p->level;
}

static int pf_stands(const v32_preface *p, const pf_tone *w, double frac)
{
    return p->level > PF_FLOOR && tone_amp(w) > frac * p->level;
}

static i32 boundary_at(v32_preface *p, double target, int even)
{
    i32 k = IROUND((target - p->s0) / p->sps + 0.5), first;
    if (even && (k & 1)) k++;
    first = p->last_k + 1 + (even && ((p->last_k + 1) & 1) ? 1 : 0);
    if (k < first) { if (first - k > p->late) p->late = first - k; k = first; }
    return k;
}

static void pf_arm(v32_preface *p) { p->arm_at = p->n + ECHO_GUARD * p->sps; }
static double line_time(const v32_preface *p, i32 k) { return p->s0 + (k - 0.5) * p->sps; }

static int reversal_of(v32_preface *p, pf_tone *a, pf_tone *b, double min_amp, double *r)
{
    if (p->n < p->refractory) return 0;
    if (tone_reversal(a, min_amp, r) || (b && tone_reversal(b, min_amp, r))) {
        p->refractory = p->n + REFRACTORY * p->sps;
        return 1;
    }
    return 0;
}

static void note(const v32_preface *p, const char *what)
{
    if (LOG_ON(4)) sm_log(4, "V32", "preface @%ld: %s", (long)p->n, what);
}

void v32_preface_rx(v32_preface *p, double x, i32 n)
{
    double r;
    p->n = n;
    pf_level(p, x);
    if (p->call) {
        double lo, hi;
        int tones;
        tone_push(&p->low, x, n); tone_push(&p->high, x, n);
        tone_push(&p->carrier, x, n); tone_push(&p->answer, x, n);
        lo = tone_amp(&p->low); hi = tone_amp(&p->high);
        tones = p->level > PF_FLOOR && SM_MIN(lo, hi) > SIDE_STAND * p->level && SM_MIN(lo, hi) > tone_amp(&p->answer);
        p->tone_held = tones ? p->tone_held + 1 : 0;
        if (p->tone_held >= HEARD * p->sps) p->tones_heard = 1;
        switch (p->state) {
        case PC_LISTEN:
            if (pf_stands(p, &p->answer, TONE_STAND)) { p->answer_held++; p->answer_gap = 0; }
            else if (++p->answer_gap > ANSWER_GAP) p->answer_held = 0;
            if (p->answer_held >= ANSWER_TONE_S * SR || p->tone_held >= HEARD * p->sps) {
                p->state = PC_AA; p->wants_tx = 1;
                note(p, p->tone_held ? "heard 600/3000 - AA" : "heard the answer tone - AA");
            }
            break;
        case PC_AA:
            if (!p->have_s0 || !p->tones_heard) break;
            if (!reversal_of(p, &p->low, &p->high, SIDE_STAND * p->level, &r)) break;
            p->r1 = r;
            p->cc_at = boundary_at(p, r + RESPONSE * p->sps, 0);
            p->state = PC_AA_CC;
            note(p, "first reversal");
            break;
        case PC_AA_CC:
        case PC_CC:
            if (p->state != PC_CC || n < p->arm_at) break;
            if (!reversal_of(p, &p->low, &p->high, SIDE_STAND * p->level, &r)) break;
            p->nt = IROUND((r - p->r1) / p->sps);
            if (p->nt < 2) p->nt = 2;
            p->state = PC_CEASE;
            if (LOG_ON(4)) sm_log(4, "V32", "preface: second reversal - NT %ld", (long)p->nt);
            break;
        case PC_WAIT:
            p->tone_gone = p->tone_held ? 0 : p->tone_gone + 1;
            if (pf_stands(p, &p->carrier, STAND) || p->tone_gone >= TONE_GONE * p->sps) {
                p->state = PC_DONE; p->hunt_armed = 1;
                note(p, p->tone_gone ? "AC ended - hunting" : "S - hunting");
            }
            break;
        default:
            break;
        }
        return;
    }
    tone_push(&p->carrier, x, n);
    {
        int tone = pf_stands(p, &p->carrier, TONE_STAND);
        p->held = tone && p->last_k >= 0 ? p->held + 1 : 0;
    }
    if (p->state != PA_DONE && tone_amp(&p->carrier) > p->peak) p->peak = tone_amp(&p->carrier);
    if (p->state == PA_CA && n >= p->arm_at) {
        if (reversal_of(p, &p->carrier, 0, STAND * p->level, &r)) {
            p->mt = IROUND((r - line_time(p, p->ca_at)) / p->sps);
            if (p->mt < 2) p->mt = 2;
            p->ac_at = boundary_at(p, r + RESPONSE * p->sps, 1);
            p->state = PA_CA_AC;
            if (LOG_ON(4)) sm_log(4, "V32", "preface: reversal - MT %ld", (long)p->mt);
        }
    } else if (p->state == PA_AC2) {
        p->drop_held = tone_amp(&p->carrier) < p->peak / DROP ? p->drop_held + 1 : 0;
        if (p->drop_held >= DROP_HOLD * p->sps) {
            p->state = PA_CEASE; p->hunt_armed = 1;
            note(p, "amplitude drop");
        }
    }
}

int v32_preface_rot(v32_preface *p, i32 k)
{
    p->last_k = k;
    if (p->call) {
        if (p->state == PC_AA_CC && k >= p->cc_at) { p->state = PC_CC; pf_arm(p); }
        if (p->state == PC_CEASE) { p->state = PC_WAIT; p->signal = PF_SILENT; return -1; }
        if (p->state == PC_WAIT || p->state == PC_DONE) return -1;
        p->signal = p->state == PC_CC ? PF_CC : PF_AA;
        return p->state == PC_CC ? ROT_C : ROT_A;
    }
    switch (p->state) {
    case PA_AC:
        if (k >= p->min_ac && !(k & 1) && p->held >= AA_HEARD * p->sps) {
            p->state = PA_CA; p->ca_at = k; pf_arm(p); note(p, "CA");
        }
        break;
    case PA_CA_AC:
        if (k >= p->ac_at) p->state = PA_AC2;
        break;
    case PA_CEASE:
        p->state = PA_DONE; p->signal = PF_SILENT;
        return -1;
    case PA_DONE:
        return -1;
    default:
        break;
    }
    {
        int ca = p->state == PA_CA || p->state == PA_CA_AC;
        p->signal = ca ? PF_CA : PF_AC;
        return ((k & 1) == 0) != ca ? ROT_A : ROT_C;
    }
}

void v32_rtwatch_init(v32_rtwatch *w, int call, double sps)
{
    memset(w, 0, sizeof *w);
    w->call = call; w->sps = sps;
    tone_init(&w->low, 600); tone_init(&w->high, 3000); tone_init(&w->carrier, 1800);
}

int v32_rtwatch_push(v32_rtwatch *w, double x, i32 n)
{
    double side, mid, lo, hi;
    int cue;
    w->level += LEVEL_A * (fabs(x) - w->level);
    tone_push(&w->low, x, n); tone_push(&w->high, x, n); tone_push(&w->carrier, x, n);
    lo = tone_amp(&w->low); hi = tone_amp(&w->high);
    side = SM_MIN(lo, hi); mid = tone_amp(&w->carrier);
    cue = w->level > PF_FLOOR && (w->call
        ? side > SIDE_STAND * w->level && mid < RETRAIN_CLEAR * side
        : mid > TONE_STAND * w->level && SM_MAX(lo, hi) < RETRAIN_CLEAR * mid);
    w->ended = cue ? 0 : w->held;
    w->held = cue ? w->held + 1 : 0;
    return w->held > PF_RETRAIN_HELD * w->sps;
}

/* ---- Resync.js -------------------------------------------------------------- */
#define LEAD 4
#define PHASE_STEP 3
#define RISE 2.5
#define RS_FLOOR 0.15
#define SHORT 16
#define SLOW 100

static void near_init(rs_near *nr, const sm_pt *pts, int npts, double cell)
{
    double r = 0;
    int k;
    memset(nr, 0, sizeof *nr);
    for (k = 0; k < npts; k++) {
        r = SM_MAX(r, fabs(pts[k].i));
        r = SM_MAX(r, fabs(pts[k].q));
    }
    nr->pts = pts; nr->npts = npts; nr->cell = cell; nr->r = r + 2 * cell;
    nr->n = (int)ceil(2 * nr->r / cell);
    nr->grid = SM_NEWN(u8 *, (i32)nr->n * nr->n);
    nr->glen = SM_NEWN(u8, (i32)nr->n * nr->n);
}

static void near_free(rs_near *nr)
{
    i32 k;
    if (nr->grid) for (k = 0; k < (i32)nr->n * nr->n; k++) SM_FREE(nr->grid[k]);
    SM_FREE(nr->grid); SM_FREE(nr->glen);
}

static void near_list(rs_near *nr, int x, int y)
{
    double cx = -nr->r + (x + 0.5) * nr->cell, cy = -nr->r + (y + 0.5) * nr->cell;
    double best = HUGE_VAL, reach;
    int k, c = 0;
    u8 tmp[256];
    for (k = 0; k < nr->npts; k++) {
        double d = (nr->pts[k].i - cx) * (nr->pts[k].i - cx) + (nr->pts[k].q - cy) * (nr->pts[k].q - cy);
        if (d < best) best = d;
    }
    reach = sqrt(best) + nr->cell * SQRT2;
    reach = reach * reach;
    for (k = 0; k < nr->npts; k++) {
        double d = (nr->pts[k].i - cx) * (nr->pts[k].i - cx) + (nr->pts[k].q - cy) * (nr->pts[k].q - cy);
        if (d <= reach) tmp[c++] = (u8)k;
    }
    nr->built++;
    k = y * nr->n + x;
    nr->grid[k] = SM_NEWN(u8, c ? c : 1);
    memcpy(nr->grid[k], tmp, (size_t)c);
    nr->glen[k] = (u8)c;
}

static double near_find(rs_near *nr, double i, double q)
{
    double fx = floor((i + nr->r) / nr->cell), fy = floor((q + nr->r) / nr->cell), bd = HUGE_VAL;
    int x = 0, y = 0, k, n, bp = -1;
    if (fx >= 0 && fy >= 0 && fx < nr->n && fy < nr->n) {
        const u8 *l;
        x = (int)fx; y = (int)fy;
        if (!nr->grid[y * nr->n + x]) near_list(nr, x, y);
        l = nr->grid[y * nr->n + x]; n = nr->glen[y * nr->n + x];
        for (k = 0; k < n; k++) {
            const sm_pt *p = &nr->pts[l[k]];
            double e = (i - p->i) * (i - p->i) + (q - p->q) * (q - p->q);
            if (e < bd) { bd = e; bp = l[k]; }
        }
    } else {
        for (k = 0; k < nr->npts; k++) {
            const sm_pt *p = &nr->pts[k];
            double e = (i - p->i) * (i - p->i) + (q - p->q) * (q - p->q);
            if (e < bd) { bd = e; bp = k; }
        }
    }
    nr->p = bp;
    return bd;
}

void sm_resync_init(sm_resync *r, double sps, int L)
{
    memset(r, 0, sizeof *r);
    r->sps = sps; r->L = L;
    r->lost_at = -1;
}

void sm_resync_free(sm_resync *r)
{
    int k;
    for (k = 0; k < r->nnears; k++) near_free(&r->nears[k]);
    r->nnears = 0;
}

void sm_resync_reset(sm_resync *r)
{
    r->have_settled = r->have_short = 0; r->seen = 0; r->lost_at = -1;
    r->have_saved = 0; r->busy = 0; r->has_result = 0; r->failures = 0; r->credit = 0;
}

int sm_resync_watch(sm_resync *r, double d, double spacing, i32 sym_idx)
{
    if (r->lost_at >= 0) return 0;
    r->seen++;
    r->shortv = r->have_short ? r->shortv + (d - r->shortv) / SHORT : d;
    r->have_short = 1;
    if (r->seen > RS_WINDOW && r->have_settled && r->shortv > RISE * r->settled && r->shortv > RS_FLOOR * spacing) {
        r->lost_at = sym_idx;
        return 1;
    }
    if (!r->have_settled || d < 3 * r->settled) {
        r->settled = r->have_settled ? r->settled + (d - r->settled) / SLOW : d;
        r->have_settled = 1;
    }
    return 0;
}

double sm_resync_due(const sm_resync *r)
{
    return r->lost_at < 0 ? HUGE_VAL : (double)(r->lost_at + LEAD + RS_WINDOW);
}

static rs_near *near_for(sm_resync *r, const sm_pt *pts, int npts, double cell)
{
    int k;
    for (k = 0; k < r->nnears; k++) if (r->nears[k].pts == pts) return &r->nears[k];
    if (r->nnears == 8) { near_free(&r->nears[7]); r->nnears = 7; }
    near_init(&r->nears[r->nnears], pts, npts, cell);
    return &r->nears[r->nnears++];
}

/* stages of _search */
enum { SS_COARSE_OUT, SS_COARSE_SCAN, SS_FINE_OUT, SS_FINE_SCAN, SS_LS,
       SS_LATE_OUT, SS_LATE_SCAN1, SS_LATE_SCAN2, SS_LATE_LS };

void sm_resync_begin(sm_resync *r, rs_sym_fn sym, i32 (*now)(void *), void *ctx,
                     const double *w, double base, const sm_pt *pts, int npts, double spacing)
{
    int k;
    double mp = 0;
    r->has_result = 0;
    r->sym = sym; r->now = now; r->ctx = ctx;
    memcpy(r->w, w, sizeof r->w);
    r->base = base; r->spacing = spacing;
    r->nr = near_for(r, pts, npts, spacing);
    for (k = 0; k < npts; k++) mp += pts[k].i * pts[k].i + pts[k].q * pts[k].q;
    r->meanp = mp / npts;
    r->k0 = r->lost_at + LEAD;
    memset(r->have, 0, sizeof r->have);
    r->b_err = HUGE_VAL; r->b_has = 0;
    r->b_dt = 0; r->b_cr = 0; r->b_ci = 0;
    r->busy = 1; r->stage = SS_COARSE_OUT; r->j = -RS_STEPS; r->subpc = -1;
}

/* _outputs: start it */
static void out_start(sm_resync *r, double dt, i32 k0, int grid, int j)
{
    r->odt = dt; r->ok0 = k0; r->ogrid = grid; r->oj = j;
    r->oh = 0; r->oreads = 0; r->subpc = 0;
}

/* _outputs: one step; the yield's cost, or -1 once it returns */
static double out_next(sm_resync *r)
{
    double half = r->sps / 2, origin = r->base + (r->ok0 - r->L) * r->sps, s[2];
    int taps = SEQ_N, k, t;
    if (r->subpc == 0) {
        while (r->oh < RS_NOUT) {
            int h = r->oh;
            double i, q;
            if (r->ogrid) {
                int g = h * RS_STEPS + r->oj + RS_STEPS;
                if (!r->have[g]) {
                    r->sym(r->ctx, origin + (h * RS_STEPS + r->oj) * half / RS_STEPS, s);
                    r->grid[2 * g] = s[0]; r->grid[2 * g + 1] = s[1]; r->have[g] = 1; r->oreads++;
                }
                i = r->grid[2 * g]; q = r->grid[2 * g + 1];
            } else {
                r->sym(r->ctx, origin + r->odt + h * half, s);
                i = s[0]; q = s[1]; r->oreads++;
            }
            r->xs[2 * h] = i; r->xs[2 * h + 1] = q;
            r->oh++;
            if (r->oreads >= 16) { double c = r->oreads * 900.0; r->oreads = 0; return c; }
        }
        r->subpc = 1;
        return r->oreads * 900.0 + 1;
    }
    if (r->subpc == 1) {
        for (k = 0; k < RS_WINDOW; k++) {
            double yi = 0, yq = 0;
            for (t = 0; t < taps; t++) {
                double xi = r->xs[2 * (2 * k + t)], xq = r->xs[2 * (2 * k + t) + 1];
                yi += r->w[2 * t] * xi - r->w[2 * t + 1] * xq;
                yq += r->w[2 * t] * xq + r->w[2 * t + 1] * xi;
            }
            r->ys[2 * k] = yi; r->ys[2 * k + 1] = yq;
        }
        r->subpc = 2;
        return (double)RS_WINDOW * taps * 20;
    }
    return -1;
}

static double fit(sm_resync *r, const double *ys, double cr, double ci)
{
    double g2 = cr * cr + ci * ci, e = 0;
    int k;
    for (k = 0; k < RS_WINDOW; k++) {
        double a = ys[2 * k], b = ys[2 * k + 1];
        e += near_find(r->nr, (a * cr + b * ci) / g2, (b * cr - a * ci) / g2);
    }
    return e / RS_WINDOW;
}

static double mag_of(const sm_resync *r, const double *y)
{
    double pw = 0;
    int k;
    for (k = 0; k < 2 * RS_WINDOW; k++) pw += y[k] * y[k];
    return sqrt(pw / RS_WINDOW / r->meanp);
}

#define DEG (SM_PI / 180)

static void coarse_phases(sm_resync *r)
{
    int a;
    r->nph = 0;
    for (a = 0; a < 90; a += PHASE_STEP) r->phases[r->nph++] = a * DEG;
}

static void around_phases(sm_resync *r, double c)
{
    double a;
    r->nph = 0;
    for (a = -PHASE_STEP; a <= PHASE_STEP; a += PHASE_STEP / 4.0) r->phases[r->nph++] = c + a * DEG;
}

/* _scan over r->phases into best (extra: keep dt and ys with it) or late */
static void scan_start(sm_resync *r, double mag, int late, int extra)
{
    r->smag = mag; r->si = 0; r->spending = 0; r->sextra = extra;
    if (late) { r->sbest_err = &r->l_err; r->sbest_cr = &r->l_cr; r->sbest_ci = &r->l_ci; }
    else { r->sbest_err = &r->b_err; r->sbest_cr = &r->b_cr; r->sbest_ci = &r->b_ci; }
}

static double scan_next(sm_resync *r)
{
    double cr, ci, err, ph;
    if (r->spending) { r->nr->built = 0; r->spending = 0; r->si++; }
    if (r->si >= r->nph) return -1;
    ph = r->phases[r->si];
    cr = r->smag * cos(ph); ci = r->smag * sin(ph);
    err = fit(r, r->ys, cr, ci);
    if (err < *r->sbest_err) {
        *r->sbest_err = err; *r->sbest_cr = cr; *r->sbest_ci = ci;
        if (r->sextra) { r->b_dt = r->dt; memcpy(r->b_ys, r->ys, sizeof r->ys); r->b_has = 1; }
    }
    r->spending = 1;
    return RS_WINDOW * 85.0 + (double)r->nr->built * r->nr->npts * 60;
}

static void ls(sm_resync *r, const double *ys, double *pcr, double *pci)
{
    double cr = *pcr, ci = *pci;
    int it, k;
    for (it = 0; it < 2; it++) {
        double nr = 0, ni = 0, den = 0, g2 = cr * cr + ci * ci;
        for (k = 0; k < RS_WINDOW; k++) {
            double a = ys[2 * k], b = ys[2 * k + 1];
            const sm_pt *p;
            near_find(r->nr, (a * cr + b * ci) / g2, (b * cr - a * ci) / g2);
            p = &r->nr->pts[r->nr->p];
            nr += a * p->i + b * p->q; ni += b * p->i - a * p->q; den += p->i * p->i + p->q * p->q;
        }
        cr = nr / den; ci = ni / den;
    }
    *pcr = cr; *pci = ci;
}

/* One step of _search: the yield's cost, or -1 with r->result set. */
static double search_next(sm_resync *r)
{
    double c, half = r->sps / 2;
    for (;;) {
        switch (r->stage) {
        case SS_COARSE_OUT:
            if (r->subpc < 0) {
                if (r->j > RS_STEPS) {
                    r->fine_at = r->b_dt; r->fine_ph = atan2(r->b_ci, r->b_cr);
                    r->stage = SS_FINE_OUT; r->j = -RS_FINE; r->subpc = -1; continue;
                }
                r->dt = r->j * half / RS_STEPS;
                out_start(r, r->dt, r->k0, 1, r->j);
            }
            if ((c = out_next(r)) >= 0) return c;
            coarse_phases(r);
            scan_start(r, mag_of(r, r->ys), 0, 1);
            r->stage = SS_COARSE_SCAN;
            continue;
        case SS_COARSE_SCAN:
            if ((c = scan_next(r)) >= 0) return c;
            r->j++; r->subpc = -1; r->stage = SS_COARSE_OUT;
            continue;
        case SS_FINE_OUT:
            if (r->subpc < 0) {
                double step = half / RS_STEPS / RS_FINE;
                if (r->j == 0) r->j++;
                if (r->j > RS_FINE) { r->stage = SS_LS; continue; }
                r->dt = r->fine_at + r->j * step;
                out_start(r, r->dt, r->k0, 0, 0);
            }
            if ((c = out_next(r)) >= 0) return c;
            around_phases(r, r->fine_ph);
            scan_start(r, mag_of(r, r->ys), 0, 1);
            r->stage = SS_FINE_SCAN;
            continue;
        case SS_FINE_SCAN:
            if ((c = scan_next(r)) >= 0) return c;
            r->j++; r->subpc = -1; r->stage = SS_FINE_OUT;
            continue;
        case SS_LS:
            if (r->subpc != -2) {
                r->cr = r->b_cr; r->ci = r->b_ci;
                ls(r, r->b_ys, &r->cr, &r->ci);
                r->rms = sqrt(fit(r, r->b_ys, r->cr, r->ci));
                r->subpc = -2;
                return RS_WINDOW * 600.0;
            }
            r->k1 = r->now(r->ctx) - RS_WINDOW;
            if (r->k1 <= r->k0 + RS_WINDOW / 2) {
                r->result.dt = r->b_dt; r->result.cr = r->cr; r->result.ci = r->ci;
                r->result.at = r->k0 + RS_WINDOW / 2; r->result.rms = r->rms;
                return -1;
            }
            out_start(r, r->b_dt, r->k1, 0, 0);
            r->stage = SS_LATE_OUT;
            continue;
        case SS_LATE_OUT:
            if ((c = out_next(r)) >= 0) return c;
            r->l_err = HUGE_VAL; r->l_cr = 0; r->l_ci = 0;
            r->late_mag = sm_hypot(r->cr, r->ci);
            coarse_phases(r);
            scan_start(r, r->late_mag, 1, 0);
            r->stage = SS_LATE_SCAN1;
            continue;
        case SS_LATE_SCAN1:
            if ((c = scan_next(r)) >= 0) return c;
            around_phases(r, atan2(r->l_ci, r->l_cr));
            scan_start(r, r->late_mag, 1, 0);
            r->stage = SS_LATE_SCAN2;
            continue;
        case SS_LATE_SCAN2:
            if ((c = scan_next(r)) >= 0) return c;
            r->cr = r->l_cr; r->ci = r->l_ci;
            ls(r, r->ys, &r->cr, &r->ci);
            r->stage = SS_LATE_LS;
            return RS_WINDOW * 300.0;
        default: {
            double late = sqrt(fit(r, r->ys, r->cr, r->ci));
            r->result.dt = r->b_dt; r->result.cr = r->cr; r->result.ci = r->ci;
            r->result.at = r->k1 + RS_WINDOW / 2;
            r->result.rms = SM_MAX(r->rms, late);
            return -1;
        }
        }
    }
}

const rs_result *sm_resync_step(sm_resync *r, double budget)
{
    r->credit = SM_MIN(r->credit + budget, budget);
    while (r->busy && r->credit > 0) {
        double c;
        c = search_next(r);
        if (c < 0) { r->busy = 0; r->has_result = 1; } else r->credit -= c;
    }
    return r->has_result ? &r->result : 0;
}

void sm_resync_end(sm_resync *r, int taken)
{
    if (taken) { r->resyncs++; r->failures = 0; } else r->failures++;
    r->lost_at = -1; r->busy = 0; r->has_result = 0; r->credit = 0;
    r->shortv = r->settled; r->have_short = r->have_settled;
}
