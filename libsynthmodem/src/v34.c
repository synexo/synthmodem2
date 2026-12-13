/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * C port of SynthLink's protocols/V34.js: V.34 full duplex at 2400, 3200 or
 * 3429 baud up to 33 600 bit/s, with Phase 2's probing, Phase 3 and 4's
 * training, MP rate exchange, retrains and renegotiation.  The front end
 * (pulse shaping, carrier, gains) that the JavaScript keeps in module globals
 * swapped per instance lives in each modem here.
 *
 * This file holds the front end, Phase 2 and the transmitter; v34rx.c the
 * receiver and the rest (one file was too big for 16-bit compilers).
 *
 * Adapted from BinModem <https://github.com/CasualArclamp/BinModem> (GPL-3.0-
 * or-later, see NOTICE): the transmit pre-emphasis filters.
 *
 * Deviations, none changing what is sent or decoded: the transmitter builds
 * Phase 3 and 4's long training runs a symbol at a time (the JavaScript
 * builds them whole), the transmit symbols are a ring, and the start-up
 * receiver drops samples its hunt can no longer reach back to.
 */
#include "v34loc.h"
const char *const v34i_st_name[] = { "j-answer", "j", "jprime", "p4-trn", "p4-mp", "p4-mpprime", "p4-e",
    "b1", "p4-cpt", "p4-cp", "p4-cpprime", "ja", "ja-silence", "s-hold", "sbar-after-jprime", "scr",
    "s-terminate", "sbar-terminate", "end" };

#define P2_NOMINAL (sm_rms_at(-10.0) * SQRT2)

static double v34_nan(void) { volatile double z = 0; return z / z; }
#define NAN_D v34_nan()

static double jmax(double a, double b) { return (a != a || b != b) ? a + b : (a > b ? a : b); }
static double jmin(double a, double b) { return (a != a || b != b) ? a + b : (a < b ? a : b); }

void v34i_emit_ev(v34p *p, int type, i32 bps, const char *why)
{
    sm_pevent e;
    memset(&e, 0, sizeof e);
    e.type = type; e.bps = bps; e.why = why; e.remote = 1;
    sm_proto_emit(&p->base, &e);
}

/* ---- the front end (configure / frontEnd) ------------------------------------- */
static int gcd(int x, int y) { return y ? gcd(y, x % y) : x; }

double v34i_rrc_at(const v34_fe *f, double t)
{
    double b = f->ROLLOFF, pt;
    if (fabs(t) < 1e-8) return 1 - b + 4 * b / SM_PI;
    if (fabs(fabs(4 * b * t) - 1) < 1e-6)
        return (b / SQRT2) * ((1 + 2 / SM_PI) * sin(SM_PI / (4 * b)) + (1 - 2 / SM_PI) * cos(SM_PI / (4 * b)));
    pt = SM_PI * t;
    return (sin(pt * (1 - b)) + 4 * b * t * cos(pt * (1 + b))) / (pt * (1 - (4 * b * t) * (4 * b * t)));
}

static v34_fe *fe_new(i32 bps, i32 s)
{
    v34_fe *f = SM_NEW(v34_fe);
    v34_framing fr;
    int ph, i, k;
    double sum;
    f->rateName_bps = bps; f->rateName_s = s;
    v34_framing_for(s, bps, &fr);
    f->CFG = v34_cfg_new(&fr);
    if (s == 2400) { f->a = 1; f->c = 1; f->d = 3; f->e = 4; f->ROLLOFF = 0.25; f->SPAN = 24; }
    else if (s == 3200) { f->a = 4; f->c = 3; f->d = 3; f->e = 5; f->ROLLOFF = 0.20; f->SPAN = 24; }
    else { f->a = 10; f->c = 7; f->d = 4; f->e = 7; f->ROLLOFF = 0.14; f->SPAN = 32; }
    f->high = 1;
    f->BAUD = 2400.0 * f->a / f->c;
    f->FC = f->BAUD * f->d / f->e;
    f->SPS = 8000 / f->BAUD;
    { int n = 10 * f->c, d = 3 * f->a, g = gcd(n, d); f->SPS_P = n / g; f->SPS_Q = d / g; }
    { int n = 3 * f->d * f->a, d = 10 * f->e * f->c, g = gcd(n, d); f->CAR_R = n / g; f->CAR_S = d / g; }
    f->CAR_COS = SM_NEWN(double, f->CAR_S); f->CAR_SIN = SM_NEWN(double, f->CAR_S);
    for (k = 0; k < f->CAR_S; k++) {
        f->CAR_COS[k] = cos(2 * SM_PI * k / f->CAR_S);
        f->CAR_SIN[k] = sin(2 * SM_PI * k / f->CAR_S);
    }
    sum = 0;
    for (k = -f->SPAN * 4; k <= f->SPAN * 4; k++) { double v = v34i_rrc_at(f, k / 4.0); sum += v * v; }
    f->RRC_G = 1 / sqrt(sum / 4);
    for (ph = 0; ph < f->SPS_P; ph++) {
        double st = ph / f->SPS;
        int klo = (int)ceil(st - f->SPAN / 2.0), khi = (int)floor(st + f->SPAN / 2.0);
        f->TX_LEN[ph] = khi - klo + 1;
        f->TX_KLO[ph] = klo;
        f->TX_W[ph] = SM_NEWN(double, f->TX_LEN[ph]);
        for (i = 0; i < f->TX_LEN[ph]; i++) f->TX_W[ph][i] = RRC(f, st - (klo + i));
    }
    f->MEAN_E = v34_mean_energy(f->CFG);
    f->TX_GAIN = LINE_RMS_V / sqrt(f->MEAN_E) * SQRT2 * 0.999;
    f->RATE_BPS = f->CFG->bitRate;
    f->P3_GAIN_S = sqrt(f->MEAN_E / 2.0);
    f->P4_GAIN_16 = sqrt(f->MEAN_E / 10.0);
    {
        double e = 0;
        for (i = 0; i < P3_PP_SYMBOLS; i++) {
            double a = v34_pp_phase(i), ci = cos(a), sq = sin(a);
            e += ci * ci + sq * sq;
        }
        f->P3_GAIN_PP = sqrt(f->MEAN_E / (e / P3_PP_SYMBOLS));
    }
    return f;
}

void v34i_fe_free(v34_fe *f)
{
    int k;
    if (!f) return;
    v34_cfg_free(f->CFG);
    SM_FREE(f->CAR_COS); SM_FREE(f->CAR_SIN);
    for (k = 0; k < 10; k++) SM_FREE(f->TX_W[k]);
    free(f);
}

int v34i_car_idx(const v34_fe *f, i32 n)
{
    i32 j = ((i32)f->CAR_R * (n % f->CAR_S)) % f->CAR_S;
    return (int)(j < 0 ? j + f->CAR_S : j);
}

/* frontEnd(rateName): this modem's front ends, made once each */
v34_fe *v34i_front_end(v34p *p, i32 bps, i32 s)
{
    int k;
    for (k = 0; k < p->nfes; k++) if (p->fes[k]->rateName_bps == bps && p->fes[k]->rateName_s == s) return p->fes[k];
    if (p->nfes == 4) { v34i_fe_free(p->fes[3]); p->nfes = 3; }
    p->fes[p->nfes] = fe_new(bps, s);
    return p->fes[p->nfes++];
}

void v34i_resolve_rate(const sm_config *cfg, i32 *bps, i32 *s)
{
    i32 sel = cfg ? cfg->v34_rate : 0, n;
    *bps = 33600; *s = 3429;
    if (sel == 19200) { *bps = 19200; *s = 2400; return; }
    if (sel == 28800) { *bps = 28800; *s = 3200; return; }
    if (sel == 31200) { *bps = 31200; *s = 3200; return; }
    if (sel == 33600) return;
    if (sel <= 0) return;
    n = sel / 2400 * 2400;
    if (n >= 4800 && n < 33600) { *bps = n; *s = 3200; return; }
    if (n == 2400) { *bps = 2400; *s = 2400; }
}

/* dataCfg(bitRate, expanded) at the current symbol rate */
v34_dcfg *v34i_data_cfg(v34p *p, i32 bitRate, int expanded)
{
    int k;
    v34_dcfg *d;
    v34_framing f, fx;
    i32 s = p->fe->CFG->sRate;
    for (k = 0; k < p->ndcfg; k++)
        if (p->dcfgs[k]->bitRate == bitRate && p->dcfgs[k]->cfg->sRate == s && p->dcfgs[k]->expanded == expanded) return p->dcfgs[k];
    d = SM_NEW(v34_dcfg);
    v34_framing_for(s, bitRate, &f);
    if (expanded) { v34_expanded_framing(&f, &fx); f = fx; }
    d->bitRate = bitRate; d->expanded = expanded;
    d->cfg = v34_cfg_new(&f);
    if (expanded) { double pl, be; v34_exact_energies(d->cfg, 0, &pl, &be); d->meanE = pl; }
    else d->meanE = v34_mean_energy(d->cfg);
    d->p3GainS = sqrt(d->meanE / 2.0);
    if (p->ndcfg < (int)(sizeof p->dcfgs / sizeof p->dcfgs[0])) p->dcfgs[p->ndcfg++] = d;
    return d;
}

/* v34i_ladder(): the bit rates at this symbol rate, ascending */
int v34i_ladder(v34p *p, i32 *out) { return v34_rate_configs(p->fe->CFG->sRate, out); }

int v34_rate_ladder(v34p *p, i32 *out)
{
    i32 all[20]; int n = v34i_ladder(p, all), k, m = 0;
    for (k = 0; k < n; k++) if (all[k] <= p->configuredRate) out[m++] = all[k];
    return m;
}

void v34i_set_gains(v34p *p)
{
    p->g_s = p->fe->P3_GAIN_S; p->g_pp = p->fe->P3_GAIN_PP; p->g_p16 = p->fe->P4_GAIN_16;
    p->g_tx = p->fe->TX_GAIN; p->g_meanE = p->fe->MEAN_E;
}

/* ---- scramblers: x^-23 with the tap at 18 (GPC) or 5 (GPA) ------------------- */
static int scramble(u32 *r, int tap, int bit)
{
    int out = (bit ^ (int)(*r >> tap) ^ (int)(*r >> 22)) & 1;
    *r = ((*r << 1) | (u32)out) & 0x7fffffUL;
    return out;
}

int v34i_descramble(u32 *r, int tap, int bit)
{
    int out = (bit ^ (int)(*r >> tap) ^ (int)(*r >> 22)) & 1;
    *r = ((*r << 1) | (u32)(bit & 1)) & 0x7fffffUL;
    return out;
}

static void bq_unshift(sm_bq *q, u8 v)
{
    if (q->head > 0) { q->head--; q->d[q->head] = v; q->len++; return; }
    sm_bq_push(q, v);
    memmove(q->d + q->head + 1, q->d + q->head, (size_t)(q->len - 1));
    q->d[q->head] = v;
}

void v34i_unsend_partial(v34p *p)
{
    if (p->txFrameLen == 10) {
        int by = 0, k;
        for (k = 0; k < 8; k++) by |= p->txFrame[1 + k] << k;
        bq_unshift(&p->txq, (u8)by);
    }
    p->txFrameLen = 0;
}

/* ---- Phase 3 receive state --------------------------------------------------- */
void v34i_new_p3(v34p *p)
{
    v34_p3rx *r = &p->p3;
    u8 *bits = r->bits;
    memset(r, 0, sizeof *r);
    r->bits = bits;
    r->gen = ++p->p3gen;
    r->lastRot = -1; r->runFirstRot = -1; r->runKind = RK_NONE;
    r->dec_prev = -1;
    r->rawMid = -1;
}

void v34i_resolve_p3_parity(v34_p3rx *r)
{
    if (r->parityKnown) return;
    r->reflect = r->runFirstRot == 1;
    r->parityKnown = 1;
    r->dec_prev = -1;
    r->have_anchor = 0;
    r->des3 = 0;
    r->trimmed += r->nbits;
    r->nbits = 0;
}

/* ---- the connect script --------------------------------------------------------- */
static void push_conn(v34p *p, int kind, i32 gap, int gate)
{
    p->connectQ[p->nconn].kind = kind; p->connectQ[p->nconn].gap = gap; p->connectQ[p->nconn].gate = gate;
    p->nconn++;
}

void v34i_build_connect_script(v34p *p)
{
    int p2 = p->phase2Enabled != 0;
    p->nconn = 0;
    if (p->phase2Only) {
        if (!p->call) push_conn(p, CK_TONE, 0, G_NONE);
        if (p2) push_conn(p, CK_PHASE2, 0, G_NONE);
        return;
    }
    if (p->v90Lead) {
        if (p2) push_conn(p, CK_PHASE2, 0, G_NONE);
        push_conn(p, CK_PHASE3, ANS_PHASE3_SILENCE, G_NONE);
        return;
    }
    if (!p->call) {
        push_conn(p, CK_TONE, 0, G_NONE);
        if (p2) push_conn(p, CK_PHASE2, 0, G_NONE);
        push_conn(p, CK_PHASE3, ANS_PHASE3_SILENCE, G_NONE);
        push_conn(p, CK_PHASE4, 0, G_J);
        return;
    }
    if (p2) push_conn(p, CK_PHASE2, 0, G_NONE);
    push_conn(p, CK_PHASE3, 0, G_J);
}

int v34i_has_tone(v34p *p)
{
    int k;
    for (k = 0; k < p->nconn; k++) if (p->connectQ[k].kind == CK_TONE) return 1;
    return 0;
}

void v34i_drop_kind(v34p *p, int kind)
{
    int k, n = 0;
    for (k = 0; k < p->nconn; k++) if (p->connectQ[k].kind != kind) p->connectQ[n++] = p->connectQ[k];
    p->nconn = n;
}


/* ---- transmit burst ---------------------------------------------------------- */
void v34i_reset_tx_burst(v34p *p)
{
    p->txSymBase = 0; p->txLen = 0;
    p->txMode = TXM_QAM;
    p->txN = 0;
    p->txFrameLen = 0; p->txFramePos = 0;
    p->txWarmup = 0;
    p->txEndSample = -1;
    p->txContinuous = 0;
    p->p3Active = 0;
    p->txFrameIdx = 0;
    p->headK = p->headLen = 0;
}

static void push_sym(v34p *p, double i, double q, int cond)
{
    v34_txsym *s = &p->txr[(p->txSymBase + p->txLen) & (V34_TXR - 1)];
    s->i = i; s->q = q; s->cond = cond;
    p->txLen++;
}

static const v34_txsym *sym_at(const v34p *p, i32 k)   /* k: index into txSyms */
{
    if (k < 0 || k >= p->txLen) return 0;
    return &p->txr[(p->txSymBase + k) & (V34_TXR - 1)];
}

/* ---- Phase 2 (§11.2) ------------------------------------------------------------ */
/* The steps of both parts; a step's kind is also its identity for jumps. */
enum {
    A_SIL, A_INFO0, A_A, A_ABAR, A_A40, A_ABAR10, A_L1, A_L2, A_A50, A_ABAR10B, A_WAITB, A_RXL, A_A2,
    A_INFO1, A_INFO0X, A_MARKS,
    B_SIL, B_INFO0, B_B, B_B40, B_BBAR10, B_WAITA2, B_RXL, B_B2, B_B40B, B_BBAR10B, B_L1, B_L2, B_INFO1,
    B_WAIT1A, B_INFO0X, B_RXA, P2_RSIL
};
enum { P2E_SILENCE, P2E_INFO, P2E_TONE, P2E_PROBE };
const char *const v34i_p2_names[] = {
    "silence", "INFO0a", "A", "\xc4\x80", "A(40)", "\xc4\x80(10)", "L1", "L2", "A(50)", "\xc4\x80(10)", "wait B\xcc\x84",
    "rx L1/L2", "A", "INFO1a", "INFO0a\xc3\x97", "INFOMARKSa",
    "silence", "INFO0c", "B", "B(40)", "B\xcc\x84(10)", ("wait \xc4\x80" "2"), "rx L1/L2", "B", "B(40)", "B\xcc\x84(10)",
    "L1", "L2", "INFO1c", "wait INFO1a", "INFO0c\xc3\x97", "rx A", "silence"
};

void v34i_step(v34_p2step *s, int kind, int emit, double dur, int recovery)
{
    memset(s, 0, sizeof *s);
    s->kind = kind; s->emit = emit; s->dur = dur; s->has_dur = dur > 0; s->recovery = recovery;
}

static void build_phase2(v34p *p)
{
    v34_p2 *p2 = p->p2;
    v34_p2step *s = p2->steps;
    int n = 0;
    if (p->p2PartA) {
        v34i_step(&s[n++], A_SIL, P2E_SILENCE, P2_SILENCE, 0);
        v34i_step(&s[n++], A_INFO0, P2E_INFO, 0, 0);
        v34i_step(&s[n++], A_A, P2E_TONE, 0, 0);
        v34i_step(&s[n++], A_ABAR, P2E_TONE, 0, 0);
        v34i_step(&s[n++], A_A40, P2E_TONE, 0, 0);
        v34i_step(&s[n++], A_ABAR10, P2E_TONE, P2_AFTER_REVERSAL, 0);
        v34i_step(&s[n++], A_L1, P2E_PROBE, P2_L1, 0);
        v34i_step(&s[n++], A_L2, P2E_PROBE, P2_L2, 0);
        v34i_step(&s[n++], A_A50, P2E_TONE, P2_TONE_MIN, 0);
        v34i_step(&s[n++], A_ABAR10B, P2E_TONE, P2_AFTER_REVERSAL, 0);
        v34i_step(&s[n++], A_WAITB, P2E_SILENCE, 0, 0);
        v34i_step(&s[n++], A_RXL, P2E_SILENCE, P2_L1, 0);
        v34i_step(&s[n++], A_A2, P2E_TONE, 0, 0);
        v34i_step(&s[n++], A_INFO1, P2E_INFO, 0, 0);
        v34i_step(&s[n++], A_INFO0X, P2E_INFO, 0, 1);
        v34i_step(&s[n++], A_MARKS, P2E_INFO, 0, 1);
    } else {
        v34i_step(&s[n++], B_SIL, P2E_SILENCE, P2_SILENCE, 0);
        v34i_step(&s[n++], B_INFO0, P2E_INFO, 0, 0);
        v34i_step(&s[n++], B_B, P2E_TONE, 0, 0);
        v34i_step(&s[n++], B_B40, P2E_TONE, 0, 0);
        v34i_step(&s[n++], B_BBAR10, P2E_TONE, P2_AFTER_REVERSAL, 0);
        v34i_step(&s[n++], B_WAITA2, P2E_SILENCE, 0, 0);
        v34i_step(&s[n++], B_RXL, P2E_SILENCE, P2_L1, 0);
        v34i_step(&s[n++], B_B2, P2E_TONE, 0, 0);
        v34i_step(&s[n++], B_B40B, P2E_TONE, 0, 0);
        v34i_step(&s[n++], B_BBAR10B, P2E_TONE, P2_AFTER_REVERSAL, 0);
        v34i_step(&s[n++], B_L1, P2E_PROBE, P2_L1, 0);
        v34i_step(&s[n++], B_L2, P2E_PROBE, P2_L2, 0);
        v34i_step(&s[n++], B_INFO1, P2E_INFO, 0, 0);
        v34i_step(&s[n++], B_WAIT1A, P2E_SILENCE, 0, 0);
        v34i_step(&s[n++], B_INFO0X, P2E_INFO, 0, 1);
        v34i_step(&s[n++], B_RXA, P2E_SILENCE, 0, 1);
    }
    p2->nsteps = n;
}

static int has_until(int k)
{
    switch (k) {
    case A_A: case A_ABAR: case A_L2: case A_WAITB: case A_RXL: case A_A2:
    case B_B: case B_WAITA2: case B_RXL: case B_B2: case B_L2: case B_WAIT1A: case B_RXA: return 1;
    default: return 0;
    }
}
static int has_count_rev(int k) { return k == A_ABAR || k == A_WAITB || k == B_B || k == B_WAITA2 || k == B_B2; }
static int has_bound(int k)
{
    return k == A_ABAR || k == A_L2 || k == A_WAITB || k == A_A2 || k == B_WAITA2 || k == B_B2 || k == B_L2 || k == B_WAIT1A;
}
static double step_max(int k) { return (k == A_RXL || k == B_RXL) ? P2_RX_PROBE : 0; }
static double step_min(int k) { return k == A_A ? P2_TONE_MIN : 0; }
static double step_emit_max(int k) { return (k == A_L2 || k == B_L2) ? P2_L2_MAX : 0; }
static int is_dur_from(int k) { return k == A_A40 || k == B_B40 || k == B_B40B; }
static int has_rev(int k) { return k == A_ABAR || k == A_ABAR10 || k == A_ABAR10B || k == B_BBAR10 || k == B_BBAR10B; }

static int tone_seen(const v34_p2 *p2) { return p2->toneOn && !p2->modulated; }
static int lost_info0(const v34_p2 *p2, double past) { return !p2->peerInfo0.have && tone_seen(p2) && past >= P2_INFO0_LEN; }
static const v34_infospec *peer_spec0(const v34p *p) { return p->hk.peerInfo0 ? p->hk.peerInfo0 : &V34_INFO0; }
static const v34_infospec *peer_spec1(const v34p *p)
{
    if (p->hk.peerInfo1) return p->hk.peerInfo1;
    return p->p2PartA ? &V34_INFO1C : &V34_INFO1A;
}
static int stale_info0(const v34p *p)
{
    const v34_p2 *p2 = p->p2;
    int ack = peer_spec0(p)->ack_field;
    return p2->info0Repeats > 0 && p2->peerInfo0.have && !(ack >= 0 && p2->peerInfo0.v[ack]);
}
static int info0_done(const v34p *p)
{
    const v34_p2 *p2 = p->p2;
    int ack = peer_spec0(p)->ack_field;
    return p2->peerInfo0.have && ((ack >= 0 && p2->peerInfo0.v[ack]) || tone_seen(p2));
}

#define TRUTHY(x) ((x) != 0 && (x) == (x))



static int idx_of(const v34_p2 *p2, int kind)
{
    int k;
    for (k = 0; k < p2->nsteps; k++) if (p2->steps[k].kind == kind) return k;
    return -1;
}

static int until(v34p *p, int k)
{
    v34_p2 *p2 = p->p2;
    switch (k) {
    case A_A: return p2->peerInfo0.have && tone_seen(p2);
    case A_ABAR: return p2->peerRev >= 1;
    case A_L2: case B_L2: case B_RXA: return tone_seen(p2);
    case A_WAITB: case B_WAITA2: return p2->peerRev >= 2;
    case A_RXL: case B_RXL: return p2->probeEnded;
    case A_A2: case B_WAIT1A: return p2->peerInfo1.have;
    case B_B: return p2->peerInfo0.have && p2->peerRev >= 1;
    case B_B2: return p2->peerRev >= 3;
    default: return 0;
    }
}

void v34i_go(p2jump *j, int to) { memset(j, 0, sizeof *j); j->has = 1; j->to = to; }

static int p2_interrupt(v34p *p, int k, double past, p2jump *j)
{
    v34_p2 *p2 = p->p2;
    switch (k) {
    case A_A:
        if (lost_info0(p2, past) || stale_info0(p)) { v34i_go(j, A_INFO0X); return 1; }
        return 0;
    case A_ABAR:
        if (lost_info0(p2, past) || stale_info0(p)) { v34i_go(j, A_INFO0X); j->resetRev = 1; return 1; }
        return 0;
    case B_B:
        if (lost_info0(p2, past) || stale_info0(p)) { v34i_go(j, B_INFO0X); return 1; }
        return 0;
    case A_MARKS:
        if (!p2->peerInfo1.have && tone_seen(p2) && v34i_startup_timeout(p, "INFO1c")) { v34i_go(j, -1); j->stay = 1; return 1; }
        return 0;
    default: return 0;
    }
}

double v34i_bound(v34p *p, int k)
{
    double rtd = p->p2->rtd;
    switch (k) {
    case A_ABAR: case A_WAITB: case B_WAITA2: return P2_BOUND_REV2;
    case A_L2: return P2_BOUND_L2_ANS + rtd;
    case A_A2: return P2_BOUND_INFO1C + 2 * rtd;
    case B_B2: return P2_BOUND_REV3 + rtd;
    case B_L2: return P2_BOUND_L2_CALL + rtd;
    case B_WAIT1A: return P2_BOUND_INFO1A + rtd;
    default: return 0;
    }
}

static void recover(v34p *p, int k, p2jump *j)
{
    memset(j, 0, sizeof *j);
    switch (k) {
    case A_ABAR: case A_L2: v34i_go(j, A_A); j->resetRev = 1; return;
    case A_A2: v34i_go(j, A_MARKS); return;
    case B_WAITA2: v34i_go(j, B_RXA); j->resetRev = 1; return;
    case B_B2: v34i_go(j, B_B40B); j->fullTurnaround = 1; return;
    case B_L2: if (v34i_startup_timeout(p, "tone A after L2")) { v34i_go(j, -1); j->stay = 1; } return;
    case B_WAIT1A:
        if (p->p2->peerMarks) v34i_go(j, B_INFO1);
        else if (v34i_startup_timeout(p, "INFO1a")) { v34i_go(j, -1); j->stay = 1; }
        return;
    default: return;
    }
}

static int next_of(int k)
{
    switch (k) {
    case A_INFO0X: return A_A;
    case A_MARKS: return A_INFO1;
    case B_INFO0X: case B_RXA: return B_B;
    default: return -1;
    }
}

static void p2_rev(v34_p2 *p2)
{
    p2->txPhase += SM_PI;
    if (p2->ntxrev < 16) p2->txRevAt[p2->ntxrev++] = p2->tn;
}

static void p2_on_exit(v34p *p, int k)
{
    v34_p2 *p2 = p->p2;
    double ra, ta = p2->ntxrev > 0 ? p2->txRevAt[0] : NAN_D;
    if (k == A_ABAR) { ra = p2->nrev > 0 ? p2->revAt[0] : NAN_D; p2->rtd = jmax(0, (ra - ta) - P2_TURNAROUND); }
    else if (k == B_WAITA2) { ra = p2->nrev > 1 ? p2->revAt[1] : NAN_D; p2->rtd = jmax(0, (ra - ta) - P2_TURNAROUND); }
}

static int info0_bits(v34p *p, u8 *bits);
static int info1a_bits(v34p *p, u8 *bits);
static int info1c_bits(v34p *p, u8 *bits);

static int step_bits(v34p *p, int k, u8 *bits)
{
    switch (k) {
    case A_INFO0: case B_INFO0: case A_INFO0X: case B_INFO0X:
        return p->hk.info0 ? p->hk.info0(p->hk.ctx, bits) : info0_bits(p, bits);
    case A_INFO1: case B_INFO1:
        if (p->hk.info1) return p->hk.info1(p->hk.ctx, bits);
        return p->p2PartA ? info1a_bits(p, bits) : info1c_bits(p, bits);
    case A_MARKS: memset(bits, 1, P2_MARKS_RUN); return P2_MARKS_RUN;
    default: return 0;
    }
}

static int repeat_until(v34p *p, int k, int *has)
{
    *has = 1;
    if (k == A_INFO0X || k == B_INFO0X) return info0_done(p);
    if (k == A_MARKS) return p->p2->peerInfo1.have || tone_seen(p->p2);
    *has = 0;
    return 0;
}

static int dpsk_phases(const u8 *bits, int n, int start, u8 *out)
{
    int i, ph = start & 1;
    out[0] = (u8)ph;
    for (i = 0; i < n; i++) { ph = (ph + (bits[i] & 1)) & 1; out[i + 1] = (u8)ph; }
    return n + 1;
}

static double p2_sample(v34p *p, const v34_p2step *st)
{
    v34_p2 *p2 = p->p2;
    int answer = p->p2PartA;
    double hz, level, ghz, glevel, v;
    if (step_emit_max(st->kind) && p2->inStep >= step_emit_max(st->kind)) return 0;
    if (st->emit == P2E_SILENCE) return 0;
    if (st->emit == P2E_PROBE)
        return v34_probe_sample(p2->probeIdx++, (st->kind == A_L1 || st->kind == B_L1 ? p2_db(6) : p2_db(0)) * P2_NOMINAL);
    if (st->emit == P2E_INFO) {
        i32 k = (i32)floor(p2->infoPos / P2_BIT);
        int half = p2->infoPhases[SM_MIN(k, p2->ninfo - 1)];
        if (half != p2->infoHalf) { p2->txPhase += SM_PI; p2->infoHalf = half; }
        p2->infoPos++;
        hz = answer ? P2_TONE_A_HZ : P2_TONE_B_HZ;
        level = answer ? p2_db(-1) : p2_db(0);
        ghz = answer ? P2_GUARD_HZ : 0; glevel = answer ? p2_db(-7) : 0;
    } else {
        hz = answer ? P2_TONE_A_HZ : P2_TONE_B_HZ;
        level = answer ? p2_db(-1) : p2_db(0);
        ghz = answer ? P2_GUARD_HZ : 0; glevel = answer ? p2_db(0) : 0;
    }
    p2->txPhase += 2 * SM_PI * hz / SR;
    v = cos(p2->txPhase) * level * P2_NOMINAL;
    if (ghz) {
        p2->guardPhase += 2 * SM_PI * ghz / SR;
        v += cos(p2->guardPhase) * glevel * P2_NOMINAL;
    }
    return v;
}

static int p2_generate(v34p *p, float *out, i32 count)
{
    v34_p2 *p2 = p->p2;
    int spin = 0;
    i32 c;
    for (c = 0; c < count; c++) {
        v34_p2step *st;
        double past;
        int done = 0, k;
        p2jump j;
        memset(&j, 0, sizeof j);
        if (p2->step < 0 || p2->step >= p2->nsteps) return 0;
        st = &p2->steps[p2->step];
        k = st->kind;
        if (!p2->entered) {
            p2->entered = 1;
            p2->inStep = 0;
            p2->wantRev = has_count_rev(k);
            if (has_bound(k)) { st->bound_v = v34i_bound(p, k); st->has_bound = 1; }
            if (is_dur_from(k)) {
                double at = p2->forceTurnaround || p2->nrev == 0 ? NAN_D : p2->revAt[p2->nrev - 1];
                p2->forceTurnaround = 0;
                st->dur = at != at ? P2_TURNAROUND : jmin(P2_TURNAROUND, jmax(0, P2_TURNAROUND - (p2->tn - at)));
            }
            if (has_rev(k)) p2_rev(p2);
            if (k == A_INFO0X || k == B_INFO0X) p2->info0Repeats = 0;
            if (st->emit == P2E_INFO) {
                u8 bits[256];
                int n = step_bits(p, k, bits);
                p2->ninfo = dpsk_phases(bits, n, 0, p2->infoPhases);
                p2->infoPos = 0;
                p2->infoHalf = 0;
            }
            if (st->emit == P2E_PROBE) p2->probeIdx = 0;
        }
        past = p2->inStep;
        if (p2_interrupt(p, k, past, &j)) done = 1;
        else if (has_until(k)) {
            double mn = step_min(k), mx = step_max(k);
            int minOk = !mn || past >= mn, durOk = !TRUTHY(st->dur) || past >= st->dur;
            if (minOk && durOk && until(p, k)) done = 1;
            else if (mx && past >= mx) done = 1;
            else if (past >= (st->has_bound && TRUTHY(st->bound_v) ? st->bound_v : P2_BACKSTOP)) {
                done = 1;
                p2->ntimedOut++;
                recover(p, k, &j);
            }
        } else if (TRUTHY(st->dur) && past >= st->dur) done = 1;
        else if (st->emit == P2E_INFO && p2->infoPos >= p2->ninfo * P2_BIT) {
            int has, r = repeat_until(p, k, &has);
            if (has && !r) {
                u8 bits[256];
                int last = p2->infoPhases[p2->ninfo - 1], n = step_bits(p, k, bits);
                p2->ninfo = dpsk_phases(bits, n, last, p2->infoPhases);
                p2->infoPos = 0;
            } else done = 1;
        }
        if (j.has && j.stay) { done = 0; j.has = 0; st->bound_v = HUGE_VAL; st->has_bound = 1; }
        if (done) {
            int to;
            if (j.has && p2->recoveries < P2_MAX_RECOVERIES) {
                p2->recoveries++;
                if (j.resetRev) {
                    p2->peerRev = 0; p2->nrev = 0; p2->ntxrev = 0;
                    p2->haveRef = 0; p2->have_pend = 0;
                }
                if (j.fullTurnaround) p2->forceTurnaround = 1;
                to = idx_of(p2, j.to);
            } else {
                int nx = next_of(k);
                if (!j.has) p2_on_exit(p, k);
                if (nx >= 0) to = idx_of(p2, nx);
                else { to = p2->step + 1; while (to < p2->nsteps && p2->steps[to].recovery) to++; }
            }
            if (to < 0) return 0;
            p2->step = to; p2->entered = 0;
            if (p2->step >= p2->nsteps) return 0;
            if (++spin > P2_SPIN_CAP) return 0;
            c--;
            continue;
        }
        out[c] = (float)p2_sample(p, st);
        p2->inStep++;
        p2->tn++;
        spin = 0;
    }
    return 1;
}

/* the receive side of Phase 2 */
static void p2_hunt_info(v34p *p, v34_p2ph *ph)
{
    v34_p2 *p2 = p->p2;
    const v34_infospec *specs[2];
    int s, k;
    specs[0] = peer_spec0(p); specs[1] = peer_spec1(p);
    for (s = 0; s < 2; s++) {
        const v34_infospec *spec = specs[s];
        int fill = spec->length - (spec->crc[1] + 1), need = spec->length - fill;
        u8 bits[256];
        i32 vals[P2_MAX_FIELDS];
        if (ph->nbits < need) continue;
        memcpy(bits, ph->bits + ph->nbits - need, (size_t)need);
        for (k = 0; k < fill; k++) bits[need + k] = 1;
        if (!v34_info_parse(spec, bits, vals)) continue;
        if (s == 0) {
            if (p2->peerInfo0.have) p2->info0Repeats++;
            p2->peerInfo0.have = 1; memcpy(p2->peerInfo0.v, vals, sizeof vals);
        } else if (p2->peerInfo1.have) p2->info1Repeats++;
        else { p2->peerInfo1.have = 1; memcpy(p2->peerInfo1.v, vals, sizeof vals); }
        for (k = 0; k < P2_INFO_PHASES; k++) p2->info[k].nbits = 0;
        p2->haveRef = 0;
        p2->have_pend = 0;
        return;
    }
}

static void p2_info(v34p *p, v34_p2ph *ph, double I, double Q)
{
    int half;
    double nom = P2_NOMINAL;
    if (sm_hypot(I, Q) < P2_INFO_OFF * nom) {
        if (++ph->low >= P2_INFO_GAP) { ph->nbits = 0; ph->haveRef = 0; return; }
    } else ph->low = 0;
    if (!ph->haveRef) { ph->refI = I; ph->refQ = Q; ph->haveRef = 1; return; }
    half = (I * ph->refI + Q * ph->refQ) < 0 ? 1 : 0;
    ph->refI = I; ph->refQ = Q;
    ph->ones = half && sm_hypot(I, Q) >= P2_TONE_OFF * nom ? ph->ones + 1 : 0;
    if (ph->ones >= P2_MARKS_RUN) p->p2->peerMarks = 1;
    ph->bits[ph->nbits++] = (u8)half;
    if (ph->nbits > P2_INFO_HIST) { memmove(ph->bits, ph->bits + 1, (size_t)(ph->nbits - 1)); ph->nbits--; }
    p2_hunt_info(p, ph);
}

static void p2_point(v34p *p, double I, double Q, i32 n)
{
    v34_p2 *p2 = p->p2;
    double nom = P2_NOMINAL;
    if (sm_hypot(I, Q) < P2_TONE_OFF * nom) { p2->have_prev = 0; return; }
    if (p2->have_prev) {
        int flip = (I * p2->prev[0] + Q * p2->prev[1]) < 0 ? 1 : 0;
        p2->modSum += flip - p2->modRing[p2->modAt];
        p2->modRing[p2->modAt] = flip;
        p2->modAt = (p2->modAt + 1) % P2_MOD_WINDOW;
    }
    p2->have_prev = 1; p2->prev[0] = I; p2->prev[1] = Q;
    p2->modulated = p2->modSum >= P2_MOD_FLIPS;
    if (p2->toneOn && !p2->modulated && sm_hypot(I, Q) >= P2_TONE_ON * nom) {
        if (!p2->haveRef) { p2->refI = I; p2->refQ = Q; p2->haveRef = 1; p2->have_pend = 0; }
        else if (I * p2->refI + Q * p2->refQ < 0) {
            if (!p2->have_pend || I * p2->pend[0] + Q * p2->pend[1] <= 0) {
                p2->have_pend = 1; p2->pend[0] = I; p2->pend[1] = Q; p2->pendN = 1; p2->pendAt = n;
            } else if (++p2->pendN == P2_REV_CONFIRM) {
                if (p2->wantRev && p2->peerInfo0.have) {
                    p2->peerRev++;
                    if (p2->nrev < 16) p2->revAt[p2->nrev++] = p2->tn - (p2->n - p2->pendAt);
                }
                p2->refI = p2->pend[0]; p2->refQ = p2->pend[1];
                p2->have_pend = 0;
            }
        } else p2->have_pend = 0;
    }
}

static void p2_presence(v34p *p, double toneMag, double probeMag)
{
    v34_p2 *p2 = p->p2;
    double nom = P2_NOMINAL;
    int was = p2->toneOn, high, on;
    high = p2->toneOn ? toneMag > P2_TONE_OFF * nom : toneMag > P2_TONE_ON * nom;
    if (high) { p2->lowRuns = 0; p2->toneOn = 1; }
    else if (++p2->lowRuns >= P2_TONE_DROP) p2->toneOn = 0;
    if (was && !p2->toneOn) p2->haveRef = 0;
    on = p2->probeOn ? probeMag > P2_PROBE_OFF * nom : probeMag > P2_PROBE_ON * nom;
    if (on) { p2->probeOn = 1; p2->probeSeen++; return; }
    if (p2->probeOn && p2->probeSeen >= P2_PROBE_CONFIRM) p2->probeEnded = 1;
    p2->probeOn = 0;
}

void v34i_p2_receive(v34p *p, const float *x0, i32 count)
{
    v34_p2 *p2 = p->p2;
    i32 i;
    int k;
    if (!p2) return;
    for (i = 0; i < count; i++) {
        i32 n = p2->n++;
        double x = x0[i];
        double wt = 2 * SM_PI * p2->peerTone * n / SR, wp = 2 * SM_PI * P2_PROBE_BIN * n / SR;
        double mI, mQ;
        p2->pacc[0] += x * cos(wp);
        p2->pacc[1] -= x * sin(wp);
        p2->tacc[0] += x * cos(wt);
        p2->tacc[1] -= x * sin(wt);
        p2->paccN++;
        if (p2->paccN >= P2_PROBE_WIN) {
            double pI = 2 * p2->pacc[0] / p2->paccN, pQ = 2 * p2->pacc[1] / p2->paccN;
            double tI = 2 * p2->tacc[0] / p2->paccN, tQ = 2 * p2->tacc[1] / p2->paccN;
            p2->pacc[0] = p2->pacc[1] = p2->tacc[0] = p2->tacc[1] = 0;
            p2->paccN -= P2_PROBE_WIN;
            p2_presence(p, sm_hypot(tI, tQ), sm_hypot(pI, pQ));
        }
        mI = x * cos(wt); mQ = x * sin(wt);
        for (k = 0; k < P2_INFO_PHASES; k++) {
            v34_p2ph *ph = &p2->info[k];
            double I, Q;
            ph->acc[0] += mI;
            ph->acc[1] -= mQ;
            if (++ph->n < P2_BIT) continue;
            I = 2 * ph->acc[0] / ph->n; Q = 2 * ph->acc[1] / ph->n;
            ph->acc[0] = ph->acc[1] = 0; ph->n -= P2_BIT;
            if (k == 0) p2_point(p, I, Q, n);
            p2_info(p, ph, I, Q);
        }
    }
}

void v34i_new_p2(v34p *p)
{
    v34_p2 *p2 = p->p2;
    int k;
    if (!p2) p2 = p->p2 = SM_NEW(v34_p2);
    memset(p2, 0, sizeof *p2);
    p2->peerTone = p->p2PartA ? P2_TONE_B_HZ : P2_TONE_A_HZ;
    for (k = 0; k < P2_INFO_PHASES; k++) p2->info[k].n = JSROUND(k * P2_BIT / P2_INFO_PHASES);
    p2->chosenRate = -1;
}

/* the INFO sequences this end sends */
static int config_srates_le(i32 ceil_, i32 s) { return s <= ceil_ && (s == 2400 || s == 3200 || s == 3429); }

static int info0_bits(v34p *p, u8 *bits)
{
    i32 v[P2_MAX_FIELDS];
    memset(v, 0, sizeof v);
    v[I0_RATE2743] = 0;
    v[I0_RATE2800] = 0;
    v[I0_RATE3429] = config_srates_le(p->symCeil, 3429);
    v[I0_HIGH3200] = config_srates_le(p->symCeil, 3200);
    v[I0_ALLOW3429] = config_srates_le(p->symCeil, 3429);
    v[I0_1664] = 1;
    v[I0_ACK] = p->p2 && p->p2->peerInfo0.have ? 1 : 0;
    return v34_info_build(&V34_INFO0, v, bits);
}

int v34_info0_bits(v34p *p, u8 *bits) { return info0_bits(p, bits); }

static int info1c_bits(v34p *p, u8 *bits)
{
    i32 v[P2_MAX_FIELDS], rates[20];
    static const i32 S[3] = { 2400, 3200, 3429 };
    int k, j, n;
    memset(v, 0, sizeof v);
    for (j = 0; j < 3; j++) {
        i32 best = 0;
        if (S[j] > p->symCeil) continue;
        n = v34_rate_configs(S[j], rates);
        for (k = 0; k < n; k++) {
            i32 steps;
            if (rates[k] > p->configuredRate) continue;
            steps = IROUND(rates[k] / 2400.0); if (steps > 14) steps = 14;
            if (steps > best) best = steps;
        }
        for (k = 0; k < 6; k++) if (P2_SYMBOL_RATES[k] == S[j]) v[I1C_MAX(k)] = best;
    }
    for (k = 0; k < 6; k++) {
        i32 r = P2_SYMBOL_RATES[k];
        v[I1C_HIGH(k)] = (r == 2400 || r == 3200 || r == 3429) ? 1 : 0;
        v[I1C_PRE(k)] = 0;
    }
    p->p2->myMdLength = 0;
    return v34_info_build(&V34_INFO1C, v, bits);
}

static int info1a_bits(v34p *p, u8 *bits)
{
    i32 v[P2_MAX_FIELDS], rates[20], chosen = p->fe->CFG->sRate, best = 0;
    int k, idx = -1, n;
    const v34_info *peer = &p->p2->peerInfo1;
    memset(v, 0, sizeof v);
    for (k = 5; k >= 0; k--) {
        i32 r = P2_SYMBOL_RATES[k];
        if (config_srates_le(p->symCeil, r) && peer->have && peer->v[I1C_MAX(k)] > 0) { chosen = r; break; }
    }
    p->p2->chosenRate = chosen;
    p->p2->myMdLength = 0;
    for (k = 0; k < 6; k++) if (P2_SYMBOL_RATES[k] == chosen) idx = k;
    n = v34_rate_configs(chosen, rates);
    for (k = 0; k < n; k++) if (rates[k] <= p->configuredRate) { i32 s = IROUND(rates[k] / 2400.0); if (s > best) best = s; }
    v[I1A_HIGH] = ((chosen != 3429 || (p->base.cfg && p->base.cfg->v34_high_carrier_3429)) &&
                   (chosen == 2400 || chosen == 3200 || chosen == 3429)) ? 1 : 0;
    v[I1A_MAX] = best < 14 ? best : 14;
    v[I1A_A2C] = idx; v[I1A_C2A] = idx;
    return v34_info_build(&V34_INFO1A, v, bits);
}

/* ---- Phase 2's end ---------------------------------------------------------------- */

void v34_set_tx_shaping(v34p *p, int pre, int red)
{
    int off = p->base.cfg && p->base.cfg->v34_pre_emphasis_off, n = EMPHASIS_TAPS, k, i, have = 0;
    double *taps = p->txEmph.taps;
    if (!off && pre >= 1 && pre <= 10) {
        /* emphasisFilter: a windowed design of the Table 3/4 shape, unit power in band */
        double mid = (n - 1) / 2.0, power = 0, scale, baud = p->fe->BAUD, carrier = p->fe->FC;
        const int grid = 1024;
        for (i = 0; i < n; i++) taps[i] = 0;
        for (k = 0; k < grid; k++) {
            double f = (k + 0.5) / grid * SR / 2, fn = f / baud, db = 0, g;
            if (fn < 0) fn = 0;
            if (pre <= 5) db = 2 * pre * fn;
            else {
                double beta = 0.5 * (pre - 5), gamma = 2 * beta;
                if (fn <= 0.4) db = 0;
                else if (fn <= 0.8) db = beta * (fn - 0.4) / 0.4;
                else db = beta + gamma * ((fn < 1.2 ? fn : 1.2) - 0.8) / 0.4;
            }
            g = sm_pow(10.0, db / 20);
            for (i = 0; i < n; i++) taps[i] += g * cos(2 * SM_PI * f * (i - mid) / SR);
        }
        for (i = 0; i < n; i++) taps[i] *= (0.5 - 0.5 * cos(2 * SM_PI * i / (n - 1))) / grid;
        for (k = 0; k < 64; k++) {
            double f = carrier - baud / 2 + baud * (k + 0.5) / 64, re = 0, im = 0, r;
            for (i = 0; i < n; i++) { double w = 2 * SM_PI * f * i / SR; re += taps[i] * cos(w); im -= taps[i] * sin(w); }
            r = sm_hypot(re, im);
            power += r * r;
        }
        scale = 1 / sqrt(power / 64);
        for (i = 0; i < n; i++) taps[i] *= scale;
        have = 1;
    }
    if (have || red) {
        p->have_txEmph = 1;
        if (!have) { taps[0] = 1; n = 1; }
        p->txEmph.n = n;
        memset(p->txEmph.hist, 0, sizeof p->txEmph.hist);
        p->txEmph.gain = sm_pow(10.0, -red / 20.0);
        p->txEmph.index = pre; p->txEmph.red = red; p->txEmph.armed = 0;
    } else p->have_txEmph = 0;
}

void v34_use_symbol_rate(v34p *p, i32 S)
{
    i32 at[20], rate;
    int n, k;
    if (S <= 0 || S == p->fe->CFG->sRate || !(S == 2400 || S == 3200 || S == 3429)) return;
    n = v34_rate_configs(S, at);
    if (!n) return;
    rate = at[0];
    for (k = 0; k < n; k++) if (at[k] <= p->configuredRate) rate = at[k];
    p->fe = v34i_front_end(p, rate, S);
    v34i_set_gains(p);
    p->configuredRate = rate;
    p->rate = rate;
    p->txD = v34i_data_cfg(p, rate, 0);
    p->rxD = p->txD;
    v34_coder_init(&p->txCoder, p->txD->cfg, 0);
    v34_coder_init(&p->rxCoder, p->rxD->cfg, 0);
    p->rxOn = 0; p->rxLow = 0;
    v34i_reset_rx(p);
}

static int symbol_rate_index(v34p *p, const v34_info *info1)
{
    int k;
    if (!p->call) {
        for (k = 0; k < 6; k++) if (P2_SYMBOL_RATES[k] == p->p2->chosenRate) return k;
        return -1;
    }
    return (int)info1->v[I1A_A2C];
}

static void settle_symbol_rate(v34p *p, const v34_info *info1)
{
    int idx = symbol_rate_index(p, info1), pre;
    i32 rate = idx >= 0 && idx < 6 ? P2_SYMBOL_RATES[idx] : 0;
    v34_use_symbol_rate(p, rate);
    if (!p->call) pre = rate ? (int)info1->v[I1C_PRE(idx)] : 0;
    else pre = (int)info1->v[I1A_PRE];
    v34_set_tx_shaping(p, pre, (int)info1->v[0]);
}

static void note_symbol_rate(v34p *p, const v34_info *info1)
{
    int idx = symbol_rate_index(p, info1);
    i32 rate = idx >= 0 && idx < 6 ? P2_SYMBOL_RATES[idx] : 0;
    p->negotiatedSymbolRate = rate ? rate : -1;
    p->rateMismatch = rate && rate != p->fe->CFG->sRate;
}

static void p2_settle(v34p *p)
{
    v34_p2 *p2 = p->p2;
    const v34_info *info1;
    int md;
    if (!p2 || p2->settled) return;
    p2->settled = 1;
    p->rtdSamples = p2->rtd;
    sm_echo_set_reach(&p->ec, p2->rtd);
    info1 = &p2->peerInfo1;
    if (!info1->have) { p->phase2Incomplete = 1; return; }
    if (!p->hk.settle) settle_symbol_rate(p, info1);
    md = peer_spec1(p)->md_field;
    p->mdSymbols = IROUND(p2->myMdLength * 0.035 * p->fe->BAUD);
    p->peerMdSymbols = IROUND((md >= 0 ? info1->v[md] : 0) * 0.035 * p->fe->BAUD);
    if (p->hk.settle) { p->hk.settle(p->hk.ctx, p2, info1); return; }
    note_symbol_rate(p, info1);
}

void v34_fallback_to_call(v34p *p, const v34_info *info1)
{
    v34_p2 *p2 = p->p2;
    const v34_infospec *peer0 = p->hk.peerInfo0;
    p->call = 1;
    p->v90Up = 0; p->noRetrain = 0; p->hk.onStartupTimeout = 0; p->have_rtw = 0;
    p->phase2Only = 0; p->hk.has_p4 = 0; p->renegInData = 0;
    p->p2PartA = 0;
    p->hk.info0 = 0; p->hk.info1 = 0; p->hk.settle = 0; p->hk.peerInfo1 = 0; p->hk.peerInfo0 = peer0;
    p2->peerInfo1 = *info1;
    settle_symbol_rate(p, info1);
    p->mdSymbols = IROUND(p2->myMdLength * 0.035 * p->fe->BAUD);
    p->peerMdSymbols = IROUND(info1->v[I1A_MD] * 0.035 * p->fe->BAUD);
    note_symbol_rate(p, info1);
    v34i_build_connect_script(p);
    v34i_drop_kind(p, CK_PHASE2);
}

/* ---- Phase 3 and 4: the transmitter -------------------------------------------- */
enum { SEG_S, SEG_SBAR, SEG_MD, SEG_PP, SEG_TRN };

static void seg(v34p *p, int kind, i32 len, int tag)
{
    p->headSeg[p->nseg].kind = kind; p->headSeg[p->nseg].len = len; p->headSeg[p->nseg].tag = tag;
    p->headLen += len;
    p->nseg++;
}

static v34_ip trn_symbol(v34p *p)
{
    int i1 = scramble(&p->scr3, p->txTap, 1), i2 = scramble(&p->scr3, p->txTap, 1);
    return P3_P0_CW[(2 * i2 + i1) & 3];
}

static v34_ip s_sym(i32 n) { return P3_P0_CW[(n & 1) ? 3 : 0]; }
static v34_ip sbar_sym(i32 n) { return P3_P0_CW[(n & 1) ? 1 : 2]; }
static int rotation_of(v34_ip q)
{
    int r;
    for (r = 0; r < 4; r++) if (P3_P0_CW[r].i == q.i && P3_P0_CW[r].q == q.q) return r;
    return 0;
}

static void build_phase3(v34p *p)
{
    int ecTag = !p->ecTagged && !p->v90Lead && !p->hk.has_tail, tag;
    i32 trnLen;
    if (p->have_txEmph) p->txEmph.armed = 1;
    p->ecTagged = 1;
    tag = ecTag ? 1 : 0;
    p->nseg = 0; p->headLen = 0; p->headK = 0; p->segi = 0; p->segk = 0;
    seg(p, SEG_S, P3_S_SYMBOLS, tag);
    seg(p, SEG_SBAR, P3_SBAR_SYMBOLS, tag);
    if (p->mdSymbols > 0) {
        seg(p, SEG_MD, p->mdSymbols, tag);
        seg(p, SEG_S, P3_S_SYMBOLS, tag);
        seg(p, SEG_SBAR, P3_SBAR_SYMBOLS, tag);
    }
    if (ecTag && !p->call) tag = 2;
    seg(p, SEG_PP, P3_PP_SYMBOLS, tag);
    if (ecTag) tag = 3;
    trnLen = (p->v90Lead || p->hk.has_tail) ? TRN_SYMBOLS : SM_MAX(TRN_SYMBOLS, IROUND(TRN_S * p->fe->BAUD));
    p->ecTrnSymbols = trnLen;
    seg(p, SEG_TRN, trnLen, tag);
    memset(&p->p3t, 0, sizeof p->p3t);
    p->p3t.on = 1;
    p->p3t.stage = p->hk.has_tail ? p->hk.tail_first : (!p->call ? ST_JANS : ST_J);
    p->p3HeadRemaining = p->headLen;
}

/* the next symbol of the Phase 3 head, built as the JavaScript's whole array would hold it */
static void head_next(v34p *p)
{
    int kind = p->headSeg[p->segi].kind, tag = p->headSeg[p->segi].tag;
    i32 k = p->segk;
    double g = p->g_s;
    v34_ip q;
    if (kind == SEG_PP) {
        double a = v34_pp_phase((int)k);
        push_sym(p, cos(a) * p->g_pp, sin(a) * p->g_pp, tag);
    } else {
        if (kind == SEG_S) q = s_sym(k);
        else if (kind == SEG_SBAR) q = sbar_sym(k);
        else {
            if (kind == SEG_TRN && k == 0) p->scr3 = 0;
            q = trn_symbol(p);
            if (kind == SEG_TRN && k == p->headSeg[p->segi].len - 1) p->p3t.enc_z = rotation_of(q);
        }
        push_sym(p, q.i * g, q.q * g, tag);
    }
    p->headK++;
    if (++p->segk >= p->headSeg[p->segi].len) { p->segi++; p->segk = 0; }
}

static double rtd_s(v34p *p) { return p->rtdSamples / SR; }
static i32 j_cap(v34p *p) { return (i32)ceil((J_DEADLINE_S + rtd_s(p)) * p->fe->BAUD / (P3_J_BITS / 2)); }
static i32 p4_cap(v34p *p, int bits)
{
    int per = p->p3t.size16 ? 4 : 2;
    return (i32)ceil((P4_DEADLINE_S + 3 * rtd_s(p)) * p->fe->BAUD / ((double)bits / per));
}
int v34i_pp_sbar(v34p *p) { return p->peerMdSymbols > 0 ? 2 : 1; }


static void set_bits(v34_p3tx *t, const u8 *b, int n)
{
    memset(t->bitbuf, 0, sizeof t->bitbuf);
    memcpy(t->bitbuf, b, (size_t)n);
    t->nbits = n; t->bitPos = 0;
}

static void set_pat(v34_p3tx *t, const char *pat)
{
    u8 b[16]; int k;
    for (k = 0; k < 16; k++) b[k] = (u8)(pat[k] == '1');
    set_bits(t, b, 16);
}

static void set_run(v34_p3tx *t, int run, i32 len) { t->run = run; t->runLen = len; t->count = 0; }

static int p3_advance(v34p *p, v34_p3tx *t)
{
    v34_p3rx *r = &p->p3;
    switch (t->stage) {
    case ST_JANS:
        if (t->reps >= P4_SEQ_MIN_REPS && (r->sbarCount >= 1 || t->reps >= j_cap(p))) return 0;
        t->reps++; set_pat(t, P3_J4); return 1;
    case ST_J:
        if (t->reps >= P4_SEQ_MIN_REPS && (r->sbarCount > v34i_pp_sbar(p) || t->reps >= j_cap(p))) {
            if (r->sbarCount <= v34i_pp_sbar(p) && v34i_startup_timeout(p, "Phase 4 S")) { t->reps++; set_pat(t, P3_J4); return 1; }
            t->stage = ST_JPRIME; return 1;
        }
        t->reps++; set_pat(t, P3_J4); return 1;
    case ST_JPRIME:
        set_pat(t, P3_JPRIME); t->stage = ST_P4TRN; return 1;
    case ST_P4TRN: {
        double p4s = p->base.cfg && p->base.cfg->v34_phase4_trn_s > 0 ? p->base.cfg->v34_phase4_trn_s : TRN_S;
        i32 len;
        if (!t->reneg) p->p4Reached = 1;
        t->size16 = p->peerJ == 16 && !t->reneg;
        p->scr3 = 0;
        len = (t->reneg || p->v90Lead || p->hk.has_tail) ? P4_TRN_SYMBOLS
            : SM_MAX(P4_TRN_SYMBOLS, 2 * IROUND(p4s * p->fe->BAUD / 2));
        set_run(t, RUN_P4TRN, len);
        t->stage = ST_P4MP;
        t->mpReps = 0;
        return 1;
    }
    case ST_P4MP:
        if (t->mpReps >= P4_SEQ_MIN_REPS && (p->have_peerMP || t->mpReps >= p4_cap(p, MP_BITS))) {
            if (!p->have_peerMP && v34i_startup_timeout(p, "MP")) { t->mpReps++; set_bits(t, v34i_mp_bits(p, 0), MP_BITS); return 1; }
            t->stage = ST_P4MPP; t->mpReps = 0; return 1;
        }
        t->mpReps++; set_bits(t, v34i_mp_bits(p, 0), MP_BITS); return 1;
    case ST_P4MPP:
        if (t->mpReps >= P4_SEQ_MIN_REPS && (p->have_peerMPPrime || p->peerE || t->mpReps >= p4_cap(p, MP_BITS))) {
            if (!(p->have_peerMPPrime || p->peerE) && v34i_startup_timeout(p, "E")) { t->mpReps++; set_bits(t, v34i_mp_bits(p, 1), MP_BITS); return 1; }
            t->stage = ST_P4E; return 1;
        }
        t->mpReps++; set_bits(t, v34i_mp_bits(p, 1), MP_BITS); return 1;
    case ST_P4E: {
        u8 e[E_BITS];
        memset(e, 1, sizeof e);
        set_bits(t, e, E_BITS); t->stage = ST_B1; return 1;
    }
    case ST_B1:
        return 2;
    case ST_P4CPT: {
        const u8 *b; int n;
        if (p->hk.rbarSeen(p->hk.ctx)) { t->stage = ST_P4CP; t->mpReps = 0; return 1; }
        n = p->hk.cptBits(p->hk.ctx, &b); set_bits(t, b, n); return 1;
    }
    case ST_P4CP: {
        const u8 *b; int n;
        if (t->mpReps >= P4_SEQ_MIN_REPS && (p->hk.mpSeen(p->hk.ctx) || t->mpReps >= P4_MP_MAX_REPS)) {
            t->stage = ST_P4CPP; t->mpReps = 0; return 1;
        }
        t->mpReps++; n = p->hk.cpBits(p->hk.ctx, 0, &b); set_bits(t, b, n); return 1;
    }
    case ST_P4CPP: {
        const u8 *b; int n;
        if (t->mpReps >= P4_SEQ_MIN_REPS && (p->hk.mpDone(p->hk.ctx) || t->mpReps >= P4_MP_MAX_REPS)) { t->stage = ST_P4E; return 1; }
        t->mpReps++; n = p->hk.cpBits(p->hk.ctx, 1, &b); set_bits(t, b, n); return 1;
    }
    case ST_JA:
        if (p->hk.sbarD(p->hk.ctx)) { t->stage = ST_JASIL; return 1; }
        set_bits(t, p->hk.jaBits, p->hk.njaBits); return 1;
    case ST_JASIL:
        return 0;
    case ST_SHOLD:
        if (p->hk.jprimeD(p->hk.ctx)) { t->stage = ST_SBARJP; return 1; }
        set_run(t, RUN_S, P3_S_SYMBOLS); return 1;
    case ST_SBARJP:
        set_run(t, RUN_SBAR, P3_SBAR_SYMBOLS);
        t->stage = p->hk.dilRequested ? ST_SCR : ST_END;
        return 1;
    case ST_SCR:
        if (p->hk.dilDone(p->hk.ctx)) { t->stage = ST_STERM; return 1; }
        set_run(t, RUN_SCR, 1); return 1;
    case ST_STERM:
        set_run(t, RUN_S, P3_S_SYMBOLS); t->stage = ST_SBARTERM; return 1;
    case ST_SBARTERM:
        set_run(t, RUN_SBAR, P3_SBAR_SYMBOLS); t->stage = p->hk.has_p4 ? ST_P4CPT : ST_END; return 1;
    default:
        return 0;
    }
}

static int jenc(v34_p3tx *t, int i1, int i2)
{
    t->enc_z = (t->enc_z + ((2 * (i2 & 1) + (i1 & 1)) & 3)) & 3;
    return t->enc_z;
}

/* _p3Next: 0 the script is done, 1 a symbol, 2 enter data mode */
static int p3_next(v34p *p, double *si, double *sq)
{
    v34_p3tx *t = &p->p3t;
    if (!t->on || t->done) return 0;
    for (;;) {
        int r;
        if (t->nbits && t->bitPos < t->nbits) {
            const u8 *b = t->bitbuf;
            int i1 = scramble(&p->scr3, p->txTap, b[t->bitPos]);
            int i2 = scramble(&p->scr3, p->txTap, b[t->bitPos + 1]);
            if (t->size16) {
                int q1 = scramble(&p->scr3, p->txTap, b[t->bitPos + 2]);
                int q2 = scramble(&p->scr3, p->txTap, b[t->bitPos + 3]);
                v34_ip pt;
                t->bitPos += 4;
                t->z = (t->z + ((i2 << 1) | i1)) & 3;
                pt = v34_rot_cw(MP16_POINTS[(q2 << 1) | q1], t->z);
                *si = pt.i * p->g_p16; *sq = pt.q * p->g_p16;
                return 1;
            }
            t->bitPos += 2;
            {
                v34_ip pt = P3_P0_CW[jenc(t, i1, i2)];
                *si = pt.i * p->g_s; *sq = pt.q * p->g_s;
            }
            return 1;
        }
        if (t->run != RUN_NONE && t->count < t->runLen) {
            i32 k = t->count++;
            v34_ip q;
            if (t->run == RUN_S) q = s_sym(k);
            else if (t->run == RUN_SBAR) q = sbar_sym(k);
            else if (t->run == RUN_S_SBAR) q = k < P3_S_SYMBOLS ? s_sym(k) : sbar_sym(k - P3_S_SYMBOLS);
            else if (t->run == RUN_SCR) {
                int i1 = scramble(&p->scr3, p->txTap, 1), i2 = scramble(&p->scr3, p->txTap, 1);
                q = P3_P0_CW[jenc(t, i1, i2)];
            } else {
                if (t->size16) {
                    double kk = p->g_p16 / p->g_s;
                    int i1 = scramble(&p->scr3, p->txTap, 1), i2 = scramble(&p->scr3, p->txTap, 1);
                    int q1 = scramble(&p->scr3, p->txTap, 1), q2 = scramble(&p->scr3, p->txTap, 1);
                    int lastI = (i2 << 1) | i1;
                    v34_ip pt = v34_rot_cw(MP16_POINTS[(q2 << 1) | q1], lastI);
                    if (k == t->runLen - 1) t->z = lastI;
                    *si = (pt.i * kk) * p->g_s; *sq = (pt.q * kk) * p->g_s;
                    return 1;
                }
                q = trn_symbol(p);
                if (k == t->runLen - 1) t->enc_z = rotation_of(q);
            }
            *si = q.i * p->g_s; *sq = q.q * p->g_s;
            return 1;
        }
        t->nbits = 0; t->bitPos = 0; t->run = RUN_NONE; t->count = 0;
        r = p3_advance(p, t);
        if (r == 2) { t->done = 1; return 2; }
        if (!r) { t->done = 1; return 0; }
    }
}

void v34i_tail_script(v34p *p, int stage, int run, i32 runLen, int enc_z)
{
    memset(&p->p3t, 0, sizeof p->p3t);
    p->p3t.on = 1;
    p->p3t.stage = stage;
    p->p3t.enc_z = enc_z;
    set_run(&p->p3t, run, runLen);
}

void v34_send_reneg_v90(v34p *p)
{
    v34i_unsend_partial(p);
    p->txWarmup = 0;
    v34i_tail_script(p, ST_P4CP, RUN_S_SBAR, P3_S_SYMBOLS + P3_SBAR_SYMBOLS, 1);
    p->p3t.reneg = 1;
    p->p3HeadRemaining = 0;
    p->headK = p->headLen = 0;
    p->p3Active = 1;
}

/* ---- data mode transmit ----------------------------------------------------------- */

static int tx_bit(v34p *p)
{
    int by;
    if (p->txWarmup > 0) { p->txWarmup--; return scramble(&p->scr, p->txTap, 1); }
    if (p->txFrameLen) {
        int b = p->txFrame[p->txFramePos++];
        if (p->txFramePos >= p->txFrameLen) p->txFrameLen = 0;
        return scramble(&p->scr, p->txTap, b);
    }
    if (p->link) return scramble(&p->scr, p->txTap, p->link->next_bit(p->link->ctx));
    by = sm_bq_shift(&p->txq);
    if (by >= 0) {
        int k;
        p->txFrame[0] = 0;
        for (k = 0; k < 8; k++) p->txFrame[1 + k] = (u8)((by >> k) & 1);
        p->txFrame[9] = 1;
        p->txFrameLen = 10;
        p->txFramePos = 1;
        return scramble(&p->scr, p->txTap, 0);
    }
    return scramble(&p->scr, p->txTap, 1);
}

static void encode_frame_symbols(v34p *p)
{
    i32 idx = p->txFrameIdx++;
    const v34_cfg *cfg = p->txD->cfg;
    int high = v34_is_high(cfg, idx), nb = high ? cfg->frameBitsHigh : cfg->frameBitsLow, i;
    u8 bits[200];
    sm_pt pts[8];
    double k;
    for (i = 0; i < nb; i++) bits[i] = (u8)tx_bit(p);
    v34_coder_encode(&p->txCoder, bits, high, pts);
    k = sqrt(p->g_meanE / p->txD->meanE) * (p->txCoder.powerScale ? p->txCoder.powerScale : 1);
    if (k != 1) for (i = 0; i < 8; i++) { pts[i].i *= k; pts[i].q *= k; }
    for (i = 0; i < 8; i++) push_sym(p, pts[i].i, pts[i].q, 0);
}

static void enter_data_tx(v34p *p)
{
    const v34_cfg *cfg;
    i32 b1 = 0;
    int i;
    p->p3Active = 0;
    p->scr = 0;
    v34i_use_rate(p, 1);
    v34_coder_reset(&p->txCoder);
    p->txFrameIdx = 0;
    cfg = p->txD->cfg;
    for (i = 0; i < cfg->P; i++) b1 += v34_bits_for_frame(cfg, i);
    p->txWarmup = b1;
    p->txFrameLen = 0;
}

static void ensure_symbols(v34p *p, i32 k)
{
    if (!p->txContinuous) return;
    if (p->p3Active) {
        while (p->txSymBase + p->txLen <= k) {
            double si, sq;
            int r;
            if (p->headK < p->headLen) { head_next(p); continue; }
            r = p3_next(p, &si, &sq);
            if (r == 2) { enter_data_tx(p); break; }
            if (!r) {
                p->p3Active = 0;
                p->txContinuous = 0;
                p->txEndSample = (i32)ceil((p->txSymBase + p->txLen + p->fe->SPAN / 2.0) * p->fe->SPS);
                return;
            }
            push_sym(p, si, sq, 0);
        }
        if (p->p3Active) return;
    }
    while (p->txSymBase + p->txLen <= k) encode_frame_symbols(p);
}

static void start_burst(v34p *p, int kind)
{
    v34i_reset_tx_burst(p);
    p->scr = 0;
    v34_coder_reset(&p->txCoder);
    if (kind == CK_TONE) {
        p->txMode = TXM_TONE;
        p->txEndSample = ANS_TONE_SAMPLES;
        p->txState = 1;
        p->idleSamples = 0;
        return;
    }
    if (kind == CK_PHASE2) {
        v34_p2 *p2 = p->p2;
        p->p2Started = 1;
        build_phase2(p);
        if (p->leadSilence && p2->steps[0].emit == P2E_SILENCE) {
            p2->steps[0].dur += p->leadSilence; p2->steps[0].has_dur = 1;
            p->leadSilence = 0;
        }
        if (p->p2Retrain) {
            int at = idx_of(p2, p->p2PartA ? A_A : B_B), k, n = 1;
            v34_p2step tmp[P2_MAXSTEPS];
            p->p2Retrain = 0;
            v34i_step(&tmp[0], P2_RSIL, P2E_SILENCE, RETRAIN_SILENCE, 0);
            for (k = at; k < p2->nsteps; k++) tmp[n++] = p2->steps[k];
            memcpy(p2->steps, tmp, sizeof tmp);
            p2->nsteps = n;
        }
        p2->step = 0; p2->entered = 0;
        p->txMode = TXM_PHASE2;
        p->txState = 1;
        p->idleSamples = 0;
        return;
    }
    if (kind == CK_PHASE3) {
        build_phase3(p);
        p->txContinuous = 1;
        p->p3Active = 1;
        p->txState = 1;
        p->idleSamples = 0;
        return;
    }
    if (kind == CK_PHASE3_RESUME) {
        p->p3t.stage = p->hk.resumeAt;
        p->p3t.done = 0; p->p3t.nbits = 0; p->p3t.bitPos = 0;
        p->p3t.run = RUN_NONE; p->p3t.count = 0;
        p->txContinuous = 1;
        p->p3Active = 1;
        p->txState = 1;
        p->idleSamples = 0;
        return;
    }
    /* phase4 */
    v34i_tail_script(p, ST_P4TRN, RUN_S_SBAR, P3_S_SYMBOLS + P3_SBAR_SYMBOLS, p->p3t.enc_z);
    p->p3HeadRemaining = 0;
    p->txContinuous = 1;
    p->p3Active = 1;
    p->txState = 1;
    p->idleSamples = 0;
}

static void maybe_start_burst(v34p *p)
{
    int gate, kind, k;
    if (!p->nconn) return;
    if (p->idleSamples < p->connectQ[0].gap) return;
    gate = p->connectQ[0].gate;
    if (gate == G_J && !p->peerJ) {
        if (p->idleSamples < S_GATE_TIMEOUT + 2 * p->rtdSamples) return;
        if (v34i_startup_timeout(p, "J")) return;
        p->sGateTimedOut = 1;
    }
    if (gate == G_JD && !(p->hk.has_tail && p->hk.jdReceived(p->hk.ctx))) {
        if (p->idleSamples < S_GATE_TIMEOUT) return;
        p->sGateTimedOut = 1;
    }
    kind = p->connectQ[0].kind;
    for (k = 1; k < p->nconn; k++) p->connectQ[k - 1] = p->connectQ[k];
    p->nconn--;
    start_burst(p, kind);
}

static void ec_tag(v34p *p, i32 n, double st)
{
    const v34_txsym *sym;
    int tag;
    if (p->ecSpan_end >= 0) return;
    sym = sym_at(p, IROUND(st) - p->txSymBase);
    tag = sym ? sym->cond : 0;
    if (tag && p->ecSpan_start < 0) p->ecSpan_start = n;
    if (tag >= 2 && p->ecSpan_trnStart < 0) p->ecSpan_trnStart = n;
    if (tag == 3 && p->ecSpan_searchFrom < 0) {
        i32 room = (i32)floor(p->ecTrnSymbols * p->fe->SPS) - ECH_FIND - ECH_SETTLE;
        p->ecSpan_searchFrom = n + SM_MAX(0, SM_MIN(p->ec.max_lag, room));
    }
    if (!tag && p->ecSpan_start >= 0) { p->ecSpan_end = n; if (p->ecSpan_trnEnd < 0) p->ecSpan_trnEnd = n; }
    else if (tag < 2 && p->ecSpan_trnStart >= 0 && p->ecSpan_trnEnd < 0) p->ecSpan_trnEnd = n;
}

static void generate_inner(v34p *p, float *out, i32 count)
{
    const v34_fe *f;
    i32 c;
    for (c = 0; c < count; c++) out[c] = 0;
    if (p->txState != 1) {
        maybe_start_burst(p);
        if (p->txState != 1) { p->idleSamples += count; return; }
    }
    if (p->txMode == TXM_TONE) {
        for (c = 0; c < count; c++) {
            i32 n = p->txN++;
            if (p->txEndSample >= 0 && n >= p->txEndSample) { p->txState = 0; v34i_reset_tx_burst(p); break; }
            out[c] = (float)(sin(2 * SM_PI * ANS_TONE_FREQ * n / SR) * TONE_AMP);
        }
        return;
    }
    if (p->txMode == TXM_PHASE2) {
        if (!p2_generate(p, out, count)) {
            p2_settle(p);
            p->txState = 0;
            v34i_reset_tx_burst(p);
        }
        return;
    }
    for (c = 0; c < count; c++) {
        i32 n = p->txN++, m, kb, i, i0;
        int ph, len, ci;
        const double *w;
        double ai = 0, aq = 0;
        f = p->fe;
        if (!p->txContinuous && p->txEndSample >= 0 && n >= p->txEndSample) { p->txState = 0; v34i_reset_tx_burst(p); break; }
        ph = (int)(n % f->SPS_P); m = (n - ph) / f->SPS_P;
        w = f->TX_W[ph]; len = f->TX_LEN[ph];
        kb = f->TX_KLO[ph] + m * f->SPS_Q;
        ensure_symbols(p, kb + len - 1);
        f = p->fe;
        i0 = 0;
        if (-kb > i0) i0 = -kb;
        if (p->txSymBase - kb > i0) i0 = p->txSymBase - kb;
        for (i = i0; i < len; i++) {
            const v34_txsym *s = sym_at(p, kb + i - p->txSymBase);
            if (!s) break;
            ai += s->i * w[i]; aq += s->q * w[i];
        }
        ci = v34i_car_idx(f, n);
        out[c] = (float)((ai * f->CAR_COS[ci] - aq * f->CAR_SIN[ci]) * p->g_tx);
        if (p->ecSpan_end < 0) ec_tag(p, p->ecTx + c, n / f->SPS);
    }
    if (p->txContinuous) {
        i32 oldest = (i32)floor(p->txN / p->fe->SPS - p->fe->SPAN) - 1, drop = oldest - p->txSymBase;
        if (drop > 512) { p->txSymBase += drop; p->txLen -= drop; }
    }
}


void v34i_generate(sm_proto *b, float *out, i32 count)
{
    v34p *p = (v34p *)b;
    i32 n0, k;
    if (p->pendingRetrain) { const char *why = p->pendingRetrain; p->pendingRetrain = 0; v34i_begin_retrain(p, why); }
    n0 = p->ecTx;
    generate_inner(p, out, count);
    if (p->have_txEmph && p->txEmph.armed) {
        int n = p->txEmph.n, i;
        for (k = 0; k < count; k++) {
            double y = 0;
            memmove(p->txEmph.hist + 1, p->txEmph.hist, sizeof(double) * (size_t)(n - 1));
            p->txEmph.hist[0] = out[k];
            for (i = 0; i < n; i++) y += p->txEmph.taps[i] * p->txEmph.hist[i];
            out[k] = (float)(y * p->txEmph.gain);
        }
    }
    if (p->ecOn) for (k = 0; k < count; k++) sm_echo_sent(&p->ec, n0 + k, out[k]);
    p->ecTx = n0 + count;
}
