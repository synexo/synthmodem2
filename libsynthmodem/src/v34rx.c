/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * C port of SynthLink's protocols/V34.js, second half: the receive window, the
 * equaliser and trackers, Phase 3 and 4's receiver, data-mode receive, the MP
 * rate exchange, retrains and renegotiation, and the protocol's operations.
 * v34.c holds the front end, Phase 2 and the transmitter.
 *
 * Adapted from BinModem <https://github.com/CasualArclamp/BinModem> (GPL-3.0-
 * or-later, see NOTICE): the Phase 3 equaliser solve on PP (least squares on
 * the Gram matrix), the raw S-to-S-bar detector and the solved equaliser's
 * reuse.
 */
#include "v34loc.h"
/* ---- the receive window ------------------------------------------------------------ */
#if SM_SEG64
#define RX_CAP_MAX 7680L
#else
#define RX_CAP_MAX 0x3fffffffL
#endif
#define RX_TRIM_AT 6144L

static double sym_pos(const v34p *p, double base, i32 idx)
{
    const v34_fe *f = p->fe;
    i32 ph = ((idx % f->SPS_Q) + f->SPS_Q) % f->SPS_Q;
    return base + ph * f->SPS + (double)((idx - ph) / f->SPS_Q) * f->SPS_P;
}

static void eq_reset(v34p *p)
{
    v34_eq *o = &p->eq;
    if (o->epsN >= EQ_MIN_MEASURED) { p->have_eqMeasured = 1; p->eqm_sum = o->epsSum; p->eqm_n = o->epsN; }
    memset(o, 0, sizeof *o);
    o->w[2 * 2 * EQ_L] = 1;
    o->have_base = 0;
    memset(o->ctag, 0xff, sizeof o->ctag);
}

void v34i_reset_rx(v34p *p)
{
    if (!p->rxCap) {
        p->rxCap = 8192 < RX_CAP_MAX ? 8192 : RX_CAP_MAX;
        p->rx = SM_NEWN(double, p->rxCap); p->rxI = SM_NEWN(double, p->rxCap); p->rxQ = SM_NEWN(double, p->rxCap);
    }
    p->rxLen = 0;
    eq_reset(p);
    p->onsetPos = 0; p->onsetE = 0; p->onsetHit = -1;
    p->ndrops = 0;
    p->rxBase = 0;
    p->acq = 0;
    p->bpos = 0;
    p->symIdx = 0;
    p->des = 0;
    p->gr = 1; p->gi = 0; p->g2 = 1;
    p->noutbits = 0;
    p->nhold = 0;
    p->nrxPts = 0;
    p->rxFrameIdx = 0;
    v34_coder_reset(&p->rxCoder);
    p->uState = 0; p->uArmed = 0; p->uMarks = 0; p->uBit = 0; p->uByte = 0;
    p->rxData = 0;
    p->rxPhase = 0;
    p->have_sRef = 0;
    p->p3.dec_prev = -1; p->p3.have_anchor = 0; p->p3.runKind = RK_NONE; p->p3.runLen = 0;
    p->p3.lastRot = -1; p->p3.parityKnown = 0;
}

static void grow_rx(v34p *p)
{
    i32 cap = p->rxCap * 2;
    if (cap > RX_CAP_MAX) cap = RX_CAP_MAX;
    if (cap <= p->rxCap) return;
    p->rx = (double *)sm_realloc(p->rx, sizeof(double) * (size_t)cap);
    p->rxI = (double *)sm_realloc(p->rxI, sizeof(double) * (size_t)cap);
    p->rxQ = (double *)sm_realloc(p->rxQ, sizeof(double) * (size_t)cap);
    p->rxCap = cap;
}

static void drop_rx(v34p *p, i32 k)
{
    i32 L = p->rxLen;
    if (k <= 0) return;
    if (k > L) k = L;
    memmove(p->rx, p->rx + k, sizeof(double) * (size_t)(L - k));
    memmove(p->rxI, p->rxI + k, sizeof(double) * (size_t)(L - k));
    memmove(p->rxQ, p->rxQ + k, sizeof(double) * (size_t)(L - k));
    p->rxLen = L - k; p->rxBase += k;
}

/* The start-up hunt reads back no further than this; older samples can go. */
static i32 startup_keep(v34p *p)
{
    const v34_fe *f = p->fe;
    i32 span = (i32)ceil(f->SPAN * f->SPS) + 8, k;
    if (p->have_sRef) {
        k = (i32)floor(sym_pos(p, p->sRef.base, p->sRef.idx - 512)) - span;
        if (p->p3.have_ppAt) k = SM_MIN(k, (i32)floor(sym_pos(p, p->sRef.base, p->p3.ppAt - 100)) - span);
        return k;
    }
    k = p->onsetHit >= 0 ? p->onsetHit : p->onsetPos;
    return k - 8 - (i32)ceil(2 * f->SPS) - span;
}

static void store_rx(v34p *p, double s)
{
    i32 L;
    int ci;
    if (p->rxLen == p->rxCap) {
        if (p->rxPhase == 0 && p->rxLen >= RX_TRIM_AT) drop_rx(p, startup_keep(p) - p->rxBase);
        if (p->rxLen == p->rxCap) grow_rx(p);
        if (p->rxLen == p->rxCap) drop_rx(p, p->rxLen / 4);     /* 16-bit: no room left */
    }
    ci = v34i_car_idx(p->fe, p->rxBase + p->rxLen);
    L = p->rxLen++;
    p->rx[L] = s;
    p->rxI[L] = s * p->fe->CAR_COS[ci] * 2;
    p->rxQ[L] = -s * p->fe->CAR_SIN[ci] * 2;
}

static i32 scan_onset(v34p *p)
{
    i32 n;
    if (p->onsetHit >= 0) return p->onsetHit;
    for (n = p->onsetPos; n < p->rxBase + p->rxLen; n++) {
        int ci = v34i_car_idx(p->fe, n);
        double s = p->rx[n - p->rxBase], b0 = s * p->fe->CAR_COS[ci] * 2, b1 = -s * p->fe->CAR_SIN[ci] * 2;
        double m = sm_hypot(b0, b1);
        p->onsetE = 0.85 * p->onsetE + 0.15 * m;
        if (p->onsetE > 0.04) {
            p->onsetPos = n + 1; p->onsetHit = SM_MAX(0, n - 4); return p->onsetHit;
        }
    }
    p->onsetPos = p->rxBase + p->rxLen;
    return -1;
}

/* the matched filter's taps at a fractional base, cached as the JavaScript's bankTaps */
static v34_bank *bank_for(v34p *p, double frac)
{
    const v34_fe *f = p->fe;
    i32 key = (i32)JSROUND(frac * 1073741824.0);
    int k, lru = 0, ph, cap = (int)ceil(f->SPAN * f->SPS) + 4;
    v34_bank *b;
    p->bankUse++;
    for (k = 0; k < V34_BANKS; k++) {
        b = &p->banks[k];
        if (b->valid && b->fe == f && b->key == key) { b->use = p->bankUse; return b; }
    }
    lru = -1;
    for (k = 0; k < V34_BANKS; k++) {
        if (!p->banks[k].valid) { lru = k; break; }
        if (lru < 0 || p->banks[k].use < p->banks[lru].use) lru = k;
    }
    b = &p->banks[lru];
    if (!b->w || b->cap < cap * f->SPS_Q) { SM_FREE(b->w); b->w = SM_NEWN(double, cap * f->SPS_Q); b->cap = cap * f->SPS_Q; }
    b->fe = f; b->key = key; b->valid = 1; b->use = p->bankUse; b->stride = cap;
    for (ph = 0; ph < f->SPS_Q; ph++) {
        double pos = frac + ph * f->SPS;
        i32 n0 = (i32)ceil(pos - f->SPAN / 2.0 * f->SPS), n1 = (i32)floor(pos + f->SPAN / 2.0 * f->SPS);
        int len = (int)(n1 - n0 + 1), j;
        double *w = b->w + ph * cap;
        for (j = 0; j < len && j < cap; j++) w[j] = RRC(f, (n0 + j - pos) / f->SPS);
        b->len[ph] = len; b->n0[ph] = n0;
    }
    return b;
}

static void sym_into(v34p *p, double base, i32 idx, double *out)
{
    const v34_fe *f = p->fe;
    i32 ph = ((idx % f->SPS_Q) + f->SPS_Q) % f->SPS_Q, m = (idx - ph) / f->SPS_Q;
    double whole = floor(base);
    const v34_bank *b = bank_for(p, base - whole);
    const double *w = b->w + ph * b->stride;
    i32 n0 = b->n0[ph] + (i32)whole + m * f->SPS_P, B = p->rxBase, lo, hi, j;
    const double *I = p->rxI, *Q = p->rxQ;
    double ai = 0, aq = 0;
    lo = B - n0; if (lo < 0) lo = 0;
    hi = B + p->rxLen - 1 - n0; if (hi > b->len[ph] - 1) hi = b->len[ph] - 1;
    for (j = lo; j <= hi; j++) { double pw = w[j]; i32 k = n0 + j - B; ai += I[k] * pw; aq += Q[k] * pw; }
    out[0] = ai; out[1] = aq;
}

static double sym_mag(v34p *p, double base, i32 idx)
{
    double s[2];
    sym_into(p, base, idx, s);
    return sqrt(s[0] * s[0] + s[1] * s[1]);
}

/* ---- the equaliser and the trackers ------------------------------------------------ */
static void eq_tap(v34p *p, double base, i32 idx, int half, double *out)
{
    v34_eq *eq = &p->eq;
    int slot = (int)(idx & 15);
    if (eq->ctag[half][slot] != idx) {
        sym_into(p, half ? base + p->fe->SPS / 2 : base, idx, eq->cv[half][slot]);
        eq->ctag[half][slot] = idx;
    }
    out[0] = eq->cv[half][slot][0]; out[1] = eq->cv[half][slot][1];
}

static void eq_clear(v34_eq *eq) { memset(eq->ctag, 0xff, sizeof eq->ctag); eq->have_base = 0; }

static const double *eq_apply(v34p *p, double base, i32 idx)
{
    v34_eq *eq = &p->eq;
    double *x = eq->x, *w = eq->w, yi = 0, yq = 0;
    int j = 0, m, k;
    if (!eq->have_base || eq->base != base) { eq_clear(eq); eq->base = base; eq->have_base = 1; }
    for (m = -EQ_L; m <= EQ_L; m++) {
        eq_tap(p, base, idx + m, 0, x + j); j += 2;
        if (m < EQ_L) { eq_tap(p, base, idx + m, 1, x + j); j += 2; }
    }
    for (k = 0; k < 2 * EQ_N; k += 2) {
        yi += w[k] * x[k] - w[k + 1] * x[k + 1];
        yq += w[k] * x[k + 1] + w[k + 1] * x[k];
    }
    eq->y[0] = yi; eq->y[1] = yq;
    return eq->y;
}

static void eq_row(v34p *p, double base, i32 idx, double *row)
{
    int j = 0, m;
    for (m = -EQ_L; m <= EQ_L; m++) {
        sym_into(p, base, idx + m, row + j); j += 2;
        if (m < EQ_L) { sym_into(p, base + p->fe->SPS / 2, idx + m, row + j); j += 2; }
    }
}

static void eq_out(const double *w, const double *x, double *y)
{
    double yr = 0, yi = 0;
    int i;
    for (i = 0; i < EQ_N; i++) {
        yr += w[2 * i] * x[2 * i] - w[2 * i + 1] * x[2 * i + 1];
        yi += w[2 * i] * x[2 * i + 1] + w[2 * i + 1] * x[2 * i];
    }
    y[0] = yr; y[1] = yi;
}

static void eq_update(v34p *p, double ti, double tq, double mu)
{
    v34_eq *eq = &p->eq;
    double *x = eq->x, *w = eq->w, ei = ti - eq->y[0], eqq = tq - eq->y[1], pw = 1e-12, g;
    int k;
    for (k = 0; k < 2 * EQ_N; k++) pw += x[k] * x[k];
    g = mu / pw;
    for (k = 0; k < 2 * EQ_N; k += 2) {
        w[k] += g * (ei * x[k] + eqq * x[k + 1]);
        w[k + 1] += g * (eqq * x[k] - ei * x[k + 1]);
    }
}

static int in_drop(v34p *p, double base, i32 idx)
{
    double pos, w;
    int k;
    if (!p->ndrops) return 0;
    while (p->ndrops && p->drops[0][1] < p->rxBase) {
        memmove(p->drops[0], p->drops[1], sizeof(p->drops[0]) * (size_t)(p->ndrops - 1));
        p->ndrops--;
    }
    pos = sym_pos(p, base, idx); w = (p->fe->SPAN / 2.0 + EQ_L + 1) * p->fe->SPS;
    for (k = 0; k < p->ndrops; k++) if (p->drops[k][1] >= pos - w && p->drops[k][0] <= pos + w) return 1;
    return 0;
}

static v34_trk *trk(v34p *p)
{
    if (!p->have_trk) { memset(&p->trk, 0, sizeof p->trk); p->trk.c = 1; p->have_trk = 1; }
    return &p->trk;
}

static void trk_derotate(v34p *p, const double *y, double *out)
{
    v34_trk *t = trk(p);
    double a = y[0] * t->c + y[1] * t->s, b = y[1] * t->c - y[0] * t->s;
    out[0] = a; out[1] = b;
}

static void trk_rotate(v34p *p, double ti, double tq, double *out)
{
    v34_trk *t = trk(p);
    out[0] = ti * t->c - tq * t->s; out[1] = tq * t->c + ti * t->s;
}

static void trk_phase(v34p *p, double pe)
{
    v34_trk *t = trk(p);
    t->dth += TRK_FREQ * pe;
    t->th += TRK_PHASE * pe + t->dth;
    if (t->th > SM_PI) t->th -= 2 * SM_PI; else if (t->th < -SM_PI) t->th += 2 * SM_PI;
    t->c = cos(t->th); t->s = sin(t->th);
}

static double trk_timing(v34p *p, double base, const double *z, const double *d)
{
    v34_trk *t = trk(p);
    int hadpz = t->have_pz;
    double pz[2], pd[2], pw, e, q;
    pz[0] = t->pz[0]; pz[1] = t->pz[1]; pd[0] = t->pd[0]; pd[1] = t->pd[1];
    if (!d) { t->have_pz = 0; return base; }
    t->have_pz = 1; t->pz[0] = z[0]; t->pz[1] = z[1]; t->pd[0] = d[0]; t->pd[1] = d[1];
    if (!hadpz || p->eq.trained < TRK_SETTLE) return base;
    pw = d[0] * d[0] + d[1] * d[1];
    t->pow += (t->pow ? 0.01 : 1) * (pw - t->pow);
    e = ((pd[0] * z[0] + pd[1] * z[1]) - (d[0] * pz[0] + d[1] * pz[1])) / t->pow;
    t->drift += TRK_TFREQ * e;
    t->acc += TRK_TIMING * e + t->drift;
    if (fabs(t->acc) < TRK_QUANTUM) return base;
    q = (t->acc / TRK_QUANTUM < 0 ? ceil(t->acc / TRK_QUANTUM) : floor(t->acc / TRK_QUANTUM)) * TRK_QUANTUM;
    t->acc -= q;
    return base + q;
}

static void eq_target(v34_sref *r, int rot, double *out)
{
    if (!r->have_eqB) {
        double pp[2], mm[2], dp, dm;
        pp[0] = -r->a[1]; pp[1] = r->a[0]; mm[0] = r->a[1]; mm[1] = -r->a[0];
        dp = (r->b[0] - pp[0]) * (r->b[0] - pp[0]) + (r->b[1] - pp[1]) * (r->b[1] - pp[1]);
        dm = (r->b[0] - mm[0]) * (r->b[0] - mm[0]) + (r->b[1] - mm[1]) * (r->b[1] - mm[1]);
        if (dp < dm) { r->eqB[0] = pp[0]; r->eqB[1] = pp[1]; } else { r->eqB[0] = mm[0]; r->eqB[1] = mm[1]; }
        r->have_eqB = 1;
    }
    switch (rot) {
    case 0: out[0] = r->a[0]; out[1] = r->a[1]; return;
    case 3: out[0] = r->eqB[0]; out[1] = r->eqB[1]; return;
    case 2: out[0] = -r->a[0]; out[1] = -r->a[1]; return;
    default: out[0] = -r->eqB[0]; out[1] = -r->eqB[1]; return;
    }
}

static void eq_from_solved(v34p *p, v34_sref *r)
{
    v34_eq *eq = &p->eq;
    double acc[2][2], row[2 * EQ_N], y[2];
    int cnt[2], k;
    v34_trk *t;
    memcpy(eq->w, p->ppTaps, sizeof eq->w);
    eq_clear(eq);
    memset(acc, 0, sizeof acc); cnt[0] = cnt[1] = 0;
    for (k = EQ_L + 1; k < 16; k++) {
        eq_row(p, r->base, k, row);
        eq_out(eq->w, row, y);
        acc[k & 1][0] += y[0]; acc[k & 1][1] += y[1]; cnt[k & 1]++;
    }
    r->a[0] = acc[0][0] / cnt[0]; r->a[1] = acc[0][1] / cnt[0];
    r->b[0] = acc[1][0] / cnt[1]; r->b[1] = acc[1][1] / cnt[1];
    t = trk(p);
    t->pow = 0; t->have_pz = 0;
}

/* ---- Phase 3's equaliser solve on PP (a generator in the JavaScript) ------------- */
#define GN (EQ_N * EQ_N)
typedef struct { double Ar[GN], Ai[GN], tr; } gram;
#define JOB_FITS 24
typedef struct { double mse, w[2 * EQ_N], delay, off; int d; } fit;

typedef struct v34_job {
    i32 p3gen; int wide; double bound;
    v34_sref *r; v34_sref rcopy;
    i32 ppAt; int deltas[JOB_FITS]; int nd, di, pc;
    double tg[PP_SOLVED][2];
    double **rows; i32 row0; int nrows;
    gram G, L; int haveG, gd;
    double Ar[GN], Ai[GN], br[EQ_N], bi[EQ_N];
    fit fits[JOB_FITS]; int nf; int best;
    double rb[PP_SOLVED][2], keep[PP_SOLVED][2];
} v34_job;

static void gram_add(gram *G, const double *x, double sign)
{
    int i, j;
    for (i = 0; i < EQ_N; i++) {
        double xr = x[2 * i] * sign, xi = x[2 * i + 1] * sign;
        for (j = 0; j < EQ_N; j++) {
            double yr = x[2 * j], yi = x[2 * j + 1];
            G->Ar[i * EQ_N + j] += xr * yr + xi * yi; G->Ai[i * EQ_N + j] += xr * yi - xi * yr;
        }
        G->tr += xr * x[2 * i] + xi * x[2 * i + 1];
    }
}

static const double *job_row(v34p *p, v34_job *j, i32 idx)
{
    i32 k = idx - j->row0;
    if (k < 0 || k >= j->nrows) return 0;
    if (!j->rows[k]) { j->rows[k] = SM_NEWN(double, 2 * EQ_N); eq_row(p, j->r->base, idx, j->rows[k]); }
    return j->rows[k];
}

/* gramSolve over PP_SOLVED rows starting at idx0; 0 when singular */
static int gram_solve(v34p *p, v34_job *jb, const gram *G, i32 idx0, double (*tg)[2], double *w)
{
    const int n = EQ_N;
    double *Ar = jb->Ar, *Ai = jb->Ai, *br = jb->br, *bi = jb->bi, lambda;
    int r, i, c, jj;
    memcpy(Ar, G->Ar, sizeof jb->Ar); memcpy(Ai, G->Ai, sizeof jb->Ai);
    for (i = 0; i < n; i++) br[i] = bi[i] = 0;
    for (r = 0; r < PP_SOLVED; r++) {
        const double *x = job_row(p, jb, idx0 + r), *t = tg[r];
        for (i = 0; i < n; i++) {
            double xr = x[2 * i], xi = x[2 * i + 1];
            br[i] += xr * t[0] + xi * t[1]; bi[i] += xr * t[1] - xi * t[0];
        }
    }
    lambda = 1e-4 * G->tr / n;
    for (i = 0; i < n; i++) Ar[i * n + i] += lambda;
    for (c = 0; c < n; c++) {
        int piv = c;
        double best = 0, pr, pi, pm;
        for (r = c; r < n; r++) { double m = Ar[r * n + c] * Ar[r * n + c] + Ai[r * n + c] * Ai[r * n + c]; if (m > best) { best = m; piv = r; } }
        if (best < 1e-24) return 0;
        if (piv != c) {
            double t;
            for (jj = 0; jj < n; jj++) {
                t = Ar[c * n + jj]; Ar[c * n + jj] = Ar[piv * n + jj]; Ar[piv * n + jj] = t;
                t = Ai[c * n + jj]; Ai[c * n + jj] = Ai[piv * n + jj]; Ai[piv * n + jj] = t;
            }
            t = br[c]; br[c] = br[piv]; br[piv] = t; t = bi[c]; bi[c] = bi[piv]; bi[piv] = t;
        }
        pr = Ar[c * n + c]; pi = Ai[c * n + c]; pm = pr * pr + pi * pi;
        for (r = c + 1; r < n; r++) {
            double ar = Ar[r * n + c], ai = Ai[r * n + c];
            double fr = (ar * pr + ai * pi) / pm, fi = (ai * pr - ar * pi) / pm;
            if (fr == 0 && fi == 0) continue;
            for (jj = c; jj < n; jj++) {
                double cr = Ar[c * n + jj], ci = Ai[c * n + jj];
                Ar[r * n + jj] -= fr * cr - fi * ci; Ai[r * n + jj] -= fr * ci + fi * cr;
            }
            br[r] -= fr * br[c] - fi * bi[c]; bi[r] -= fr * bi[c] + fi * br[c];
        }
    }
    for (r = n - 1; r >= 0; r--) {
        double sr = br[r], si = bi[r], pr, pi, pm;
        for (jj = r + 1; jj < n; jj++) {
            double ar = Ar[r * n + jj], ai = Ai[r * n + jj], wr = w[2 * jj], wi = w[2 * jj + 1];
            sr -= ar * wr - ai * wi; si -= ar * wi + ai * wr;
        }
        pr = Ar[r * n + r]; pi = Ai[r * n + r]; pm = pr * pr + pi * pi;
        w[2 * r] = (sr * pr + si * pi) / pm; w[2 * r + 1] = (si * pr - sr * pi) / pm;
    }
    return 1;
}

static void pp_ref(int k, double *i, double *q) { double a = v34_pp_phase(k); *i = cos(a); *q = sin(a); }

static void job_free(v34p *p)
{
    v34_job *j = p->job;
    int k;
    if (!j) return;
    for (k = 0; k < j->nrows; k++) SM_FREE(j->rows[k]);
    SM_FREE(j->rows);
    free(j);
    p->job = 0;
}

static void job_start(v34p *p, i32 ppAt, const int *deltas, int nd, double bnd, int wide)
{
    v34_job *j = SM_NEW(v34_job);
    int k, dmin = deltas[0], dmax = deltas[0];
    job_free(p);
    for (k = 0; k < nd && k < JOB_FITS; k++) {
        j->deltas[k] = deltas[k];
        if (deltas[k] < dmin) dmin = deltas[k];
        if (deltas[k] > dmax) dmax = deltas[k];
    }
    j->nd = k;
    j->p3gen = p->p3.gen; j->wide = wide; j->bound = bnd;
    j->r = &p->sRef; j->ppAt = ppAt;
    j->row0 = ppAt + dmin + PP_SKIPPED;
    j->nrows = (dmax - dmin) + PP_SOLVED;
    j->rows = SM_NEWN(double *, j->nrows);
    p->job = j;
}

/* the sRef the job works on is no longer the modem's: keep it as the job's own */
static void sref_detach(v34p *p)
{
    if (p->job && p->job->r == &p->sRef) { p->job->rcopy = p->sRef; p->job->r = &p->job->rcopy; }
}

static void pp_refine(v34p *p, v34_job *jb, fit *best)
{
    const i32 k0 = PP_SKIPPED, k1 = PP_SKIPPED + PP_SOLVED;
    v34_trk *t = trk(p);
    double (*base)[2] = jb->rb, (*tg)[2] = jb->tg, e[2], l[2], turn, er = 0, pw = 0, w[2 * EQ_N], y[2];
    i32 end = jb->ppAt + k1 + best->d, idx0 = jb->ppAt + best->d + k0;
    int k, half = PP_SOLVED >> 1, s;
    for (k = k0; k < k1; k++) {
        i32 idx = jb->ppAt + best->d + k;
        double pi, pq, g = p->g_pp, th = t->dth * (idx - end), c = cos(th), sn = sin(th);
        pp_ref((int)k, &pi, &pq);
        base[k - k0][0] = (pi * c - pq * sn) * g; base[k - k0][1] = (pi * sn + pq * c) * g;
    }
    for (s = 0; s < 2; s++) {
        double lr = 0, li = 0;
        int a = s ? half : 0, b = s ? PP_SOLVED : half;
        for (k = a; k < b; k++) {
            eq_out(best->w, job_row(p, jb, idx0 + k), y);
            lr += y[0] * base[k][0] + y[1] * base[k][1]; li += y[1] * base[k][0] - y[0] * base[k][1];
        }
        if (s) { l[0] = lr; l[1] = li; } else { e[0] = lr; e[1] = li; }
    }
    turn = atan2(l[1] * e[0] - l[0] * e[1], l[0] * e[0] + l[1] * e[1]) / half;
    {
        /* the refined targets go where the solve's were: those are spent */
        double (*keep)[2] = jb->keep;
        memcpy(keep, tg, sizeof jb->keep);
        for (k = 0; k < PP_SOLVED; k++) {
            double th = turn * (k - PP_SOLVED), c = cos(th), sn = sin(th);
            tg[k][0] = base[k][0] * c - base[k][1] * sn; tg[k][1] = base[k][0] * sn + base[k][1] * c;
        }
        memset(&jb->L, 0, sizeof jb->L);
        for (k = 0; k < PP_SOLVED; k++) gram_add(&jb->L, job_row(p, jb, idx0 + k), 1);
        if (gram_solve(p, jb, &jb->L, idx0, tg, w)) {
            for (k = 0; k < PP_SOLVED; k++) {
                eq_out(w, job_row(p, jb, idx0 + k), y);
                er += (y[0] - tg[k][0]) * (y[0] - tg[k][0]) + (y[1] - tg[k][1]) * (y[1] - tg[k][1]);
                pw += tg[k][0] * tg[k][0] + tg[k][1] * tg[k][1];
            }
            if (er / pw < best->mse) { memcpy(best->w, w, sizeof w); best->mse = er / pw; t->dth += turn; }
        }
        memcpy(tg, keep, sizeof jb->keep);
    }
}

static int rot_at(v34p *p, v34_sref *r, i32 k, i32 endd)
{
    double row[2 * EQ_N], y[2], z[2], ref[2], bd = -HUGE_VAL, th, c, sn;
    int q, rot = 0;
    v34_trk *t = trk(p);
    eq_row(p, r->base, k, row);
    eq_out(p->eq.w, row, y);
    th = -t->dth * (k - endd); c = cos(th); sn = sin(th);
    z[0] = y[0] * c - y[1] * sn; z[1] = y[0] * sn + y[1] * c;
    for (q = 0; q < 4; q++) {
        double dt;
        eq_target(r, q, ref);
        dt = z[0] * ref[0] + z[1] * ref[1];
        if (dt > bd) { bd = dt; rot = q; }
    }
    return rot;
}

static int is_s(int q) { return q == 0 || q == 3; }

/* one step of the solve: 0 more to do, 1 done (result in *ok) */
static int job_next(v34p *p, int *ok)
{
    v34_job *jb = p->job;
    const i32 k0 = PP_SKIPPED, k1 = PP_SKIPPED + PP_SOLVED;
    v34_trk *t = trk(p);
    v34_sref *r = jb->r;
    int k;
    if (jb->pc == 0) {
        for (k = k0; k < k1; k++) {
            double pi, pq, g = p->g_pp, th = t->dth * (k - k1), c = cos(th), sn = sin(th);
            pp_ref(k, &pi, &pq);
            jb->tg[k - k0][0] = (pi * c - pq * sn) * g; jb->tg[k - k0][1] = (pi * sn + pq * c) * g;
        }
        jb->haveG = 0; jb->di = 0; jb->nf = 0;
        jb->pc = 1;
    }
    if (jb->pc == 1) {
        while (jb->di < jb->nd) {
            int d = jb->deltas[jb->di++];
            i32 idx0 = jb->ppAt + d + k0;
            fit *f = &jb->fits[jb->nf];
            double e = 0, pw = 0, num = 0, den = 0, y[2];
            if (jb->haveG && d == jb->gd + 1) {
                gram_add(&jb->G, job_row(p, jb, jb->ppAt + jb->gd + k0), -1);
                gram_add(&jb->G, job_row(p, jb, jb->ppAt + d + k1 - 1), 1);
            } else {
                memset(&jb->G, 0, sizeof jb->G);
                for (k = 0; k < PP_SOLVED; k++) gram_add(&jb->G, job_row(p, jb, idx0 + k), 1);
                jb->haveG = 1;
            }
            jb->gd = d;
            if (!gram_solve(p, jb, &jb->G, idx0, jb->tg, f->w)) continue;
            for (k = 0; k < PP_SOLVED; k++) {
                eq_out(f->w, job_row(p, jb, idx0 + k), y);
                e += (y[0] - jb->tg[k][0]) * (y[0] - jb->tg[k][0]) + (y[1] - jb->tg[k][1]) * (y[1] - jb->tg[k][1]);
                pw += jb->tg[k][0] * jb->tg[k][0] + jb->tg[k][1] * jb->tg[k][1];
            }
            f->mse = e / pw;
            for (k = 0; k < EQ_N; k++) {
                double q = f->w[2 * k] * f->w[2 * k] + f->w[2 * k + 1] * f->w[2 * k + 1];
                num += q * (k - 2 * EQ_L) / 2; den += q;
            }
            f->delay = num / (den ? den : 1);
            f->d = d; f->off = fabs(f->delay);
            jb->nf++;
            return 0;
        }
        jb->pc = 2;
        return 0;
    }
    if (jb->pc == 2) {
        double least = HUGE_VAL;
        jb->best = -1;
        for (k = 0; k < jb->nf; k++) if (jb->fits[k].mse < least) least = jb->fits[k].mse;
        for (k = 0; k < jb->nf; k++)
            if (jb->fits[k].mse <= PP_TIE * least && (jb->best < 0 || jb->fits[k].off < jb->fits[jb->best].off)) jb->best = k;
        jb->pc = 3;
        if (jb->best >= 0) { pp_refine(p, jb, &jb->fits[jb->best]); return 0; }
    }
    {
        fit *best = jb->best >= 0 ? &jb->fits[jb->best] : 0;
        v34_eq *eq = &p->eq;
        i32 end = jb->ppAt + k1, sbarAt, endd;
        double acc[2][2], row[2 * EQ_N], y[2];
        int cnt[2], first = -1;
        p->have_ppFit = best != 0;
        if (best) { p->ppFit_mse = best->mse; p->ppFit_d = best->d; p->ppFit_delay = best->delay; }
        if (!best || best->mse > jb->bound) { *ok = 0; return 1; }
        memcpy(eq->w, best->w, sizeof eq->w);
        memcpy(p->ppTaps, best->w, sizeof p->ppTaps); p->have_ppTaps = 1;
        eq_clear(eq);
        endd = end + best->d;
        t->th = t->dth * (r->idx - endd); t->c = cos(t->th); t->s = sin(t->th);
        t->pow = 0; t->have_pz = 0;
        sbarAt = jb->ppAt - P3_SBAR_SYMBOLS + best->d;
        memset(acc, 0, sizeof acc); cnt[0] = cnt[1] = 0;
        for (k = (int)SM_MAX(EQ_L + 2, sbarAt - 48); k < sbarAt - 4; k++) {
            double th, c, sn;
            int pp;
            eq_row(p, r->base, k, row);
            eq_out(eq->w, row, y);
            th = -t->dth * (k - endd); c = cos(th); sn = sin(th);
            pp = k & 1;
            acc[pp][0] += y[0] * c - y[1] * sn; acc[pp][1] += y[0] * sn + y[1] * c; cnt[pp]++;
        }
        if (cnt[0] && cnt[1]) {
            r->a[0] = acc[0][0] / cnt[0]; r->a[1] = acc[0][1] / cnt[0];
            r->b[0] = acc[1][0] / cnt[1]; r->b[1] = acc[1][1] / cnt[1];
            r->have_eqB = 0;
        }
        for (k = (int)(sbarAt - 8); k <= sbarAt + 8 && first < 0; k++) {
            if (!is_s(rot_at(p, r, k, endd)) && is_s(rot_at(p, r, k - 1, endd)) && is_s(rot_at(p, r, k - 2, endd)) &&
                !is_s(rot_at(p, r, k + 1, endd))) first = rot_at(p, r, k, endd);
        }
        if (first >= 0) {
            v34_p3rx *p3 = &p->p3;
            p3->sCount = SM_MAX(p3->sCount, 1);
            if (p3->sbarCount == 0) { p3->sbarCount = 1; p3->inS = 0; }
            p3->runFirstRot = first;
            p3->parityKnown = 0;
            v34i_resolve_p3_parity(p3);
        }
        eq->trained = EQ_COARSE;
        eq->epsSum = 0; eq->epsN = 0;
        *ok = 1;
        return 1;
    }
}

/* ---- Phase 3 and 4: the receiver ---------------------------------------------------- */
static void p3_symbol(v34p *p, int rot, i32 symIdx);
static void reneg_tx(v34p *p);

static void wide_candidates(v34p *p, v34_sref *r, i32 ppAt, int *out, int *nout)
{
    double sc[2 * PP_WIDE + 1];
    int order[2 * PP_WIDE + 1], d, k, n = 0, t;
    for (d = -PP_WIDE; d <= PP_WIDE; d++) {
        double sr = 0, si = 0, x[2], pi, pq;
        for (k = PP_SKIPPED; k < PP_SKIPPED + PP_SOLVED; k++) {
            sym_into(p, r->base, ppAt + d + k, x);
            pp_ref(k, &pi, &pq);
            sr += x[0] * pi + x[1] * pq; si += x[1] * pi - x[0] * pq;
        }
        sc[d + PP_WIDE] = sr * sr + si * si;
        order[d + PP_WIDE] = d;
    }
    /* a stable sort, greatest first */
    for (k = 1; k < 2 * PP_WIDE + 1; k++) {
        int o = order[k], j = k;
        double v = sc[o + PP_WIDE];
        while (j > 0 && sc[order[j - 1] + PP_WIDE] < v) { order[j] = order[j - 1]; j--; }
        order[j] = o;
    }
    for (t = 0; t < PP_WIDE_TRIES; t++) {
        int e;
        for (e = order[t] - 1; e <= order[t] + 1; e++) {
            int dup = 0, q;
            for (q = 0; q < n; q++) if (out[q] == e) dup = 1;
            if (!dup) out[n++] = e;
        }
    }
    *nout = n;
}

static void raw_sbar(v34p *p, v34_sref *r, i32 idx)
{
    v34_p3rx *q = &p->p3;
    int md = p->peerMdSymbols > 0;
    double x[2], y[2], c, nx, ny;
    if (q->have_ppAt || q->sbarCount > v34i_pp_sbar(p) - 1 || (!md && q->sbarCount != 0) || (md && !q->inS && !q->mdRehunt)) return;
    sym_into(p, r->base, idx, x);
    if (q->nraw == 3) { memmove(q->rawHist[0], q->rawHist[1], sizeof(q->rawHist[0]) * 2); q->nraw = 2; }
    q->rawHist[q->nraw][0] = x[0]; q->rawHist[q->nraw][1] = x[1]; q->nraw++;
    if (q->nraw < 3) return;
    y[0] = q->rawHist[0][0]; y[1] = q->rawHist[0][1];
    nx = sm_hypot(x[0], x[1]) * sm_hypot(y[0], y[1]);
    c = (x[0] * y[0] + x[1] * y[1]) / (nx ? nx : 1);
    if (q->have_rawDip) {
        if (q->rawSeen == 0 && c < q->rawDipC) { q->rawDipC = c; q->rawDip = idx; return; }
        q->rawSeen++;
        if (c > 0.5) q->rawUp++;
        if (q->rawUp >= RAW_SBAR_RUN && q->sbarCount == v34i_pp_sbar(p) - 1) {
            q->have_ppAt = 1; q->ppAt = q->rawDip + P3_SBAR_SYMBOLS; return;
        }
        if (q->rawUp >= RAW_SBAR_RUN) {
            q->sbarCount = 1; q->inS = 0; q->have_sEnd = 0;
            q->have_lastSbarEnd = 1; q->lastSbarEnd = q->rawDip + P3_SBAR_SYMBOLS;
            q->have_rawDip = 0; q->rawS = 0; q->nraw = 0;
            return;
        }
        if (q->rawSeen >= RAW_SBAR_OF) { q->have_rawDip = 0; q->rawS = 0; }
        return;
    }
    if (c > 0.5) { q->rawS++; q->rawMid = 0; return; }
    if (c < -0.3 && q->rawS >= RAW_S_RUN) { q->have_rawDip = 1; q->rawDip = idx; q->rawDipC = c; q->rawSeen = 0; q->rawUp = 0; return; }
    if (q->rawMid >= 0 && ++q->rawMid > 3) q->rawS = 0;
    (void)ny;
}

static void hunt_sbar(v34p *p)
{
    const int CONFIRM = 16;
    const v34_fe *f = p->fe;
    double SPS = f->SPS, need = ceil((CONFIRM + 4) * SPS + f->SPAN * SPS);
    v34_sref *r;
    i32 end;
    int taken = 0;
    if (p->rxLen < need) return;
    while (!p->have_sRef) {
        i32 onset = scan_onset(p);
        double best, bestScore = -1, lo, centre, sIQ[16][2], pw = 0, rep = 0, acc[2][2];
        int m, j, cnt[2];
        if (onset < 0) return;
        if (onset + (CONFIRM + 4) * SPS + f->SPAN * SPS >= p->rxBase + p->rxLen) return;
#define SCORE(bo, out) do { int kk_; out = 0; for (kk_ = 0; kk_ < 12; kk_++) out += sym_mag(p, bo, kk_); } while (0)
#define REJECT() do { p->onsetHit = (i32)ceil(onset + 4 * SPS); } while (0)
        best = onset;
        lo = onset - 2 * SPS; if (lo < 0) lo = 0;
        for (m = 0; lo + m * SPS / 8 <= onset + 2 * SPS; m++) {
            double bo = lo + m * SPS / 8, sc;
            SCORE(bo, sc);
            if (sc > bestScore) { bestScore = sc; best = bo; }
        }
        centre = best;
        for (m = -8; m <= 8; m++) {
            double bo = centre + m * SPS / 64, sc;
            if (m == 0 || bo < lo || bo > onset + 2 * SPS) continue;
            SCORE(bo, sc);
            if (sc > bestScore) { bestScore = sc; best = bo; }
        }
        for (j = 0; j < CONFIRM; j++) sym_into(p, best, j, sIQ[j]);
        for (j = 0; j < CONFIRM; j++) pw += sIQ[j][0] * sIQ[j][0] + sIQ[j][1] * sIQ[j][1];
        pw /= CONFIRM;
        if (pw < 1e-12) { REJECT(); continue; }
        for (j = 2; j < CONFIRM; j++)
            rep += (sIQ[j][0] - sIQ[j - 2][0]) * (sIQ[j][0] - sIQ[j - 2][0]) + (sIQ[j][1] - sIQ[j - 2][1]) * (sIQ[j][1] - sIQ[j - 2][1]);
        if (rep / (CONFIRM - 2) > 0.05 * pw) { REJECT(); continue; }
        {
            double ev[2] = { 0, 0 }, od[2] = { 0, 0 }, h = CONFIRM / 2, mean, diff;
            for (j = 0; j < CONFIRM; j++) { double *t = (j & 1) ? od : ev; t[0] += sIQ[j][0]; t[1] += sIQ[j][1]; }
            mean = sm_hypot(ev[0] + od[0], ev[1] + od[1]) / (2 * h);
            diff = sm_hypot(ev[0] - od[0], ev[1] - od[1]) / (2 * h);
            if (diff * diff < 0.1 * pw || mean < 0.25 * diff || mean > 4 * diff) { REJECT(); continue; }
        }
        memset(acc, 0, sizeof acc); cnt[0] = cnt[1] = 0;
        for (j = 0; j < CONFIRM; j++) { int q = j & 1; acc[q][0] += sIQ[j][0]; acc[q][1] += sIQ[j][1]; cnt[q]++; }
        { v34_trk *t = trk(p); t->th = 0; t->c = 1; t->s = 0; t->acc = 0; }
        memset(&p->sRef, 0, sizeof p->sRef);
        p->sRef.base = best; p->sRef.idx = CONFIRM;
        p->sRef.a[0] = acc[0][0] / cnt[0]; p->sRef.a[1] = acc[0][1] / cnt[0];
        p->sRef.b[0] = acc[1][0] / cnt[1]; p->sRef.b[1] = acc[1][1] / cnt[1];
        p->have_sRef = 1;
        p->sMag = sqrt(pw);
        if (p->have_ppTaps) eq_from_solved(p, &p->sRef);
#undef SCORE
#undef REJECT
    }
    r = &p->sRef;
    end = p->rxBase + p->rxLen - 1;
    for (;;) {
        double s[2], t[2], pos;
        int bestRot = 0, rot, lost;
        double bestDot = -HUGE_VAL;
        v34_p3rx *q;
        if (p->job) {
            if (p->job->p3gen != p->p3.gen) job_free(p);
            else {
                int ok = 0, wide;
                if (!job_next(p, &ok)) return;
                wide = p->job->wide;
                job_free(p);
                if (!wide && !ok) p->p3.ppWide = 1;
            }
        }
        if (++taken > P3_CATCHUP) return;
        pos = sym_pos(p, r->base, r->idx + EQ_L);
        if (pos + f->SPAN / 2.0 * SPS >= end) return;
        trk_derotate(p, eq_apply(p, r->base, r->idx), p->trkY);
        s[0] = p->trkY[0]; s[1] = p->trkY[1];
        r->idx++;
        for (rot = 0; rot < 4; rot++) {
            double ref[2], dot;
            if (rot == 0) { ref[0] = r->a[0]; ref[1] = r->a[1]; }
            else if (rot == 3) { ref[0] = r->b[0]; ref[1] = r->b[1]; }
            else if (rot == 2) { ref[0] = -r->a[0]; ref[1] = -r->a[1]; }
            else { ref[0] = -r->b[0]; ref[1] = -r->b[1]; }
            dot = s[0] * ref[0] + s[1] * ref[1];
            if (dot > bestDot) { bestDot = dot; bestRot = rot; }
        }
        {
            double ei, eqq, r2, e2, pa, rr, tf[2];
            int nearby;
            eq_target(r, bestRot, t);
            ei = t[0] - s[0]; eqq = t[1] - s[1];
            r2 = t[0] * t[0] + t[1] * t[1];
            e2 = ei * ei + eqq * eqq;
            lost = in_drop(p, r->base, r->idx - 1);
            if (e2 < EQ_GATE * r2 && !lost) {
                v34_eq *eqs = &p->eq;
                trk_rotate(p, t[0], t[1], tf);
                eq_update(p, tf[0], tf[1], eqs->trained < EQ_COARSE ? EQ_MU_TRAIN : EQ_MU_FINE);
                if (++eqs->trained > EQ_COARSE + EQ_SETTLE) { eqs->epsSum += e2 / r2; eqs->epsN++; }
            }
            pa = atan2(t[0] * s[1] - t[1] * s[0], t[0] * s[0] + t[1] * s[1]);
            rr = (s[0] * s[0] + s[1] * s[1]) / r2;
            nearby = !lost && fabs(pa) < TRK_GATE && rr > 0.4 && rr < 2.5;
            if (nearby) trk_phase(p, pa);
            r->nb = trk_timing(p, r->base, s, nearby ? t : 0);
        }
        r->base = r->nb;
        p3_symbol(p, bestRot, r->idx - 1);
        if (p->rxPhase != 0) return;
        q = &p->p3;
        if (p->peerMdSymbols > 0 && q->sbarCount == 1 && !q->mdRehunt && q->have_lastSbarEnd &&
            r->idx >= q->lastSbarEnd + p->peerMdSymbols - MD_REHUNT_EARLY) {
            i32 at = (i32)floor(sym_pos(p, r->base, r->idx));
            q->mdRehunt = 1;
            sref_detach(p);
            p->have_sRef = 0;
            eq_reset(p);
            p->onsetHit = SM_MAX(0, at);
            q->dec_prev = -1; q->have_anchor = 0; q->runKind = RK_NONE; q->runLen = 0;
            q->lastRot = -1; q->parityKnown = 0;
            q->nraw = 0; q->rawS = 0; q->have_rawDip = 0;
            return;
        }
        raw_sbar(p, r, r->idx - 1);
        if (q->have_ppAt && !q->ppSolved && r->idx >= q->ppAt + PP_SKIPPED + PP_SOLVED + PP_SEARCH + 2) {
            int d[2 * PP_SEARCH + 1], k;
            q->ppSolved = 1;
            for (k = -PP_SEARCH; k <= PP_SEARCH; k++) d[k + PP_SEARCH] = k;
            job_start(p, q->ppAt, d, 2 * PP_SEARCH + 1, PP_ENOUGH, 0);
        }
        if (q->have_ppAt && q->ppWide && r->idx >= q->ppAt + PP_SKIPPED + PP_SOLVED + PP_WIDE + 2) {
            int d[JOB_FITS], n = 0, k, has = 0;
            q->ppWide = 0;
            wide_candidates(p, r, q->ppAt, d, &n);
            if (p->have_ppFit) {
                for (k = 0; k < n; k++) if (d[k] == p->ppFit_d) has = 1;
                if (!has) d[n++] = p->ppFit_d;
            }
            job_start(p, q->ppAt, d, n, PP_NOISY, 1);
        }
    }
}

static void p3_sbar_found(v34p *p, i32 ppAt)
{
    v34_p3rx *q = &p->p3;
    q->sbarCount++;
    q->inS = 0;
    q->have_sEnd = 0;
    q->have_lastSbarEnd = 1; q->lastSbarEnd = ppAt;
    if (q->sbarCount == v34i_pp_sbar(p) && !q->ppSolved) { q->have_ppAt = 1; q->ppAt = ppAt; }
    v34i_resolve_p3_parity(q);
    if (p->have_reneg && !p->rn_txStarted) reneg_tx(p);
}

static int e_armed(v34p *p)
{
    if (p->hk.has_p4) return p->hk.ackSeen ? !!p->hk.ackSeen(p->hk.ctx) : 0;
    return p->have_peerMPPrime;
}

static void enter_data_rx(v34p *p, i32 b1);
static void accept_mp(v34p *p, const v34_mp *mp);

static void hunt_e(v34p *p)
{
    v34_p3rx *q = &p->p3;
    i32 end;
    if (p->rxPhase != 0 || !q->have_anchor || !e_armed(p)) return;
    if (!q->have_eScan || q->eScan < q->trimmed) { q->have_eScan = 1; q->eScan = q->trimmed; q->eRun = 0; }
    end = q->trimmed + q->nbits;
    for (; q->eScan < end; q->eScan++) {
        q->eRun = q->bits[q->eScan - q->trimmed] ? q->eRun + 1 : 0;
        if (q->eRun == E_BITS) {
            i32 sym = q->anchor_sym + (i32)floor((q->eScan - q->anchor_abs) / 2.0);
            p->peerE = 1;
            enter_data_rx(p, sym + 1);
            return;
        }
    }
}

static void p3_trim(v34_p3rx *q, i32 drop)
{
    memmove(q->bits, q->bits + drop, (size_t)(q->nbits - drop));
    q->nbits -= drop; q->trimmed += drop;
}

static void hunt_mp(v34p *p)
{
    v34_p3rx *q = &p->p3;
    u8 *b = q->bits;
    i32 i, nb = q->nbits, at = -1;
    int len = MP_BITS;
    v34_mp mp;
    if (p->hk.has_p4 || p->have_peerMPPrime) return;
    i = p->mpScan - q->trimmed; if (i < 0) i = 0;
    for (; i + MP_BITS <= nb; i++) {
        int k, ones = 1;
        if (b[i + BF_SYNC_BITS] != 0) continue;
        for (k = 0; k < BF_SYNC_BITS; k++) if (b[i + k] != 1) { ones = 0; break; }
        if (!ones) continue;
        if (b[i + 18] == 1) {
            if (i + MP1_BITS > nb) break;
            len = MP1_BITS;
            if (v34_mp1_crc(b, (int)i) == bf_get(b + i, MP1_CRC_START + 1, MP1_CRC_START + 16)) { at = i; break; }
        } else {
            len = MP_BITS;
            if (v34_mp_crc(b, (int)i) == bf_get(b + i, MP_CRC_START + 1, MP_CRC_START + 16)) { at = i; break; }
        }
    }
    p->mpScan = i + q->trimmed;
    if (at < 0) return;
    v34_mp_parse(b + at, len, &mp);
    if (mp.type != 0 && mp.type != 1) return;
    accept_mp(p, &mp);
    if (mp.ack) { p->peerMPPrime = mp; p->have_peerMPPrime = 1; }
    p3_trim(q, at + len);
    p->mpScan = q->trimmed;
}

static void hunt_j(v34p *p, int bit)
{
    v34_p3rx *q = &p->p3;
    static const u32 J_WIN_4 = 0x09910991UL, J_WIN_16 = 0x0d910d91UL;
    q->jWin = ((q->jWin << 1) | (u32)bit) & 0xffffffffUL;
    q->jHave = SM_MIN(32, q->jHave + 1);
    if (!p->peerJ && q->jHave == 32) {
        if (q->jWin == J_WIN_4) p->peerJ = 4;
        else if (q->jWin == J_WIN_16) p->peerJ = 16;
    }
}

static void p3_symbol(v34p *p, int rot, i32 symIdx)
{
    v34_p3rx *q = &p->p3;
    int isS = rot == 0 || rot == 3, isSbar = rot == 1 || rot == 2;
    int kind = isS ? RK_S : isSbar ? RK_SBAR : RK_NONE, z;
    if (q->runKind == RK_S && q->runLen >= P3_RUN_CONFIRM && kind != RK_S) { q->have_sEnd = 1; q->sEnd = symIdx; q->sbarSeen = 0; }
    if (q->have_sEnd && q->inS) {
        i32 k = symIdx - q->sEnd;
        if (k < SBAR_TOL_WIN) { if (isSbar) q->sbarSeen++; }
        else if (k == SBAR_TOL_WIN) {
            if (q->sbarSeen >= SBAR_TOL_MIN) p3_sbar_found(p, q->sEnd + P3_SBAR_SYMBOLS);
            q->have_sEnd = 0;
        }
    }
    if (kind != RK_NONE && kind == q->runKind && rot != q->lastRot) q->runLen++;
    else { q->runKind = kind; q->runLen = 1; q->runFirstRot = rot; }
    q->lastRot = rot;
    if (q->runLen == P3_RUN_CONFIRM) {
        if (q->runKind == RK_S) { q->sCount++; q->inS = 1; }
        else if (q->runKind == RK_SBAR && q->inS) p3_sbar_found(p, symIdx - (P3_RUN_CONFIRM - 1) + P3_SBAR_SYMBOLS);
    }
    z = q->reflect ? (3 - rot) & 3 : rot;
    if (q->dec_prev < 0) { q->dec_prev = z; return; }
    {
        int In = (z - q->dec_prev + 4) & 3, bb[2], k;
        q->dec_prev = z;
        bb[0] = In & 1; bb[1] = (In >> 1) & 1;
        for (k = 0; k < 2; k++) {
            int ob = v34i_descramble(&q->des3, p->rxTap, bb[k]);
            if (!q->have_anchor) { q->have_anchor = 1; q->anchor_abs = q->trimmed + q->nbits; q->anchor_sym = symIdx; }
            q->bits[q->nbits++] = (u8)ob;
            if (q->parityKnown) hunt_j(p, ob);
        }
        if (q->nbits > P3_BIT_CAP) p3_trim(q, q->nbits - P3_BIT_CAP);
        hunt_mp(p);
        hunt_e(p);
    }
}

/* ---- data mode receive -------------------------------------------------------------- */
static void enter_data_rx(v34p *p, i32 b1)
{
    v34_sref *r = &p->sRef;
    v34_ip tx;
    double t2;
    if (!p->have_sRef) return;
    tx = v34_rot_cw(P3_P0_CW[0], p->p3.reflect ? 3 : 0);
    v34i_use_rate(p, 2);
    t2 = (double)(tx.i * tx.i + tx.q * tx.q) * p->rxD->p3GainS;
    p->gr = (r->a[0] * tx.i + r->a[1] * tx.q) / t2;
    p->gi = (r->a[1] * tx.i - r->a[0] * tx.q) / t2;
    p->g2 = p->gr * p->gr + p->gi * p->gi; if (!p->g2) p->g2 = 1e-9;
    p->bpos = r->base;
    p->symIdx = b1;
    p->nrxPts = 0;
    p->rxFrameIdx = 0;
    v34_coder_reset(&p->rxCoder);
    if (!p->vit) p->vit = SM_NEW(v34_vit);
    v34_vit_init(p->vit, p->rxD->cfg->J, p->rxD->cfg->P);
    p->nvh = 0;
    p->frameLost = 0;
    p->des = 0;
    p->noutbits = 0;
    p->nhold = 0;
    p->uState = 0; p->uArmed = 0; p->uMarks = 0;
    p->rxData = 1;
    p->rxErrFast = 0; p->clamp104 = 0; p->rxErrSlow = 0; p->unsat = 0; p->marginal = 0;
    p->acq = 1;
    p->rxPhase = 1;
    p->have_sw = 0;
    p->startupRetrains = 0;
    p->rateSetAt = p->ecRx; p->better = 0;
    if (p->have_forwardFrom) {
        p->forwardBackoff = p->rxD->bitRate <= p->forwardFrom ? (p->forwardBackoff ? p->forwardBackoff : 1) * 2 : 1;
        p->have_forwardFrom = 0;
    }
    if (p->retraining) {
        p->retraining = 0; p->have_reneg = 0;
        if (p->ready) v34i_emit_ev(p, PEV_RETRAINED, p->rate, 0);
    }
    if (!p->ready) { p->ready = 1; v34i_emit_ev(p, PEV_READY, p->rate, 0); }
}

static void push_outbit(v34p *p, int b)
{
    if (p->noutbits == p->capoutbits) {
        p->capoutbits = p->capoutbits ? p->capoutbits * 2 : 256;
        p->outbits = (u8 *)sm_realloc(p->outbits, (size_t)p->capoutbits);
    }
    p->outbits[p->noutbits++] = (u8)b;
}

static void rx_release(v34p *p, int all)
{
    int k = 0, j;
    while (k < p->nhold && (all || p->hold[k].sym <= p->symIdx - RN_REWIND)) {
        for (j = 0; j < p->hold[k].n; j++) push_outbit(p, p->hold[k].bits[j]);
        k++;
    }
    if (k) { memmove(p->hold, p->hold + k, sizeof(p->hold[0]) * (size_t)(p->nhold - k)); p->nhold -= k; }
}

static void uart_consume(v34p *p)
{
    i32 i;
    if (p->link) {
        for (i = 0; i < p->noutbits; i++) if (p->rxData) p->link->feed_bit(p->link->ctx, p->outbits[i]);
        p->noutbits = 0;
        return;
    }
    for (i = 0; i < p->noutbits; i++) {
        int bit = p->outbits[i];
        if (p->uState == 0) {
            if (bit == 1) { if (!p->uArmed && p->uMarks < 255 && ++p->uMarks >= UART_ARM_MARKS) p->uArmed = 1; }
            else if (p->uArmed) { p->uState = 1; p->uBit = 0; p->uByte = 0; }
        } else if (p->uState == 1) {
            p->uByte |= bit << p->uBit; p->uBit++;
            if (p->uBit == 8) p->uState = 2;
        } else {
            if (bit == 1) {
                u8 c = (u8)(p->uByte & 0xff);
                p->uState = 0;
                if (p->rxData) sm_proto_emit_data(&p->base, &c, 1);
            } else { p->uState = 0; p->uArmed = 0; p->uMarks = 0; }
        }
    }
    p->noutbits = 0;
}

static int pt_label(const v34_cfg *c, double i, double q, int *rot, v34_ip *rep)
{
    int ii, qq;
    if (fabs(i) > 30000 || fabs(q) > 30000) {
        /* far off any constellation: only the rotation matters */
        int a = (int)fmod(fmod(i, 4) + 4, 4), b = (int)fmod(fmod(q, 4) + 4, 4);
        *rot = a == 1 ? (b == 1 ? 0 : 1) : (b == 3 ? 2 : 3);
        return -1;
    }
    ii = (int)i; qq = (int)q;
    v34_inv_rot(ii, qq, rep, rot);
    return v34_label_of(c, rep->i, rep->q);
}

static void rx_point(v34p *p, sm_pt decided, sm_pt hard, int lost)
{
    const v34_cfg *cfg = p->rxD->cfg;
    sm_pt pt = decided;
    int rot;
    v34_ip rep;
    if (lost) p->frameLost = 1;
    if (pt_label(cfg, pt.i, pt.q, &rot, &rep) < 0) pt = hard;
    if (pt_label(cfg, pt.i, pt.q, &rot, &rep) < 0) {
        v34_ip q = v34_rot_cw(cfg->quarter[0], rot);
        pt.i = q.i; pt.q = q.q;
        p->strayPoints++;
    }
    p->rxPts[p->nrxPts++] = pt;
    if (p->nrxPts == SYMS_PER_FRAME) {
        int inB1 = p->rxFrameIdx < cfg->P, high = v34_is_high(cfg, p->rxFrameIdx++), n, b, nh = 0;
        u8 fbits[200], held[200];
        n = v34_coder_decode(&p->rxCoder, p->rxPts, high, fbits);
        p->nrxPts = 0;
        for (b = 0; b < n; b++) {
            int ob = v34i_descramble(&p->des, p->rxTap, fbits[b]);
            if (!inB1) held[nh++] = (u8)(p->clamp104 || p->frameLost ? 1 : ob);
        }
        p->frameLost = 0;
        if (nh) {
            if (p->nhold == (int)(sizeof p->hold / sizeof p->hold[0])) rx_release(p, 1);
            p->hold[p->nhold].sym = p->symIdx; p->hold[p->nhold].n = nh;
            memcpy(p->hold[p->nhold].bits, held, (size_t)nh);
            p->nhold++;
        }
        rx_release(p, 0);
        if (inB1 && p->rxFrameIdx == cfg->P) { p->uState = 0; p->uArmed = 1; p->uMarks = UART_ARM_MARKS; }
        uart_consume(p);
    }
}

static i32 data_cap(v34p *p, double margin)
{
    double eps = 2 * p->rxErrSlow / (p->rxD->meanE ? p->rxD->meanE : 1);
    i32 rates[20], best;
    int n = v34_rate_ladder(p, rates), k;
    best = n ? rates[0] : p->configuredRate;
    for (k = 0; k < n; k++) if (eps * v34i_data_cfg(p, rates[k], 0)->meanE <= RATE_SIGMA2_MAX * margin) best = rates[k];
    return best;
}

static void begin_reneg(v34p *p, int initiating, i32 maxBps);

static int step_down(v34p *p)
{
    i32 cur = p->rxD->bitRate, to = data_cap(p, RX_DOWN_MARGIN), rates[20];
    int n, k;
    if (to >= cur) {
        n = v34i_ladder(p, rates);
        to = -1;
        for (k = 0; k < n; k++) if (rates[k] < cur && rates[k] <= p->configuredRate) to = rates[k];
    }
    p->ownStepDown = 1;
    if (to < 0) { v34i_begin_retrain(p, "unsatisfactory"); return 1; }
    begin_reneg(p, 1, to); reneg_tx(p);
    return 0;
}

static int s_in_data(v34p *p, double xI, double xQ)
{
    double a1[2], a2[2], pw = xI * xI + xQ * xQ, d;
    int s;
    if (!p->have_sw) {
        memset(p->sw_h, 0, sizeof p->sw_h); p->sw_rep = 1; p->sw_turn = 0; p->sw_pow = 1; p->sw_held = 0;
        p->have_sw = 1;
    }
    a1[0] = p->sw_h[0][0]; a1[1] = p->sw_h[0][1]; a2[0] = p->sw_h[1][0]; a2[1] = p->sw_h[1][1];
    d = (xI - a2[0]) * (xI - a2[0]) + (xQ - a2[1]) * (xQ - a2[1]);
    p->sw_rep += (d - p->sw_rep) / RN_S_N;
    d = (xI - a1[0]) * (xI - a1[0]) + (xQ - a1[1]) * (xQ - a1[1]);
    p->sw_turn += (d - p->sw_turn) / RN_S_N;
    p->sw_pow += (pw - p->sw_pow) / RN_S_N;
    p->sw_h[1][0] = a1[0]; p->sw_h[1][1] = a1[1]; p->sw_h[0][0] = xI; p->sw_h[0][1] = xQ;
    s = p->sw_rep < RN_S_REP * p->sw_pow && p->sw_turn > RN_S_TURN * p->sw_pow;
    p->sw_held = s ? p->sw_held + 1 : 0;
    return p->sw_held >= RN_S_HELD;
}

static void reneg_rx(v34p *p);

static void process(v34p *p)
{
    const v34_fe *f = p->fe;
    if (p->rxPhase == 0) { hunt_sbar(p); return; }
    if (!p->acq) return;
    for (;;) {
        double pos = sym_pos(p, p->bpos, p->symIdx + EQ_L), s[2], xI, xQ;
        i32 end = p->rxBase + p->rxLen - 1, drop;
        sm_pt pt;
        int lost;
        if (pos + f->SPAN / 2.0 * f->SPS >= end) break;
        trk_derotate(p, eq_apply(p, p->bpos, p->symIdx), p->trkY);
        s[0] = p->trkY[0]; s[1] = p->trkY[1];
        xI = (s[0] * p->gr + s[1] * p->gi) / p->g2;
        xQ = (s[1] * p->gr - s[0] * p->gi) / p->g2;
        pt.i = v34_slice_odd(xI); pt.q = v34_slice_odd(xQ);
        lost = in_drop(p, p->bpos, p->symIdx);
        if (lost) p->bpos = trk_timing(p, p->bpos, 0, 0);
        else {
            double pp = pt.i * pt.i + pt.q * pt.q, k, tf[2], z[2], d[2], e2;
            k = 1 + RX_GAIN_MU * ((xI * pt.i + xQ * pt.q) / pp - 1);
            p->gr *= k; p->gi *= k;
            p->g2 = p->gr * p->gr + p->gi * p->gi; if (!p->g2) p->g2 = 1e-9;
            trk_rotate(p, p->gr * pt.i - p->gi * pt.q, p->gr * pt.q + p->gi * pt.i, tf);
            eq_update(p, tf[0], tf[1], EQ_MU_DATA);
            trk_phase(p, (xQ * pt.i - xI * pt.q) / pp);
            z[0] = xI; z[1] = xQ; d[0] = pt.i; d[1] = pt.q;
            p->bpos = trk_timing(p, p->bpos, z, d);
            e2 = ((xI - pt.i) * (xI - pt.i) + (xQ - pt.q) * (xQ - pt.q)) / 2;
            p->rxErrFast += (e2 - p->rxErrFast) / RX_CLAMP_N;
            if (p->rxErrFast > RX_CLAMP_ON) p->clamp104 = 1;
            else if (p->rxErrFast < RX_CLAMP_OFF) p->clamp104 = 0;
            p->rxErrSlow += (e2 - p->rxErrSlow) / RX_UNSAT_N;
            p->unsat = p->rxErrSlow > RX_UNSAT ? p->unsat + 1 : 0;
            p->marginal = p->rxErrSlow > RX_FALLBACK ? p->marginal + 1 : 0;
            if (p->marginal > f->BAUD && !p->retraining && !p->noRetrain && p->unsat < p->marginal - f->BAUD / 2) {
                p->marginal = 0;
                if (step_down(p)) return;
            }
            if ((p->symIdx & (RX_FORWARD_EVERY - 1)) == 0 && p->ownStepDown && p->rxD->bitRate < p->configuredRate &&
                !p->retraining && !p->noRetrain && p->unsat == 0 && p->marginal == 0) {
                i32 to = data_cap(p, RX_FORWARD_MARGIN);
                double gap = (double)RX_CHANGE_GAP_S * SR * (p->forwardBackoff ? p->forwardBackoff : 1);
                p->better = to > p->rxD->bitRate ? p->better + RX_FORWARD_EVERY : 0;
                if (p->better > RX_FORWARD_S * f->BAUD && p->ecRx - p->rateSetAt > gap) {
                    p->better = 0;
                    p->have_forwardFrom = 1; p->forwardFrom = p->rxD->bitRate;
                    begin_reneg(p, 1, to); reneg_tx(p);
                }
            }
            if (p->unsat > f->BAUD && !p->retraining && !p->noRetrain) { p->ownStepDown = 1; v34i_begin_retrain(p, "unsatisfactory"); return; }
        }
        if ((!p->noRetrain || p->renegInData) && !(p->have_reneg && p->rn_rxStarted) && s_in_data(p, xI, xQ)) {
            if (!p->have_reneg) { begin_reneg(p, 0, 0); p->ownStepDown = 0; }
            p->clamp104 = 1;
            reneg_rx(p);
            return;
        }
        p->symIdx++;
        v34_vit_push(p->vit, xI, xQ);
        if (p->nvh < 64) { p->vitHard[p->nvh] = pt; p->vitLost[p->nvh] = (u8)lost; p->nvh++; }
        {
            int o;
            for (o = 0; o < p->vit->nout; o++) {
                sm_pt hard = p->vitHard[0];
                int lo = p->vitLost[0];
                memmove(p->vitHard, p->vitHard + 1, sizeof(sm_pt) * (size_t)(p->nvh - 1));
                memmove(p->vitLost, p->vitLost + 1, (size_t)(p->nvh - 1));
                p->nvh--;
                rx_point(p, p->vit->out[o], hard, lo);
            }
            p->vit->nout = 0;
        }
        drop = (i32)floor(p->bpos + (p->symIdx - f->SPAN - RN_REWIND) * f->SPS) - p->rxBase;
        if (drop > 512) drop_rx(p, drop);
    }
}

/* ---- rates: what this end can take, and the MP exchange ------------------------------ */
i32 v34_rx_cap(v34p *p)
{
    v34_eq *eq = &p->eq;
    i32 rates[20], best;
    int n = v34_rate_ladder(p, rates), k, have = 0;
    double sum = 0, cnt = 0, eps;
    if (eq->epsN >= EQ_MIN_MEASURED) { sum = eq->epsSum; cnt = eq->epsN; have = 1; }
    else if (p->have_eqMeasured) { sum = p->eqm_sum; cnt = p->eqm_n; have = 1; }
    if (!have) return p->configuredRate;
    eps = sum / cnt;
    best = n ? rates[0] : p->configuredRate;
    for (k = 0; k < n; k++) if (eps * v34i_data_cfg(p, rates[k], 0)->meanE <= RATE_SIGMA2_MAX) best = rates[k];
    return best;
}

static int rate_bits(v34p *p)
{
    i32 rates[20];
    int n = v34_rate_ladder(p, rates), k, m = 0;
    for (k = 0; k < n; k++) m |= 1 << (int)(rates[k] / 2400 - 1);
    return m;
}

const u8 *v34i_mp_bits(v34p *p, int ack)
{
    u8 *bits = ack ? p->mppBitsTx : p->mpBitsTx;
    int *have = ack ? &p->have_mppBitsTx : &p->have_mpBitsTx;
    if (!p->have_mpCap) { p->mpCap = v34_rx_cap(p); p->have_mpCap = 1; }
    if (!*have) {
        int asym = !p->v90Up;
        i32 rx = p->mpCap, tx = asym ? (p->mpTxCap > 0 ? SM_MIN(p->configuredRate, p->mpTxCap) : p->configuredRate) : rx;
        v34_mp_opts o;
        memset(&p->mpOurs, 0, sizeof p->mpOurs);
        p->mpOurs.callToAnswer = p->call ? tx : rx;
        p->mpOurs.answerToCall = p->call ? rx : tx;
        p->mpOurs.asymmetric = asym;
        p->mpOurs.rates = rate_bits(p);
        p->have_mpOurs = 1;
        o = p->mpOurs;
        o.aux = 0; o.trellis = 16; o.theta = 0; o.expandedShaping = 0; o.ack = ack;
        v34_mp_build(&o, bits);
        *have = 1;
    }
    return bits;
}

static int negotiated(v34p *p, i32 *tx, i32 *rx)
{
    const v34_mp_opts *ours = &p->mpOurs;
    const v34_mp *pm = &p->peerMP;
    int both, k;
    i32 c2a, a2c, floor_;
    if (!p->have_mpOurs || !p->have_peerMP) return 0;
    both = ours->rates & pm->rates;
#define FASTEST(lim, out) do { out = 0; for (k = 0; k < 14; k++) if ((both >> k & 1) && (k + 1) * 2400L <= (lim)) out = (k + 1) * 2400L; } while (0)
    if (ours->asymmetric && pm->asymmetric) {
        FASTEST(SM_MIN(ours->callToAnswer, pm->callToAnswer), c2a);
        FASTEST(SM_MIN(ours->answerToCall, pm->answerToCall), a2c);
    } else {
        i32 lim = SM_MIN(SM_MIN(ours->callToAnswer, ours->answerToCall), SM_MIN(pm->callToAnswer, pm->answerToCall));
        FASTEST(lim, c2a);
        a2c = c2a;
    }
#undef FASTEST
    floor_ = 0;
    for (k = 0; k < 14; k++) if (both >> k & 1) { floor_ = (k + 1) * 2400L; break; }
    if (!floor_) for (k = 0; k < 14; k++) if (ours->rates >> k & 1) { floor_ = (k + 1) * 2400L; break; }
    if (!c2a) c2a = floor_;
    if (!a2c) a2c = floor_;
    if (p->call) { *tx = c2a; *rx = a2c; } else { *tx = a2c; *rx = c2a; }
    return 1;
}

void v34i_use_rate(v34p *p, int which)
{
    i32 txRate, rxRate;
    int fancy;
    v34_dcfg *rd;
    if (p->v90Up || !negotiated(p, &txRate, &rxRate)) {
        i32 lim = SM_MIN(p->have_mpCap ? p->mpCap : p->configuredRate, p->rate ? p->rate : p->configuredRate), rates[20];
        int n = v34i_ladder(p, rates), k;
        txRate = p->configuredRate;
        for (k = 0; k < n; k++) if (rates[k] <= lim) txRate = rates[k];
        if (!n || rates[0] > lim) txRate = p->configuredRate;
        rxRate = txRate;
    }
    fancy = p->have_peerTx && (p->peerTx.code != 16 || p->peerTx.nonlinear || p->peerTx.expanded ||
             p->peerTx.precoding[0][0] || p->peerTx.precoding[0][1] || p->peerTx.precoding[1][0] ||
             p->peerTx.precoding[1][1] || p->peerTx.precoding[2][0] || p->peerTx.precoding[2][1]);
    rd = v34i_data_cfg(p, rxRate, 0);
    if (which != 1 && rxRate != p->rxD->bitRate) { p->rxD = rd; v34_coder_init(&p->rxCoder, rd->cfg, 0); }
    if (which != 2) {
        v34_dcfg *txd = v34i_data_cfg(p, txRate, fancy && p->peerTx.expanded);
        if (fancy || txd != p->txD) { p->txD = txd; v34_coder_init(&p->txCoder, txd->cfg, fancy ? &p->peerTx : 0); }
        if (which == 1 && rxRate != p->rxD->bitRate) { p->rxD = rd; v34_coder_init(&p->rxCoder, rd->cfg, 0); }
    }
    p->txBps = txRate; p->rxBps = rxRate;
    p->rate = SM_MIN(txRate, rxRate);
}

static void accept_mp(v34p *p, const v34_mp *mp)
{
    i32 rate, r;
    int kept[3][2];
    if (!mp->sync || !mp->crcOk || (mp->type != 0 && mp->type != 1)) return;
    rate = SM_MIN(mp->callToAnswer, mp->answerToCall);
    if (p->have_peerTx) memcpy(kept, p->peerTx.precoding, sizeof kept); else memset(kept, 0, sizeof kept);
    p->peerTx.code = mp->trellis ? mp->trellis : 16;
    p->peerTx.nonlinear = mp->theta > 0;
    p->peerTx.expanded = mp->expandedShaping;
    if (mp->type == 1) memcpy(p->peerTx.precoding, mp->precoding, sizeof kept);
    else memcpy(p->peerTx.precoding, kept, sizeof kept);
    p->have_peerTx = 1;
    p->peerMP = *mp; p->have_peerMP = 1;
    p->peerRate = rate;
    r = SM_MIN(p->rate, rate);
    p->rate = r ? r : p->rate;
}

/* ---- retrains and renegotiation ------------------------------------------------------ */
static void begin_reneg(v34p *p, int initiating, i32 maxBps)
{
    p->renegotiations++;
    p->have_reneg = 1; p->rn_initiating = initiating; p->rn_txStarted = 0; p->rn_rxStarted = 0; p->rn_at = p->ecRx;
    p->retraining = 1;
    v34i_emit_ev(p, PEV_RETRAIN, 0, initiating ? "renegotiate" : "far end renegotiates");
    if (!p->renegInData) { p->mpCap = SM_MIN(data_cap(p, 1), maxBps ? maxBps : p->configuredRate); p->have_mpCap = 1; }
    p->mpTxCap = 0;
    p->have_mpBitsTx = 0; p->have_mppBitsTx = 0;
    p->have_peerMP = 0; p->have_peerMPPrime = 0; p->peerE = 0; p->mpScan = 0;
    p->rate = p->configuredRate;
}

static void reneg_tx(v34p *p)
{
    p->rn_txStarted = 1;
    v34i_unsend_partial(p);
    p->txWarmup = 0;
    v34i_tail_script(p, ST_P4TRN, RUN_S_SBAR, P3_S_SYMBOLS + P3_SBAR_SYMBOLS, p->p3t.enc_z);
    p->p3t.reneg = 1;
    p->p3HeadRemaining = 0;
    p->headK = p->headLen = 0;
    p->p3Active = 1;
}

static void reneg_rx(v34p *p)
{
    const v34_fe *f = p->fe;
    i32 k0, off, n, L;
    double *raw;
    p->rn_rxStarted = 1;
    memcpy(p->ppTaps, p->eq.w, sizeof p->ppTaps); p->have_ppTaps = 1;
    job_free(p);
    v34i_new_p3(p);
    p->p3.ppSolved = 1;
    k0 = SM_MAX(p->rxBase, (i32)floor(sym_pos(p, p->bpos, p->symIdx - RN_REWIND)) - (i32)ceil(f->SPAN * f->SPS / 2));
    off = k0 - p->rxBase; n = p->rxLen - off;
    if (n < 0) n = 0;
    raw = SM_NEWN(double, n + 1);
    memcpy(raw, p->rx + off, sizeof(double) * (size_t)n);
    p->rxOn = 0; p->rxLow = 0;
    v34i_reset_rx(p);
    while (p->rxCap < n + 1 && p->rxCap < RX_CAP_MAX) grow_rx(p);
    if (n > p->rxCap) { memmove(raw, raw + (n - p->rxCap), sizeof(double) * (size_t)p->rxCap); n = p->rxCap; }
    for (L = 0; L < n; L++) {
        int ci = v34i_car_idx(f, L);
        double x = raw[L];
        p->rx[L] = x; p->rxI[L] = x * f->CAR_COS[ci] * 2; p->rxQ[L] = -x * f->CAR_SIN[ci] * 2;
    }
    free(raw);
    p->rxLen = n;
    p->rxOn = 1;
}

void v34i_begin_retrain(v34p *p, const char *why)
{
    int lopsided;
    p->retrains++;
    lopsided = p->ready && p->txBps && p->txBps < TX_LOPSIDED * p->rxBps;
    if ((!p->ready || lopsided) && p->p4Reached && !p->v90Up) {
        static const i32 S[3] = { 3429, 3200, 2400 };
        int k;
        for (k = 0; k < 3; k++) if (S[k] < p->fe->CFG->sRate) {
            p->symCeil = SM_MIN(p->symCeil, S[k]); p->symFallbacks++;
            break;
        }
    }
    p->p4Reached = 0;
    p->have_txEmph = 0;
    p->have_peerTx = 0;
    p->retraining = 1;
    p->have_reneg = 0;
    v34i_emit_ev(p, PEV_RETRAIN, 0, why);
    v34i_unsend_partial(p);
    p->txState = 0;
    v34i_reset_tx_burst(p);
    p->idleSamples = 0;
    v34i_build_connect_script(p);
    v34i_drop_kind(p, CK_TONE);
    p->p2Retrain = 1;
    {
        v34_info keep = p->p2->peerInfo0;
        v34i_new_p2(p);
        p->p2->peerInfo0 = keep;
    }
    p->p2Started = 0;
    p->have_rtw = 0;
    job_free(p);
    v34i_new_p3(p);
    p->peerJ = 0; p->peerE = 0; p->sGateTimedOut = 0;
    p->have_peerMP = 0; p->have_peerMPPrime = 0; p->mpScan = 0;
    p->have_mpCap = 0; p->have_mpBitsTx = 0; p->have_mppBitsTx = 0;
    p->have_ppTaps = 0; p->have_ppFit = 0; p->have_trk = 0;
    p->rxOn = 0; p->rxLow = 0;
    v34i_reset_rx(p);
    p->have_eqMeasured = 0;
    sm_echo_reset(&p->ec);
    p->ecTagged = 0;
    p->ecSpan_start = p->ecSpan_trnStart = p->ecSpan_searchFrom = p->ecSpan_trnEnd = p->ecSpan_end = -1;
    p->ecState = EC_BEFORE;
}

int v34i_startup_timeout(v34p *p, const char *what)
{
    if (p->pendingRetrain) return 1;
    if (p->noRetrain && p->hk.onStartupTimeout) return p->hk.onStartupTimeout(p->hk.ctx, what);
    if (p->noRetrain || !(p->p2 && p->p2->peerInfo0.have) || p->startupRetrains >= START_RETRAINS) return 0;
    p->startupRetrains++;
    strcpy(p->whyBuf, "no ");
    strncat(p->whyBuf, what, sizeof p->whyBuf - 4);
    p->pendingRetrain = p->whyBuf;
    return 1;
}

static int retrain_watch(v34p *p, double x)
{
    const double RT_A = exp(-2 * SM_PI * RT_BW / SR), RT_FLOOR = sm_rms_at(-43) * sm_rms_at(-43);
    double ph;
    int tone;
    if (!p->have_rtw) {
        memset(&p->rtw, 0, sizeof p->rtw);
        p->rtw.w = 2 * SM_PI * (!p->call ? P2_TONE_B_HZ : P2_TONE_A_HZ) / SR;
        p->have_rtw = 1;
    }
    ph = p->rtw.w * (p->rtw.n++ % SR);
    p->rtw.zr = RT_A * p->rtw.zr + (1 - RT_A) * x * cos(ph);
    p->rtw.zi = RT_A * p->rtw.zi - (1 - RT_A) * x * sin(ph);
    p->rtw.ms = RT_A * p->rtw.ms + (1 - RT_A) * x * x;
    tone = p->rtw.ms > RT_FLOOR && 2 * (p->rtw.zr * p->rtw.zr + p->rtw.zi * p->rtw.zi) > RT_SHARE * p->rtw.ms;
    p->rtw.held = tone ? p->rtw.held + 1 : 0;
    return p->rtw.held > RT_HELD;
}

/* ---- the receive path ------------------------------------------------------------------ */
static void v34_receive(sm_proto *b, const float *in, i32 count)
{
    v34p *p = (v34p *)b;
    const double RX_PEAK_DECAY = exp(-1 / (0.5 * 8000)), AGC_PEAK_DECAY = exp(-1 / (0.5 * 8000));
    float *x;
    i32 *runs, i;
    int adapt;
    if (count <= 0) return;
    if (count > p->scratchN) {
        SM_FREE(p->scratchX); SM_FREE(p->scratchR);
        p->scratchX = SM_NEWN(float, count); p->scratchR = SM_NEWN(i32, count); p->scratchN = count;
    }
    x = p->scratchX; runs = p->scratchR;
    for (i = 0; i < count; i++) {
        float v = in[i];
        if (p->have_dropVal && v == p->dropVal && fabs(v) < DROP_LEVEL) p->dropRun++;
        else { p->dropVal = v; p->have_dropVal = 1; p->dropRun = 1; }
        runs[i] = p->dropRun;
    }
    if (!p->have_agc) { p->agcGain = 1; p->agcMs = 0; p->have_agc = 1; }
    adapt = p->p2 && !p->p2->settled;
    if (!adapt && p->agcGain == 1) memcpy(x, in, sizeof(float) * (size_t)count);
    else for (i = 0; i < count; i++) {
        double v = in[i];
        if (adapt) {
            double ms = p->agcMs + AGC_A * (v * v - p->agcMs);
            p->agcMs = ms;
            p->agcPeak = SM_MAX(ms, p->agcPeak * AGC_PEAK_DECAY);
            if (ms > AGC_FLOOR * AGC_FLOOR && ms > p->agcPeak * AGC_HOLD) {
                double g = LINE_RMS_V / sqrt(ms);
                p->agcGain = g < 1 ? 1 : g > AGC_MAX ? AGC_MAX : g;
            }
        }
        x[i] = (float)(v * p->agcGain);
    }
    if (p->p2 && !p->p2->settled) v34i_p2_receive(p, x, count);
    if (p->have_reneg && !p->renegInData && p->ecRx - p->rn_at > RN_TIMEOUT) v34i_begin_retrain(p, "renegotiation failed");
    else if (p->have_reneg && !p->renegInData && !p->rn_initiating && p->rn_rxStarted && !p->rn_txStarted &&
             p->ecRx - p->rn_at > RN_S_ANSWER) reneg_tx(p);
    for (i = 0; i < count; i++) {
        i32 en = p->ecRx++, run;
        double s = x[i], lo;
        int drop, ph3;
        if (p->ecOn) {
            if (p->ecState == EC_BEFORE && p->ecSpan_trnStart >= 0 && en >= p->ecSpan_trnStart) {
                sm_echo_begin_training(&p->ec, &p->ecSpan_searchFrom); p->ecState = EC_TRAINING;
            }
            if (p->ecState == EC_TRAINING && p->ecSpan_trnEnd >= 0 && en >= p->ecSpan_trnEnd) {
                sm_echo_end_training(&p->ec); p->ecState = EC_HELD;
            }
            s = sm_echo_process(&p->ec, en, s);
            if (p->ecSpan_start >= 0 && en >= p->ecSpan_start && (p->ecSpan_end < 0 || en < p->ecSpan_end + EC_GUARD)) s = 0;
        }
        if ((p->ready || (p->p2 && p->p2->settled)) && !p->retraining && !p->noRetrain && retrain_watch(p, s)) {
            p->ownStepDown = 0;
            v34i_begin_retrain(p, "far end");
            if (p->p2 && !p->p2->settled) v34i_p2_receive(p, x + i + 1, count - i - 1);
        }
        run = runs[i];
        drop = p->rxOn && run >= DROP_MIN;
        if (drop && run > DROP_MAX) { p->rxLevel = 0; p->rxLow = RX_HANG + 1; }
        else if (drop) {
            i32 at = p->rxBase + p->rxLen;
            if (run == DROP_MIN || !p->ndrops) {
                if (p->ndrops == (int)(sizeof p->drops / sizeof p->drops[0])) {
                    memmove(p->drops[0], p->drops[1], sizeof(p->drops[0]) * (size_t)(p->ndrops - 1));
                    p->ndrops--;
                }
                p->drops[p->ndrops][0] = at - (run - 1); p->drops[p->ndrops][1] = at; p->ndrops++;
                p->dropouts++;
            } else p->drops[p->ndrops - 1][1] = at;
        } else p->rxLevel += RX_A * (fabs(s) - p->rxLevel);
        ph3 = p->rxPhase == 0;
        if (ph3 && p->rxOn) p->rxPeak = SM_MAX(p->rxLevel, p->rxPeak * RX_PEAK_DECAY);
        lo = ph3 && p->rxOn ? SM_MAX(RX_LO, RX_LO_REL * p->rxPeak) : RX_LO;
        if (drop) { }
        else if (p->rxLevel > RX_HI && !(ph3 && p->rxOn && p->rxLevel < lo)) { p->rxOn = 1; p->rxLow = 0; }
        else if (p->rxLevel < lo && p->rxOn) p->rxLow++;
        if (p->rxOn) store_rx(p, s);
        if (p->rxOn && p->rxLow > RX_HANG) {
            process(p);
            if (p->rxData) { rx_release(p, 1); uart_consume(p); }
            p->rxOn = 0; p->rxPeak = 0;
            sref_detach(p);
            v34i_reset_rx(p);
        }
    }
    if (p->rxOn) process(p);
}

/* ---- the protocol's operations --------------------------------------------------------- */
static void v34_destroy(sm_proto *b)
{
    v34p *p = (v34p *)b;
    int k;
    job_free(p);
    sm_bq_free(&p->txq);
    sm_echo_free(&p->ec);
    for (k = 0; k < p->nfes; k++) v34i_fe_free(p->fes[k]);
    for (k = 0; k < p->ndcfg; k++) { v34_cfg_free(p->dcfgs[k]->cfg); free(p->dcfgs[k]); }
    for (k = 0; k < V34_BANKS; k++) SM_FREE(p->banks[k].w);
    SM_FREE(p->p2);
    SM_FREE(p->p3.bits);
    SM_FREE(p->rx); SM_FREE(p->rxI); SM_FREE(p->rxQ);
    SM_FREE(p->outbits);
    SM_FREE(p->vit);
    SM_FREE(p->scratchX); SM_FREE(p->scratchR);
    free(p);
}

static void v34_write(sm_proto *b, const u8 *d, i32 n) { sm_bq_pushn(&((v34p *)b)->txq, d, n); }
static i32 v34_pending(sm_proto *b) { return ((v34p *)b)->txq.len; }
static int v34_cd(sm_proto *b) { v34p *p = (v34p *)b; return p->rxOn || p->acq; }
static int v34_carrying(sm_proto *b) { v34p *p = (v34p *)b; return p->ready && !p->retraining; }
static i32 v34_bps(sm_proto *b) { return ((v34p *)b)->rate; }
static void v34_set_link(sm_proto *b, const sm_bitlink *l) { ((v34p *)b)->link = l; }
static void v34_v8(sm_proto *b, int done) { if (done) v34i_drop_kind((v34p *)b, CK_TONE); }
static void v34_lead(sm_proto *b, double ms) { ((v34p *)b)->leadSilence = (i32)JSROUND(ms * SR / 1000); }

/* describe(): what is going out now, for the phase display only */
static int v34_describe(sm_proto *b, sm_desc *d)
{
    v34p *p = (v34p *)b;
    if (p->p3Active) {
        int st = p->p3t.on ? p->p3t.stage : -1;
        if (p->p3HeadRemaining > 0 && p->headK < p->headLen) { d->phase = 3; d->signal = "TRN"; return 1; }
        if (st < 0) { d->phase = 3; d->signal = "TRN"; return 1; }
        d->signal = v34i_st_name[st];
        d->phase = strncmp(v34i_st_name[st], "p4-", 3) == 0 ? 4 : 3;
        return 1;
    }
    if (p->txMode == TXM_PHASE2) {
        v34_p2 *p2 = p->p2;
        d->phase = 2;
        d->signal = p2 && p2->step >= 0 && p2->step < p2->nsteps ? v34i_p2_names[p2->steps[p2->step].kind] : 0;
        return 1;
    }
    if (p->txMode == TXM_TONE) { d->phase = 1; d->signal = "ANS"; return 1; }
    return 0;
}

static int v34_retrain_op(sm_proto *b)
{
    v34p *p = (v34p *)b;
    if (!p->ready || p->retraining || p->noRetrain) return 0;
    v34i_begin_retrain(p, "asked");
    return 1;
}

static int v34_reneg_op(sm_proto *b, i32 maxBps)
{
    v34p *p = (v34p *)b;
    if (!p->ready || p->retraining || p->noRetrain) return 0;
    begin_reneg(p, 1, maxBps);
    p->mpTxCap = maxBps > 0 ? maxBps : 0;
    reneg_tx(p);
    return 1;
}

const sm_proto_ops v34_ops = {
    v34_destroy, v34i_generate, v34_receive, v34_write, v34_pending,
    v34_cd, 0, 0, v34_carrying, 0, v34_describe, v34_set_link, v34_v8, v34_lead,
    v34_bps, 0, 0, v34_retrain_op, v34_reneg_op
};

v34p *v34_create(sm_role role, const sm_config *cfg, i32 rate_bps, i32 rate_s)
{
    v34p *p = SM_NEW(v34p);
    p->base.cfg = cfg;
    p->base.id = SM_V34;
    p->base.ops = &v34_ops;
    if (!rate_bps) v34i_resolve_rate(cfg, &rate_bps, &rate_s);
    p->fe = v34i_front_end(p, rate_bps, rate_s);
    sm_echo_init(&p->ec);
    p->ecOn = 1;
    p->ecSpan_start = p->ecSpan_trnStart = p->ecSpan_searchFrom = p->ecSpan_trnEnd = p->ecSpan_end = -1;
    p->ecState = EC_BEFORE;
    p->call = role == SM_ORIGINATE;
    if (p->call) { p->txTap = 17; p->rxTap = 4; } else { p->txTap = 4; p->rxTap = 17; }
    p->rate = p->fe->RATE_BPS;
    v34i_set_gains(p);
    p->configuredRate = p->fe->RATE_BPS;
    p->symCeil = p->fe->CFG->sRate;
    p->txD = p->rxD = v34i_data_cfg(p, p->fe->RATE_BPS, 0);
    sm_bq_init(&p->txq);
    v34_coder_init(&p->txCoder, p->txD->cfg, 0);
    v34_coder_init(&p->rxCoder, p->rxD->cfg, 0);
    p->p2PartA = !p->call;
    p->phase2Enabled = 1;
    v34i_build_connect_script(p);
    v34i_new_p2(p);
    p->mdSymbols = MD_SYMBOLS;
    p->negotiatedSymbolRate = -1;
    v34i_reset_tx_burst(p);
    p->p3.bits = SM_NEWN(u8, P3_BIT_CAP + 64);
    v34i_new_p3(p);
    v34i_reset_rx(p);
    return p;
}

sm_proto *sm_v34_new(sm_role role, const sm_config *cfg) { return &v34_create(role, cfg, 0, 0)->base; }

/* ---- V.90's controls over its upstream pump ---------------------------------------- */
static void rebuild_script(v34p *p)
{
    int had = v34i_has_tone(p);
    v34i_build_connect_script(p);
    if (!had) v34i_drop_kind(p, CK_TONE);
}
void v34_set_phase2_enabled(v34p *p, int on) { p->phase2Enabled = !!on; if (!on) p->noRetrain = 1; rebuild_script(p); }
void v34_set_phase2_only(v34p *p, int on) { p->phase2Only = !!on; rebuild_script(p); }
void v34_set_phase3_lead(v34p *p, int lead) { p->v90Lead = !!lead; rebuild_script(p); }
void v34_set_echo_canceller(v34p *p, int on) { p->ecOn = !!on; }
void v34_set_scramblers(v34p *p, int txGpc, int rxGpc) { p->txTap = txGpc ? 17 : 4; p->rxTap = rxGpc ? 17 : 4; }

/* setPhase2Profile: V.90 sends and reads its own INFO frames through ours */
void v34_set_phase2_profile(v34p *p, int partA)
{
    p->p2PartA = !!partA;
    p->v90Up = 1;
    v34i_new_p2(p);
    p->noRetrain = 1;
}

/* setPhase3Tail: Phase 3 picks up again at resumeAt once Jd has come */
void v34_set_phase3_tail(v34p *p)
{
    int k, at = -1;
    p->hk.has_tail = 1;
    p->hk.tail_first = ST_JA;           /* V.90's tail: Ja first, S held after Jd */
    p->hk.resumeAt = ST_SHOLD;
    for (k = 0; k < p->nconn; k++) if (p->connectQ[k].kind == CK_PHASE3) { at = k; break; }
    if (at < 0 || p->nconn >= (int)(sizeof p->connectQ / sizeof p->connectQ[0])) return;
    for (k = p->nconn; k > at + 1; k--) p->connectQ[k] = p->connectQ[k - 1];
    p->connectQ[at + 1].kind = CK_PHASE3_RESUME; p->connectQ[at + 1].gap = 0; p->connectQ[at + 1].gate = G_JD;
    p->nconn++;
}

void v34_set_reneg_in_data(v34p *p, int on) { p->renegInData = !!on; }
void v34_p3_drop(v34p *p, i32 n) { if (n > p->p3.nbits) n = p->p3.nbits; if (n > 0) p3_trim(&p->p3, n); }
int  v34_phase2_complete(const v34p *p) { return p->p2 && p->p2->settled; }
int  v34_phase2_active(const v34p *p) { return p->p2Started && p->p2 && !p->p2->settled; }
