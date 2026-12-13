/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * C port of SynthLink's protocols/V32.js and protocols/V32bis.js: V.32
 * (4800, 9600 and trellis-coded 9600 bit/s) and V.32bis (4800 to 14 400
 * bit/s, renegotiation), full duplex at 2400 baud on 1800 Hz with an echo
 * canceller.  The two JavaScript classes are one design that differs in its
 * rate table, constellations and V.32bis's extras, so they are one pump here
 * with `bis` choosing.
 *
 * Ported from BinModem <https://github.com/CasualArclamp/BinModem> (GPL-3.0-or-
 * later, see NOTICE): convEncode and the Viterbi decoder, from
 * crates/datapump/src/v32/trellis.rs; the measure of unsatisfactory reception
 * and the rates a retrain then offers, from crates/datapump/src/v32/startup.rs.
 *
 * Deviations, both for 16-bit segments and neither changing what is decoded:
 * the transmit side keeps only the symbols its pulse shaping can still reach
 * (the JavaScript builds the whole training up front), and the start-up
 * receiver drops samples its hunt can no longer read back to.
 */
#include "v32int.h"

#define BAUD 2400
#define FC 1800
#define SPS (8000.0 / 2400.0)
#define HUNT_TRIES 2
#define ROLLOFF 0.25
#define SPAN 10
#define UART_ARM_MARKS 8
#define RX_A 0.02
#define RX_HI 0.0028
#define RX_LO 0.00157
#define RX_HANG 48
#define DROP_LEVEL 0.002
#define DROP_MIN 12
#define DROP_MAX 320
#define ONSET_FRAC 0.5
#define RATE_MIN_REPEATS 6
#define E_TO_DATA 128
#define RUN_CONFIRM 12
#define GATE_TIMEOUT 48000L
#define ANS_TONE_FREQ 2100
#define ANS_INITIAL_SILENCE 14400L
#define ANS_TONE_SAMPLES 26400L
#define ANS_SILENCE 600L
#define PREFACE_GAP 54L
#define EC_GUARD 160
#define EQ_L SEQ_L
#define EQ_MU_TRAIN 0.03
#define EQ_MU_DATA 0.003
#define EQ_GATE 0.5
#define EQ_GEAR_FROM 0.07
#define EQ_GEAR_MAX 4.0
#define EQ_GEAR_TRN 3.0
#define TRK_TIMING 0.005
#define TRK_TFREQ 2e-5
#define TRK_PHASE 0.03
#define TRK_GAIN 0.02
#define TRK_FREQ 3e-4
#define TRELLIS_BIT 8
#define RETRAIN_MUTE 16
#define UNSAT_AVG 100.0
#define RETRAIN_PATIENCE 5.0
#define RETRAIN_HOLD 15.0
#define R1_PATIENCE 6.0
#define RATE_PATIENCE 12.0
#define R1_ENDED 8
#define SU_MEASURE_FROM 512
#define TRN_MARGIN 0.85
#define TREND_SPAN 128
#define TREND_FALL 1.15
#define UNSAT_GAP 0.30
#define UNSAT_HOLD 2400
#define RESYNC_BUDGET 100000.0
#define STEP_WINDOW 20.0
#define RN_PRE 64
#define RN_SEQS 8
#define RN_ONES 24
#define RN_MIN 32
#define RN_PATIENCE 3.0
#define VIT_DEPTH 24
#define TXR 32                          /* transmit symbols kept: SPAN + 1 suffice */
#define NDROPS 64

static const int QUAD_OF_ROT[4] = { 2, 3, 0, 1 };
static const int BASE_I[4] = { 1, 3, 1, 3 }, BASE_Q[4] = { 1, 1, 3, 3 };
static const u8 TAB1[4][4] = { { 0, 1, 2, 3 }, { 1, 0, 3, 2 }, { 2, 3, 1, 0 }, { 3, 2, 0, 1 } };
static const u8 TR_TO[8][4] = { { 0, 3, 2, 1 }, { 4, 5, 7, 6 }, { 1, 2, 3, 0 }, { 7, 6, 4, 5 },
                                { 2, 1, 0, 3 }, { 6, 7, 5, 4 }, { 3, 0, 1, 2 }, { 5, 4, 6, 7 } };

static const signed char C16[16][2] = { {3,-3},{-1,1},{-3,3},{1,-1},{3,1},{-1,-3},{-3,-1},{1,3},
    {-1,3},{3,-1},{1,-3},{-3,1},{-3,-3},{1,1},{3,3},{-1,-1} };
static const signed char C32[32][2] = { {-4,1},{0,-3},{0,1},{4,1},{4,-1},{0,3},{0,-1},{-4,-1},
    {-2,3},{-2,-1},{2,3},{2,-1},{2,-3},{2,1},{-2,-3},{-2,1},{-3,-2},{1,-2},{-3,2},{1,2},{3,2},
    {-1,2},{3,-2},{-1,-2},{1,4},{-3,0},{1,0},{1,-4},{-1,-4},{3,0},{-1,0},{-1,4} };
static const signed char C64[64][2] = { {7,1},{3,5},{7,-7},{-5,5},{3,-3},{-1,1},{-1,-7},{-5,-3},
    {-7,-1},{-3,-5},{-7,7},{5,-5},{-3,3},{1,-1},{1,7},{5,3},{-1,5},{-5,1},{7,5},{-5,-7},{3,1},
    {-1,-3},{7,-3},{3,-7},{1,-5},{5,-1},{-7,-5},{5,7},{-3,-1},{1,3},{-7,3},{-3,7},{-5,-1},{-1,-5},
    {-5,7},{7,-5},{-1,3},{3,-1},{3,7},{7,3},{5,1},{1,5},{5,-7},{-7,5},{1,-3},{-3,1},{-3,-7},
    {-7,-3},{1,-7},{5,-3},{-7,-7},{5,5},{-3,-3},{1,1},{-7,1},{-3,5},{-1,7},{-5,3},{7,7},{-5,-5},
    {3,3},{-1,-1},{7,-1},{3,-5} };
static const signed char C128[128][2] = { {-8,-3},{8,-3},{4,-3},{4,-7},{-4,-3},{-4,-7},{0,-3},
    {0,-7},{-8,1},{8,1},{4,1},{4,5},{-4,1},{-4,5},{0,1},{0,5},{8,3},{-8,3},{-4,3},{-4,7},{4,3},
    {4,7},{0,3},{0,7},{8,-1},{-8,-1},{-4,-1},{-4,-5},{4,-1},{4,-5},{0,-1},{0,-5},{2,-9},{2,7},
    {2,3},{6,3},{2,-5},{6,-5},{2,-1},{6,-1},{-2,-9},{-2,7},{-2,3},{-6,3},{-2,-5},{-6,-5},{-2,-1},
    {-6,-1},{-2,9},{-2,-7},{-2,-3},{-6,-3},{-2,5},{-6,5},{-2,1},{-6,1},{2,9},{2,-7},{2,-3},
    {6,-3},{2,5},{6,5},{2,1},{6,1},{9,2},{-7,2},{-3,2},{-3,6},{5,2},{5,6},{1,2},{1,6},{9,-2},
    {-7,-2},{-3,-2},{-3,-6},{5,-2},{5,-6},{1,-2},{1,-6},{-9,-2},{7,-2},{3,-2},{3,-6},{-5,-2},
    {-5,-6},{-1,-2},{-1,-6},{-9,2},{7,2},{3,2},{3,6},{-5,2},{-5,6},{-1,2},{-1,6},{-3,8},{-3,-8},
    {-3,-4},{-7,-4},{-3,4},{-7,4},{-3,0},{-7,0},{1,8},{1,-8},{1,-4},{5,-4},{1,4},{5,4},{1,0},
    {5,0},{3,-8},{3,8},{3,4},{7,4},{3,-4},{7,-4},{3,0},{7,0},{-1,-8},{-1,8},{-1,4},{-5,4},{-1,-4},
    {-5,-4},{-1,0},{-5,0} };

/* the spacing keys (SPACING's) */
enum { K4800, K7200, K9600, K12000, K14400, KNR, KTCM };

typedef struct { const sm_pt *pts; int bits, n; } coded_t;

/* V32bisViterbi */
typedef struct {
    const sm_pt *pts; int u, bits_out;
    double metrics[8];
    u8 hfrom[VIT_DEPTH + 1][8]; u16 hbits[VIT_DEPTH + 1][8];
    int hhead, hlen, previous;
    const sm_pt *tentative;
} v32_vit;

enum { ST_TONE, ST_PREFACE, ST_STARTUP };
enum { G_NONE, G_PREFACE, G_R1, G_R2 };
enum { W_R1, W_R2, W_R3, W_R4, W_R5 };
enum { SU_RATE, SU_E, SU_TO_DATA, SU_CEASE };
enum { EC_BEFORE, EC_TRAINING, EC_HELD };
enum { TM_4800, TM_NR, TM_CODED };

typedef struct { int kind; i32 gap; int gate, rate, pre_s; } step_t;
typedef struct { i32 start, trn_start, search_from, trn_end, end; } span_t;

typedef struct {
    sm_proto base;
    int bis, call, ready;
    int tx_tap, rx_tap;
    double su_gain, state_r, tx_gain;
    double spacing[7];
    /* constellations, scaled to the data's energy */
    sm_pt c16[16], c32[32], c64[64], c128[128], c32raw[32], pts4800[4], ptsnr[16];
    coded_t coded[4];                 /* 7200, 9600, 12000, 14400 */
    coded_t tcm9600;                  /* V.32's trellis 9600: Figure 2's own scale */
    /* rates */
    int all_rates, rates, rates_cfg, rn_rates, have_rn_rates;
    int peer_rates; int have_peer_rates;
    i32 peer_rate, rate;              /* rate: V.32's _dataRate, V.32bis's _rate */
    int trellis, peer_trellis, data_tcm;
    int v32c, v32c_tcm;               /* V.32bis: the peer is a V.32 */
    i32 tx_hold, renegotiations;
    /* transmit */
    sm_bq txq;
    u32 scr;
    int tx_active, tx_tone;
    i32 clock_tx, clock_rx, idle;
    step_t conn[4]; int nconn;
    sm_pt syms[TXR]; i32 sym_total;
    i32 tx_n, tx_end;
    int tx_cont;
    int tx_frame_on, tx_frame_byte, tx_frame_pos, tx_byte, have_tx_byte;
    int su_active, su_end; i32 data_syms;
    int tx_prev_y, tx_rot, tx_quad, tx_mode; const coded_t *tx_coded;
    int conv_a, conv_b, conv_c;
    /* the conditioning head, generated as it goes */
    int cond_tagged, head_first; i32 head_k, head_len, head_pre, trn_len, ec_trn_symbols;
    /* _su */
    int have_su, su_which, su_stage, su_reps, su_last_rot, su_enc, su_rn;
    u8 su_pend[RN_PRE]; int su_npend, su_pos;
    /* echo canceller */
    sm_echo ec; int ec_on, ec_state;
    span_t span[2]; int cur_span;
    /* preface */
    v32_preface pre; int pre_active, rx_gated;
    /* receive */
    double rx_level; int rx_on; i32 rx_low;
    double drop_val; int have_drop_val; i32 drop_run, dropouts;
    double *rxs, *rxi, *rxq; i32 rx_base, rx_len, rx_cap;
    i32 drops[NDROPS][2]; int ndrops;
    int acq, rx_data;
    double bpos; i32 sym_idx;
    u32 des;
    double gr, gi, g2;
    int rx_prev_y, rx_rot, rx_quad, rx_mode; const coded_t *rx_coded;
    u8 outbits[8]; int nout;
    int ustate, uarmed, umarks, ubit, ubyte;
    int have_sref; double sr_base; i32 sr_idx; double refs[4][2];
    i32 hunt_from;
    v32_ddec su_dec; v32_framer su_framer; int run_kind; i32 run_len; int run_last;
    int have_tprev; double tprev[2], tpow, dphi, tdrift;
    sm_symeq eq;
    double su_resid, su_mid, su_old; int have_su_resid, have_su_mid, have_su_old;
    int saw_peer_s, saw_r1, saw_r2, saw_r3, saw_peer_e, rx_stage3;
    int line_frozen, have_line_err, have_line_was; double line_err, line_was;
    i32 false_e;
    int have_vit; v32_vit vit;
    int rx_open; i32 rx_data_syms;
    double resid, last_d; i32 unsat;
    int have_rtw; v32_rtwatch rtw;
    i32 retrains, retrain_at, retrain_since, r1_at, rate_at, data_at;
    /* V.32bis renegotiation */
    int rn, rn_heard, rn_tx, rn_rx_done; i32 rn_at;
    int have_rn_peer;
    int rn_rx; v32_ddec rn_dec; v32_framer rn_framer;
    sm_resync *rs;
    const sm_bitlink *link;
} v32p;

static double rrc_at(double t)
{
    double b = ROLLOFF, pt;
    if (fabs(t) < 1e-8) return 1 - b + 4 * b / SM_PI;
    if (fabs(fabs(4 * b * t) - 1) < 1e-6)
        return (b / SQRT2) * ((1 + 2 / SM_PI) * sin(SM_PI / (4 * b)) + (1 - 2 / SM_PI) * cos(SM_PI / (4 * b)));
    pt = SM_PI * t;
    return (sin(pt * (1 - b)) + 4 * b * t * cos(pt * (1 + b))) / (pt * (1 - (4 * b * t) * (4 * b * t)));
}

static double rrc_g = 0;
static double rrc(double t)
{
    if (rrc_g == 0) {
        double s = 0, v;
        int k;
        for (k = -SPAN * 4; k <= SPAN * 4; k++) { v = rrc_at(k / 4.0); s += v * v; }
        rrc_g = 1 / sqrt(s / 4);
    }
    return rrc_at(t) * rrc_g;
}

static double closest(const sm_pt *p, int n)
{
    double d = HUGE_VAL;
    int a, b;
    for (a = 0; a < n; a++) for (b = 0; b < n; b++)
        if (a != b) d = SM_MIN(d, sm_hypot(p[a].i - p[b].i, p[a].q - p[b].q));
    return d;
}

static void scaled(sm_pt *out, const signed char (*fig)[2], int n)
{
    double e = 0, g;
    int k;
    for (k = 0; k < n; k++) e += fig[k][0] * fig[k][0] + fig[k][1] * fig[k][1];
    g = sqrt(41 / (e / n));
    for (k = 0; k < n; k++) { out[k].i = fig[k][0] * g; out[k].q = fig[k][1] * g; }
}

/* ---- the trellis (BinModem's) ---------------------------------------------- */
static int conv_encode(v32p *p, int y1, int y2)
{
    int y0 = p->conv_c, w = p->conv_b ^ y2;
    int na = p->conv_c, nb = p->conv_a ^ y1 ^ y2 ^ (p->conv_c & w), nc = w ^ (y1 & p->conv_c);
    p->conv_a = na; p->conv_b = nb; p->conv_c = nc;
    return y0;
}

static int inv1(int yp, int y)
{
    int din;
    for (din = 0; din < 4; din++) if (TAB1[din][yp] == y) return din;
    return 0;
}

static void vit_init(v32_vit *v, int prev, const coded_t *t)
{
    memset(v, 0, sizeof *v);
    v->pts = t->pts; v->u = t->bits - 2; v->bits_out = t->bits;
    v->previous = prev;
}

/* returns the bits released (0 while the path is young) */
static int vit_push(v32_vit *v, double x, double y, int *out)
{
    int U = v->u, M = 1 << U, k, u, f, yy, best_state = 0, st, h, n = 0, b, held, ynew, din, slot;
    double cost[8], next[8], floorv = HUGE_VAL;
    u8 pick[8], from[8];
    u16 bits[8];
    for (k = 0; k < 8; k++) {
        double best = HUGE_VAL;
        int q = 0;
        for (u = 0; u < M; u++) {
            const sm_pt *pp = &v->pts[(k << U) | u];
            double d = (x - pp->i) * (x - pp->i) + (y - pp->q) * (y - pp->q);
            if (d < best) { best = d; q = u; }
        }
        cost[k] = best; pick[k] = (u8)q;
    }
    for (k = 0; k < 8; k++) { next[k] = HUGE_VAL; from[k] = 0; bits[k] = 0; }
    for (f = 0; f < 8; f++) {
        double m = v->metrics[f];
        for (yy = 0; yy < 4; yy++) {
            int to = TR_TO[f][yy], kk = ((f & 1) << 2) | yy;
            double val = m + cost[kk];
            if (val < next[to]) { next[to] = val; from[to] = (u8)f; bits[to] = (u16)((yy << U) | pick[kk]); }
        }
    }
    for (k = 0; k < 8; k++) if (next[k] < floorv) { floorv = next[k]; best_state = k; }
    for (k = 0; k < 8; k++) v->metrics[k] = next[k] - floorv;
    slot = (v->hhead + v->hlen) % (VIT_DEPTH + 1);
    memcpy(v->hfrom[slot], from, 8); memcpy(v->hbits[slot], bits, sizeof bits);
    v->hlen++;
    v->tentative = &v->pts[((from[best_state] & 1) << v->bits_out) | bits[best_state]];
    if (v->hlen <= VIT_DEPTH) return 0;
    st = best_state;
    for (h = v->hlen - 1; h > 0; h--) st = v->hfrom[(v->hhead + h) % (VIT_DEPTH + 1)][st];
    held = v->hbits[v->hhead][st];
    v->hhead = (v->hhead + 1) % (VIT_DEPTH + 1); v->hlen--;
    ynew = (held >> U) & 3;
    din = inv1(v->previous, ynew);
    v->previous = ynew;
    out[n++] = (din >> 1) & 1; out[n++] = din & 1;
    for (b = U - 1; b >= 0; b--) out[n++] = (held >> b) & 1;
    return n;
}

/* ---- the 9600 non-redundant map (V32.js) ------------------------------------ */
static void data_point(int rot, int q3, int q4, double *i, double *q)
{
    int bi = BASE_I[(q3 << 1) | q4], bq = BASE_Q[(q3 << 1) | q4];
    switch (rot & 3) {
    case 0: *i = bi; *q = bq; break;
    case 1: *i = -bq; *q = bi; break;
    case 2: *i = -bi; *q = -bq; break;
    default: *i = bq; *q = -bi; break;
    }
}

static void data_bits(double i, double q, int *rot, int *q3, int *q4)
{
    double bi, bq;
    int r = (i > 0 && q > 0) ? 0 : (i < 0 && q > 0) ? 1 : (i < 0 && q < 0) ? 2 : 3;
    switch (r) {
    case 0: bi = i; bq = q; break;
    case 1: bi = q; bq = -i; break;
    case 2: bi = -i; bq = -q; break;
    default: bi = -q; bq = i; break;
    }
    *rot = r; *q3 = fabs(bq) == 3 ? 1 : 0; *q4 = fabs(bi) == 3 ? 1 : 0;
}

static double level4(double v) { return v >= 2 ? 3 : v >= 0 ? 1 : v >= -2 ? -1 : -3; }

/* ---- rates ------------------------------------------------------------------ */
static int rate_key(i32 r)
{
    return r == 4800 ? K4800 : r == 7200 ? K7200 : r == 9600 ? K9600 : r == 12000 ? K12000 : K14400;
}

static int key_of(const v32p *p, i32 r)
{
    switch (r) {
    case 4800: return K4800;
    case 7200: return K7200;
    case 9600:
        if (p->bis) return p->v32c && !p->v32c_tcm ? KNR : K9600;
        return K9600;
    case 12000: return K12000;
    default: return K14400;
    }
}

static int line_room(const v32p *p, i32 r)
{
    int key;
    if (r == 4800 || !p->have_line_err) return 1;
    if (p->have_line_was && p->line_was > TREND_FALL * p->line_err) return 1;
    if (p->bis) key = key_of(p, r);
    else key = r == 9600 && p->trellis && p->peer_trellis ? KTCM : K9600;
    return p->line_err < TRN_MARGIN * UNSAT_GAP * p->spacing[key];
}

static int peer_set(const v32p *p) { return p->have_peer_rates ? p->peer_rates : 0; }

/* V.32's _rate() and V.32bis's _selectedRate() */
static i32 selected_rate(const v32p *p)
{
    int base = p->bis && p->have_rn_rates ? p->rn_rates : p->rates, common = 0, k;
    for (k = 0; k < 6; k++) {
        int bit = 1 << k;
        if ((base & bit) && (peer_set(p) & bit) && line_room(p, v32_rate_bps(bit))) common |= bit;
    }
    return v32_rate_bps(v32_rate_top(common ? common : p->rates));
}

static int tcm_now(const v32p *p) { return selected_rate(p) == 9600 && p->trellis && p->peer_trellis; }

static void v32_word(const v32p *p, int set, int e_seq, u8 *bits)
{
    v32_codec_build(&V32_RATES, set, e_seq, bits);
    if (p->v32c_tcm && (set & V32R_9600)) bits[8] = 1;
}

static void rate_word(v32p *p, int which, u8 *bits)
{
    int rates = p->rates, k;
    if (p->bis && (which == W_R4 || which == W_R5)) { v32_codec_build(&V32BIS_RATES, p->rn_rates, 0, bits); return; }
    if (which != W_R1) {
        rates &= peer_set(p);
        if (!rates && LOG_ON(3)) sm_log(3, "V32", "peer offered rates this modem does not run");
        p->line_frozen = 1;
        for (k = 0; k < 6; k++) if ((rates & (1 << k)) && !line_room(p, v32_rate_bps(1 << k))) rates &= ~(1 << k);
    }
    if (which == W_R3) rates = v32_rate_top(rates);
    if (p->bis) {
        if (which != W_R1 && p->v32c) { v32_word(p, rates & (V32R_4800 | V32R_9600), 0, bits); return; }
        v32_codec_build(&V32BIS_RATES, rates, 0, bits);
        return;
    }
    v32_codec_build(&V32_RATES, rates, 0, bits);
    if (p->trellis && (rates & V32R_9600) && (which == W_R1 || p->peer_trellis)) bits[TRELLIS_BIT] = 1;
}

static void e_word(v32p *p, u8 *bits)
{
    i32 r = selected_rate(p);
    if (p->bis) {
        if (p->v32c && r <= 9600) v32_word(p, v32_rate_bit(r), 1, bits);
        else v32_codec_build(&V32BIS_RATES, v32_rate_bit(r), 1, bits);
        return;
    }
    v32_codec_build(&V32_RATES, v32_rate_bit(r), 1, bits);
    if (tcm_now(p)) bits[TRELLIS_BIT] = 1;
}

/* ---- transmit --------------------------------------------------------------- */
static int scramble(v32p *p, int bit)
{
    int out = (bit ^ (int)(p->scr >> p->tx_tap) ^ (int)(p->scr >> 22)) & 1;
    p->scr = ((p->scr << 1) | (u32)out) & 0x7fffffUL;
    return out;
}

static int descramble(v32p *p, int bit)
{
    int ob = (bit ^ (int)(p->des >> p->rx_tap) ^ (int)(p->des >> 22)) & 1;
    p->des = ((p->des << 1) | (u32)(bit & 1)) & 0x7fffffUL;
    return ob;
}

static void reset_tx_burst(v32p *p)
{
    p->sym_total = 0; p->tx_tone = 0; p->tx_n = 0; p->tx_prev_y = 0;
    p->conv_a = p->conv_b = p->conv_c = 0;
    p->tx_frame_on = 0; p->tx_frame_pos = 0; p->tx_end = -1; p->tx_cont = 0;
    p->su_active = 0; p->su_end = -1; p->data_syms = 0;
    p->head_k = p->head_len = 0;
}

static void build_script(v32p *p, int retrain)
{
    int n = 0;
    if (!p->call) {
        if (!retrain) { p->conn[n].kind = ST_TONE; p->conn[n].gap = ANS_INITIAL_SILENCE; p->conn[n].gate = G_NONE; n++; }
        p->conn[n].kind = ST_PREFACE; p->conn[n].gap = ANS_SILENCE; p->conn[n].gate = G_NONE; n++;
        p->conn[n].kind = ST_STARTUP; p->conn[n].gap = PREFACE_GAP; p->conn[n].gate = G_NONE; p->conn[n].rate = W_R1; p->conn[n].pre_s = 0; n++;
        p->conn[n].kind = ST_STARTUP; p->conn[n].gap = 0; p->conn[n].gate = G_R2; p->conn[n].rate = W_R3; p->conn[n].pre_s = 0; n++;
    } else {
        p->conn[n].kind = ST_PREFACE; p->conn[n].gap = 0; p->conn[n].gate = G_PREFACE; n++;
        p->conn[n].kind = ST_STARTUP; p->conn[n].gap = 0; p->conn[n].gate = G_R1; p->conn[n].rate = W_R2; p->conn[n].pre_s = 1; n++;
    }
    p->nconn = n;
    if (retrain) p->conn[0].gap = 0;
}

static i32 trn_len_first(void) { return V32_TRN_MAX; }

static void build_conditioning(v32p *p, int which, i32 pre_s)
{
    int first = !p->cond_tagged;
    p->cond_tagged = 1;
    if (first) {
        sm_echo_set_reach(&p->ec, (p->call ? p->pre.nt : p->pre.mt) * SPS);
        p->ec_trn_symbols = trn_len_first();
    }
    p->head_first = first;
    p->head_pre = pre_s > 0 ? pre_s + (pre_s & 1) : 0;
    p->trn_len = p->retrains ? V32_TRN_MIN : trn_len_first();
    p->head_len = p->head_pre + V32_S_SYMBOLS + V32_SBAR_SYMBOLS + p->trn_len;
    p->head_k = 0;
    p->have_su = 1;
    p->su_which = which; p->su_stage = SU_RATE; p->su_reps = 0; p->su_npend = 0; p->su_pos = 0;
    p->su_last_rot = ROT_A; p->su_enc = ROT_A; p->su_rn = 0;
}

/* the conditioning's next state: S (A B ...), S-bar (C D ...), then TRN */
static int head_next(v32p *p)
{
    i32 k = p->head_k++, s_end = p->head_pre + V32_S_SYMBOLS, sb_end = s_end + V32_SBAR_SYMBOLS;
    int rot, b1, b2;
    if (k < p->head_pre) return (k % 2) ? ROT_B : ROT_A;
    if (k < s_end) return ((k - p->head_pre) % 2) ? ROT_B : ROT_A;
    if (k < sb_end) return ((k - s_end) % 2) ? ROT_D : ROT_C;
    if (k == sb_end) p->scr = 0;            /* §5.2.3 */
    b1 = scramble(p, 1); b2 = scramble(p, 1);
    rot = v32_trn_rotation(k - sb_end, b1, b2);
    if (p->head_k == p->head_len) { p->su_last_rot = rot; p->su_enc = rot; }
    return rot;
}

static int head_tag(const v32p *p, i32 k)
{
    i32 s_end;
    if (!p->head_first || k < 0 || k >= p->head_len || k >= p->sym_total) return 0;
    s_end = p->head_pre + V32_S_SYMBOLS + V32_SBAR_SYMBOLS;
    return k < s_end ? 1 : 3;
}

static int su_gate_open(const v32p *p)
{
    switch (p->su_which) {
    case W_R1: return p->saw_peer_s || p->saw_r2;
    case W_R2: return p->saw_r3;
    case W_R4: return p->rn && p->have_rn_peer;
    case W_R5: return 1;
    default: return p->saw_peer_e;
    }
}

static void su_sequence(v32p *p, const u8 *bits)
{
    int k;
    p->su_npend = 0; p->su_pos = 0;
    for (k = 0; k < 16; k += 2) {
        int q1 = scramble(p, bits[k]), q2 = scramble(p, bits[k + 1]);
        p->su_enc = (p->su_enc + V32_PHASE_CHANGE[((q1 & 1) << 1) | (q2 & 1)]) & 3;
        p->su_pend[p->su_npend++] = (u8)p->su_enc;
    }
}

static int su_advance(v32p *p)
{
    u8 bits[16];
    switch (p->su_stage) {
    case SU_RATE:
        if (p->su_reps >= (p->su_rn ? RN_SEQS : RATE_MIN_REPEATS) && su_gate_open(p)) {
            p->su_stage = p->su_which == W_R1 ? SU_CEASE : SU_E;
            return 1;
        }
        p->su_reps++;
        rate_word(p, p->su_which, bits);
        su_sequence(p, bits);
        return 1;
    case SU_E:
        e_word(p, bits);
        su_sequence(p, bits);
        p->su_stage = SU_TO_DATA;
        return 1;
    case SU_TO_DATA:
        p->su_end = SU_TO_DATA;
        return 0;
    default:
        p->su_end = SU_CEASE;
        return 0;
    }
}

/* the start-up tail's next state, -1 once it ends */
static int su_next(v32p *p)
{
    for (;;) {
        if (p->su_pos < p->su_npend) { p->su_last_rot = p->su_pend[p->su_pos++]; return p->su_last_rot; }
        if (!su_advance(p)) return -1;
    }
}

static void push_sym(v32p *p, double i, double q)
{
    p->syms[p->sym_total % TXR].i = i;
    p->syms[p->sym_total % TXR].q = q;
    p->sym_total++;
}

static void push_rot(v32p *p, int rot)
{
    push_sym(p, V32_ROT_I[rot] * p->su_gain, V32_ROT_Q[rot] * p->su_gain);
}

static void start_burst(v32p *p, const step_t *st)
{
    reset_tx_burst(p);
    if (st->kind == ST_TONE) {
        p->scr = 0; p->tx_tone = 1; p->tx_end = ANS_TONE_SAMPLES; p->tx_active = 1; p->idle = 0;
        return;
    }
    if (st->kind == ST_PREFACE) {
        v32_preface_begin(&p->pre, p->clock_tx);
        p->tx_cont = 1; p->pre_active = 1; p->tx_active = 1; p->idle = 0;
        return;
    }
    build_conditioning(p, st->rate, st->pre_s ? p->pre.nt : 0);
    p->tx_cont = 1; p->su_active = 1; p->tx_active = 1; p->idle = 0;
}

static int gate_open(const v32p *p, int gate)
{
    if (gate == G_PREFACE) return p->pre.wants_tx;
    if (gate == G_R1) return p->saw_r1;
    if (gate == G_R2) return p->saw_r2;
    return 1;
}

static void maybe_start_burst(v32p *p)
{
    step_t st;
    if (!p->nconn) return;
    st = p->conn[0];
    if (p->idle < st.gap) return;
    if (st.gate != G_NONE && !gate_open(p, st.gate) && p->idle < GATE_TIMEOUT) return;
    memmove(p->conn, p->conn + 1, sizeof(step_t) * (size_t)(p->nconn - 1));
    p->nconn--;
    start_burst(p, &st);
}

static void enter_tx_data(v32p *p)
{
    int lr = p->su_last_rot;
    p->tx_rot = lr;
    p->conv_a = p->conv_b = p->conv_c = 0;
    p->tx_quad = QUAD_OF_ROT[lr];
    if (p->bis) {
        p->tx_prev_y = V32_Y_OF_ROT[lr];
        p->rate = selected_rate(p);
        if (key_of(p, p->rate) == KNR) { p->tx_mode = TM_NR; p->tx_coded = 0; }
        else if (p->rate == 4800) { p->tx_mode = TM_4800; p->tx_coded = 0; }
        else { p->tx_mode = TM_CODED; p->tx_coded = &p->coded[p->rate == 7200 ? 0 : p->rate == 9600 ? 1 : p->rate == 12000 ? 2 : 3]; }
    } else {
        p->tx_prev_y = V32_Y_OF_ROT[lr];
        if (selected_rate(p) == 4800) p->tx_mode = TM_4800;
        else if (tcm_now(p)) { p->tx_mode = TM_CODED; p->tx_coded = &p->tcm9600; }
        else p->tx_mode = TM_NR;
    }
    p->data_syms = 0;
}

static int tx_bit(v32p *p)
{
    if (p->tx_frame_on) {
        int pos = p->tx_frame_pos++, b = pos == 0 ? 0 : pos <= 8 ? (p->tx_frame_byte >> (pos - 1)) & 1 : 1;
        if (p->tx_frame_pos >= 10) p->tx_frame_on = 0;
        return scramble(p, b);
    }
    if (p->link) {
        int b = p->rx_open && p->data_syms >= p->tx_hold ? p->link->next_bit(p->link->ctx) : 1;
        return scramble(p, b);
    }
    if (p->rx_open && p->data_syms >= p->tx_hold && p->txq.len) {
        int by = sm_bq_shift(&p->txq);
        p->tx_byte = by; p->have_tx_byte = 1;
        p->tx_frame_on = 1; p->tx_frame_byte = by; p->tx_frame_pos = 1;
        return scramble(p, 0);
    }
    return scramble(p, 1);
}

static void data_symbol(v32p *p)
{
    int q1 = tx_bit(p), q2 = tx_bit(p), din = (q1 << 1) | q2;
    double i, q;
    if (p->tx_mode == TM_NR) {
        int q3, q4;
        p->tx_quad = (p->tx_quad + V32_PHASE_CHANGE[din]) & 3;
        q3 = tx_bit(p); q4 = tx_bit(p);
        data_point(p->tx_quad, q3, q4, &i, &q);
        push_sym(p, i * p->su_gain, q * p->su_gain);
        return;
    }
    if (p->tx_mode == TM_4800) {
        p->tx_rot = (p->tx_rot + V32_PHASE_CHANGE[din]) & 3;
        push_rot(p, p->tx_rot);
        return;
    }
    {
        const coded_t *t = p->tx_coded;
        int y1, y2, y0, idx, b;
        p->tx_prev_y = TAB1[din][p->tx_prev_y];
        y1 = (p->tx_prev_y >> 1) & 1; y2 = p->tx_prev_y & 1;
        y0 = conv_encode(p, y1, y2);
        idx = (y0 << 2) | (y1 << 1) | y2;
        for (b = 2; b < t->bits; b++) idx = (idx << 1) | tx_bit(p);
        push_sym(p, t->pts[idx].i, t->pts[idx].q);
    }
}

static void rn_done(v32p *p);

static void ensure_symbols(v32p *p, i32 k)
{
    if (!p->tx_cont) return;
    while (p->sym_total <= k) {
        if (p->pre_active) {
            i32 at = p->sym_total;
            int rot = v32_preface_rot(&p->pre, at);
            if (rot >= 0) { push_rot(p, rot); continue; }
            p->pre_active = 0; p->tx_cont = 0;
            p->tx_end = (i32)ceil((at + SPAN / 2) * SPS);
            return;
        }
        if (p->su_active) {
            int rot = p->head_k < p->head_len ? head_next(p) : su_next(p);
            if (rot >= 0) { push_rot(p, rot); continue; }
            p->su_active = 0;
            if (p->su_end == SU_CEASE) {
                p->tx_cont = 0;
                p->tx_end = (i32)ceil((p->sym_total + SPAN / 2) * SPS);
                return;
            }
            enter_tx_data(p);
            if (p->bis) rn_done(p);
        }
        data_symbol(p);
        p->data_syms++;
    }
}

static void ec_tag(v32p *p, i32 n, double st)
{
    span_t *e = &p->span[p->cur_span];
    int tag;
    if (e->end >= 0) return;
    tag = head_tag(p, (i32)JSROUND(st));
    if (tag && e->start < 0) e->start = n;
    if (tag >= 2 && e->trn_start < 0) e->trn_start = n;
    if (tag == 3 && e->search_from < 0) {
        double room = floor(p->ec_trn_symbols * SPS) - ECH_FIND - ECH_SETTLE;
        e->search_from = n + (i32)SM_MAX(0, SM_MIN(p->ec.max_lag, room));
    }
    if (!tag && e->start >= 0) { e->end = n; if (e->trn_end < 0) e->trn_end = n; }
    else if (tag < 2 && e->trn_start >= 0 && e->trn_end < 0) e->trn_end = n;
}

static i32 gen_tone(v32p *p, float *out, i32 c, i32 count)
{
    for (; c < count; c++) {
        i32 n = p->tx_n++;
        if (p->tx_end >= 0 && n >= p->tx_end) { p->tx_active = 0; reset_tx_burst(p); return c; }
        p->clock_tx++;
        out[c] = (float)(sin(2 * SM_PI * ANS_TONE_FREQ * n / SR) * TONE_AMP);
    }
    return c;
}

static i32 gen_qam(v32p *p, float *out, i32 c, i32 count)
{
    for (; c < count; c++) {
        i32 n = p->tx_n++, klo, khi, k, lo;
        double st, ai = 0, aq = 0, ph;
        if (!p->tx_cont && p->tx_end >= 0 && n >= p->tx_end) { p->tx_active = 0; reset_tx_burst(p); return c; }
        p->clock_tx++;
        st = n / SPS;
        klo = (i32)SM_MAX(0, ceil(st - SPAN / 2)); khi = (i32)floor(st + SPAN / 2);
        ensure_symbols(p, khi);
        lo = SM_MAX(klo, p->sym_total - TXR);
        for (k = lo; k <= khi; k++) {
            const sm_pt *s;
            double r;
            if (k >= p->sym_total) break;
            s = &p->syms[k % TXR];
            r = rrc(st - k); ai += s->i * r; aq += s->q * r;
        }
        ph = 2 * SM_PI * FC * n / SR;
        out[c] = (float)((ai * cos(ph) - aq * sin(ph)) * p->tx_gain);
        ec_tag(p, p->clock_tx - 1, st);
    }
    return c;
}

static void v32_generate(sm_proto *b, float *out, i32 count)
{
    v32p *p = (v32p *)b;
    i32 n0 = p->clock_tx, c = 0, k;
    memset(out, 0, sizeof(float) * (size_t)count);
    while (c < count) {
        if (!p->tx_active) {
            maybe_start_burst(p);
            if (!p->tx_active) { p->idle++; p->clock_tx++; c++; continue; }
        }
        c = p->tx_tone ? gen_tone(p, out, c, count) : gen_qam(p, out, c, count);
    }
    if (p->ec_on) for (k = 0; k < count; k++) sm_echo_sent(&p->ec, n0 + k, out[k]);
}

/* ---- receive ---------------------------------------------------------------- */
static void reset_rx(v32p *p)
{
    p->rx_base = 0; p->rx_len = 0;
    p->ndrops = 0;
    p->acq = 0;
    p->bpos = 0; p->sym_idx = 0;
    p->des = 0;
    p->gr = 1; p->gi = 0; p->g2 = 1;
    if (p->bis) sm_resync_reset(p->rs);
    p->rx_prev_y = 0;
    p->nout = 0;
    p->ustate = 0; p->uarmed = 0; p->umarks = 0; p->ubit = 0; p->ubyte = 0;
    p->rx_data = p->saw_peer_e;
    p->have_sref = 0;
    p->hunt_from = (i32)ceil(SPAN / 2 * SPS);
    p->su_dec.prev = -1;
    v32_framer_init(&p->su_framer, p->bis ? &V32BIS_RATES : &V32_RATES);
    p->run_kind = -1; p->run_len = 0; p->run_last = -1;
    p->have_tprev = 0; p->tpow = 0; p->dphi = 0; p->tdrift = 0;
}

#define RXAT(a, n) ((a)[(n) - p->rx_base])

static void rx_push(v32p *p, double s, double i, double q)
{
    if (p->rx_len == p->rx_cap) {
        i32 cap = p->rx_cap ? p->rx_cap * 2 : 1024;
        if ((unsigned long)cap * sizeof(double) > SM_MAX_ALLOC) cap = (i32)(SM_MAX_ALLOC / sizeof(double));
        if (cap <= p->rx_len) {
            /* a 16-bit build at its segment: let the oldest half go */
            i32 cut = p->rx_len / 2;
            memmove(p->rxs, p->rxs + cut, sizeof(double) * (size_t)(p->rx_len - cut));
            memmove(p->rxi, p->rxi + cut, sizeof(double) * (size_t)(p->rx_len - cut));
            memmove(p->rxq, p->rxq + cut, sizeof(double) * (size_t)(p->rx_len - cut));
            p->rx_len -= cut; p->rx_base += cut;
        } else {
            p->rxs = (double *)sm_realloc(p->rxs, sizeof(double) * (size_t)cap);
            p->rxi = (double *)sm_realloc(p->rxi, sizeof(double) * (size_t)cap);
            p->rxq = (double *)sm_realloc(p->rxq, sizeof(double) * (size_t)cap);
            p->rx_cap = cap;
        }
    }
    p->rxs[p->rx_len] = s; p->rxi[p->rx_len] = i; p->rxq[p->rx_len] = q;
    p->rx_len++;
}

static void rx_drop(v32p *p, i32 drop)
{
    if (drop <= 0) return;
    if (drop > p->rx_len) drop = p->rx_len;
    memmove(p->rxs, p->rxs + drop, sizeof(double) * (size_t)(p->rx_len - drop));
    memmove(p->rxi, p->rxi + drop, sizeof(double) * (size_t)(p->rx_len - drop));
    memmove(p->rxq, p->rxq + drop, sizeof(double) * (size_t)(p->rx_len - drop));
    p->rx_len -= drop; p->rx_base += drop;
}

static void sym_at(const v32p *p, double pos, double *out)
{
    i32 end = p->rx_base + p->rx_len - 1, n, nlo, nhi;
    double ai = 0, aq = 0, lo = ceil(pos - SPAN / 2 * SPS), hi = floor(pos + SPAN / 2 * SPS);
    nlo = lo < p->rx_base ? p->rx_base : (i32)lo;
    nhi = hi > end ? end : (i32)hi;
    for (n = nlo; n <= nhi; n++) {
        double r = rrc((n - pos) / SPS);
        ai += RXAT(p->rxi, n) * r; aq += RXAT(p->rxq, n) * r;
    }
    out[0] = ai; out[1] = aq;
}

static void rs_sym(void *ctx, double pos, double *out) { sym_at((const v32p *)ctx, pos, out); }
static i32 rs_now(void *ctx) { return ((const v32p *)ctx)->sym_idx; }

typedef struct { const v32p *p; double pos; } eqctx;
static void eq_get(void *ctx, int m, int half, double *out)
{
    const eqctx *e = (const eqctx *)ctx;
    sym_at(e->p, e->pos + (m + (half ? 0.5 : 0)) * SPS, out);
}

static const double *eq_run(v32p *p, double pos)
{
    eqctx e;
    e.p = p; e.pos = pos;
    return sm_symeq_run(&p->eq, eq_get, &e);
}

static double timing(v32p *p, double pos, const double *s)
{
    int had = p->have_tprev;
    double prev0 = p->tprev[0], prev1 = p->tprev[1], pw, m[2], e, en, d;
    p->tprev[0] = s[0]; p->tprev[1] = s[1]; p->have_tprev = 1;
    pw = s[0] * s[0] + s[1] * s[1];
    p->tpow += (p->tpow != 0 ? 0.02 : 1) * (pw - p->tpow);
    if (!had || p->tpow < 1e-12) return 0;
    sym_at(p, pos - SPS / 2, m);
    e = (s[0] - prev0) * m[0] + (s[1] - prev1) * m[1];
    en = e / p->tpow;
    p->tdrift -= TRK_TFREQ * en;
    d = -TRK_TIMING * en + p->tdrift;
    if (d > 0.1) d = 0.1; else if (d < -0.1) d = -0.1;
    return d;
}

static int in_drop(v32p *p, double pos)
{
    double w = (SPAN / 2 + EQ_L + 1) * SPS;
    int k;
    while (p->ndrops && p->drops[0][1] < p->rx_base) {
        memmove(p->drops, p->drops + 1, sizeof(p->drops[0]) * (size_t)(p->ndrops - 1));
        p->ndrops--;
    }
    for (k = 0; k < p->ndrops; k++) if (p->drops[k][1] >= pos - w && p->drops[k][0] <= pos + w) return 1;
    return 0;
}

static void emit_simple(v32p *p, int type, i32 bps, const char *why)
{
    sm_pevent e;
    memset(&e, 0, sizeof e);
    e.type = type; e.bps = bps; e.remote = 1; e.why = why;
    sm_proto_emit(&p->base, &e);
}

static void begin_retrain(v32p *p, const char *why);

static void retrain_progress(v32p *p) { if (p->retrain_at >= 0) p->retrain_at = p->clock_rx; }

static void enter_rx_data(v32p *p, int last_rot, const v32_hit *e)
{
    const double *a = p->refs[ROT_A];
    double di = V32_ROT_I[ROT_A] * p->su_gain, dq = V32_ROT_Q[ROT_A] * p->su_gain, d2 = di * di + dq * dq;
    p->gr = (a[0] * di + a[1] * dq) / d2;
    p->gi = (a[1] * di - a[0] * dq) / d2;
    p->g2 = p->gr * p->gr + p->gi * p->gi;
    if (p->g2 == 0 || p->g2 != p->g2) p->g2 = 1e-9;
    p->bpos = p->sr_base;
    p->sym_idx = p->sr_idx;
    p->rx_rot = last_rot;
    p->rx_quad = QUAD_OF_ROT[last_rot];
    p->have_vit = 0;
    if (p->bis) {
        p->rx_prev_y = V32_Y_OF_ROT[last_rot];
        p->rate = e->best && (v32_rate_bit(e->best) & p->all_rates) ? e->best : selected_rate(p);
        if (p->rate == 9600 && e->bits[TRELLIS_BIT] == 0) { p->rx_mode = TM_NR; p->rx_coded = 0; }
        else if (p->rate == 4800) { p->rx_mode = TM_4800; p->rx_coded = 0; }
        else { p->rx_mode = TM_CODED; p->rx_coded = &p->coded[p->rate == 7200 ? 0 : p->rate == 9600 ? 1 : p->rate == 12000 ? 2 : 3]; }
    } else {
        p->rx_prev_y = QUAD_OF_ROT[last_rot];
        p->rate = (v32_rate_bit(e->best) & p->all_rates) ? e->best : selected_rate(p);
        p->data_tcm = p->rate == 9600 && e->bits[TRELLIS_BIT] == 1;
        if (p->data_tcm) { p->rx_mode = TM_CODED; p->rx_coded = &p->tcm9600; }
        else if (p->rate == 4800) { p->rx_mode = TM_4800; p->rx_coded = 0; }
        else { p->rx_mode = TM_NR; p->rx_coded = 0; }
    }
    if (p->rx_mode == TM_CODED) { vit_init(&p->vit, V32_Y_OF_ROT[last_rot], p->rx_coded); p->have_vit = 1; }
    p->acq = 1;
    p->rx_data = 1;
    p->rx_data_syms = 0;
    p->rx_open = 0;
    p->resid = 0; p->unsat = 0;
    v32_rtwatch_init(&p->rtw, p->call, SPS); p->have_rtw = 1;
}

static void su_seen(v32p *p, const v32_hit *hit, int last_rot)
{
    if (hit->kind == 2) {
        int exchanged = p->call ? p->saw_r3 : p->saw_r2;
        if (!exchanged || hit->best != selected_rate(p)) { p->false_e++; return; }
        p->saw_peer_e = 1;
        enter_rx_data(p, last_rot, hit);
        return;
    }
    if (p->bis) {
        if (hit->bits[4] == 0 || hit->bits[8] == 0) { p->v32c = 1; p->v32c_tcm = hit->bits[8] == 1; }
        else { p->v32c = 0; p->v32c_tcm = 0; }
    }
    p->peer_rates = hit->advertised; p->have_peer_rates = 1;
    p->peer_rate = hit->best;
    if (!p->line_frozen && p->have_su_resid) {
        p->line_err = p->su_resid; p->have_line_err = 1;
        p->line_was = p->su_old; p->have_line_was = p->have_su_old;
    }
    if (!p->bis) p->peer_trellis = hit->bits[TRELLIS_BIT] == 1;
    if (!p->call) { p->saw_r2 = 1; return; }
    if (!p->rx_stage3) p->saw_r1 = 1; else p->saw_r3 = 1;
}

static void su_symbol(v32p *p, int rot)
{
    int kind = (rot == ROT_A || rot == ROT_B) ? 0 : 1, b[2], k;
    if (kind == p->run_kind && rot != p->run_last) p->run_len++;
    else { p->run_kind = kind; p->run_len = 1; }
    p->run_last = rot;
    if (p->run_len == RUN_CONFIRM && p->run_kind == 0) { p->saw_peer_s = 1; retrain_progress(p); }
    if (!v32_ddec_bits(&p->su_dec, rot, b)) return;
    for (k = 0; k < 2; k++) {
        v32_hit hit;
        int ob = descramble(p, b[k]);
        if (v32_framer_push(&p->su_framer, ob, &hit)) {
            int was = p->saw_r1 + p->saw_r2 * 2 + p->saw_r3 * 4;
            su_seen(p, &hit, rot);
            if (p->saw_r1 + p->saw_r2 * 2 + p->saw_r3 * 4 != was) retrain_progress(p);
        }
    }
}

static int confirm_s(v32p *p, double best, double (*s)[2])
{
    int j, n = 16;
    double pw = 0, rep = 0, acc[2][2], a[2], b[2], mean, diff;
    for (j = 0; j < n; j++) sym_at(p, best + j * SPS, s[j]);
    for (j = 0; j < n; j++) pw += s[j][0] * s[j][0] + s[j][1] * s[j][1];
    pw /= n;
    if (pw < 1e-12) return 0;
    for (j = 2; j < n; j++) {
        double d0 = s[j][0] - s[j - 2][0], d1 = s[j][1] - s[j - 2][1];
        rep += d0 * d0 + d1 * d1;
    }
    if (rep / (n - 2) > 0.05 * pw) return 0;
    acc[0][0] = acc[0][1] = acc[1][0] = acc[1][1] = 0;
    for (j = 0; j < n; j++) { acc[j & 1][0] += s[j][0]; acc[j & 1][1] += s[j][1]; }
    a[0] = acc[0][0] / (n / 2); a[1] = acc[0][1] / (n / 2);
    b[0] = acc[1][0] / (n / 2); b[1] = acc[1][1] / (n / 2);
    mean = sm_hypot(a[0] + b[0], a[1] + b[1]) / 2; diff = sm_hypot(a[0] - b[0], a[1] - b[1]) / 2;
    if (diff * diff < 0.1 * pw || mean < 0.25 * diff || mean > 4 * diff) return 0;
    return 1;
}

static double score(v32p *p, double bo)
{
    double sc = 0, s[2];
    int k;
    for (k = 0; k < 12; k++) { sym_at(p, bo + k * SPS, s); sc += sm_hypot(s[0], s[1]); }
    return sc;
}

/* the receive buffer's oldest sample the start-up can still read */
static void trim_startup(v32p *p)
{
    double keep = p->have_sref ? p->sr_base + p->sr_idx * SPS - (SPAN / 2 + EQ_L + 2) * SPS
                               : p->hunt_from - 8 * SPS;
    i32 drop = (i32)floor(keep) - 2 - p->rx_base;
    if (drop > 2048) rx_drop(p, drop);
}

static void hunt_startup(v32p *p)
{
    i32 end;
    if (!p->have_sref) {
        i32 edge = (i32)ceil(SPAN / 2 * SPS);
        double best = 0, sIQ[16][2], trn_a[2], acc[2][2], a[2], b[2];
        int tries = 0, have_s = 0, have_trn = 0, j;
        while (!have_s) {
            i32 onset = -1, n, top = p->rx_base + p->rx_len;
            double e = 0, best_score = -1, lo, hi, bo, centre;
            int m;
            if (++tries > HUNT_TRIES) return;
            for (n = p->hunt_from; n < top; n++) {
                double ph = 2 * SM_PI * FC * n / SR, s = RXAT(p->rxs, n);
                double mm = sm_hypot(s * cos(ph) * 2, -s * sin(ph) * 2);
                e = 0.85 * e + 0.15 * mm;
                if (e > ONSET_FRAC * SM_MAX(p->rx_level, RX_LO)) { onset = SM_MAX(p->hunt_from, n - 4); break; }
            }
            if (onset < 0) { p->hunt_from = SM_MAX(p->hunt_from, top - 8); return; }
            if (onset + (16 + 3) * SPS + edge >= top) return;
            best = onset;
            lo = SM_MAX(edge, onset - 2 * SPS); hi = onset + 2 * SPS;
            for (bo = lo; bo <= hi; bo += SPS / 8) {
                double sc = score(p, bo);
                if (sc > best_score) { best_score = sc; best = bo; }
            }
            centre = best;
            for (m = -7; m <= 7; m++) {
                double sc;
                bo = centre + m * SPS / 64;
                if (m == 0 || bo < lo || bo > hi) continue;
                sc = score(p, bo);
                if (sc > best_score) { best_score = sc; best = bo; }
            }
            have_s = confirm_s(p, best, sIQ);
            if (!have_s) {
                double t[16][2];
                for (j = 0; j < 16; j++) sym_at(p, best + j * SPS, t[j]);
                have_trn = v32_trn_axis((const double (*)[2])t, 16, trn_a);
            }
            if (have_trn) break;
            if (!have_s) p->hunt_from = (i32)ceil(onset + 4 * SPS);
        }
        acc[0][0] = acc[0][1] = acc[1][0] = acc[1][1] = 0;
        if (!have_trn) for (j = 0; j < 16; j++) { acc[j & 1][0] += sIQ[j][0]; acc[j & 1][1] += sIQ[j][1]; }
        if (have_trn) { a[0] = trn_a[0]; a[1] = trn_a[1]; }
        else { a[0] = acc[0][0] / 8; a[1] = acc[0][1] / 8; }
        b[0] = acc[1][0] / 8; b[1] = acc[1][1] / 8;
        if (!have_trn && a[0] * b[1] - a[1] * b[0] < 0) { double t0 = a[0], t1 = a[1]; a[0] = b[0]; a[1] = b[1]; b[0] = t0; b[1] = t1; }
        p->have_sref = 1; p->sr_base = best; p->sr_idx = 16;
        p->refs[0][0] = a[0]; p->refs[0][1] = a[1];
        p->refs[1][0] = -a[1]; p->refs[1][1] = a[0];
        p->refs[2][0] = -a[0]; p->refs[2][1] = -a[1];
        p->refs[3][0] = a[1]; p->refs[3][1] = -a[0];
        sm_symeq_init(&p->eq);
        p->have_su_resid = p->have_su_mid = p->have_su_old = 0;
    }
    end = p->rx_base + p->rx_len - 1;
    while (!p->rx_data) {
        double pos = p->sr_base + p->sr_idx * SPS, raw[2], s[2], best_dot = -HUGE_VAL, pe, ph, c, sn;
        const double *ref;
        int best_rot = 0, rot, k;
        if (pos + (EQ_L + 1) * SPS + SPAN / 2 * SPS >= end) return;
        sym_at(p, pos, raw);
        { const double *y = eq_run(p, pos); s[0] = y[0]; s[1] = y[1]; }
        p->sr_idx++;
        for (rot = 0; rot < 4; rot++) {
            double dot = s[0] * p->refs[rot][0] + s[1] * p->refs[rot][1];
            if (dot > best_dot) { best_dot = dot; best_rot = rot; }
        }
        {
            const double *t = p->refs[best_rot];
            double e0 = s[0] - t[0], e1 = s[1] - t[1], e2 = e0 * e0 + e1 * e1, r2 = t[0] * t[0] + t[1] * t[1];
            double gear = (p->have_su_resid ? p->su_resid : 0) / (EQ_GEAR_FROM * p->state_r * 2);
            if (gear < 1 || gear != gear) gear = 1;
            if (gear > EQ_GEAR_TRN) gear = EQ_GEAR_TRN;
            if (e2 < EQ_GATE * r2) sm_symeq_update(&p->eq, t[0], t[1], EQ_MU_TRAIN * gear);
            if (p->sr_idx > SU_MEASURE_FROM) {
                double d = sqrt(e2 / r2) * p->state_r;
                p->su_resid = p->have_su_resid ? p->su_resid + (d - p->su_resid) / UNSAT_AVG : d;
                p->have_su_resid = 1;
                if (p->sr_idx % TREND_SPAN == 0) {
                    p->su_old = p->su_mid; p->have_su_old = p->have_su_mid;
                    p->su_mid = p->su_resid; p->have_su_mid = 1;
                }
            }
        }
        ref = p->refs[best_rot];
        pe = atan2(ref[0] * s[1] - ref[1] * s[0], best_dot);
        p->dphi += TRK_FREQ * pe;
        ph = TRK_PHASE * pe + p->dphi;
        c = cos(ph); sn = sin(ph);
        for (k = 0; k < 4; k++) {
            double i = p->refs[k][0] * c - p->refs[k][1] * sn;
            p->refs[k][1] = p->refs[k][0] * sn + p->refs[k][1] * c;
            p->refs[k][0] = i;
        }
        p->sr_base += timing(p, pos, raw);
        su_symbol(p, best_rot);
        if (p->call && !p->rx_stage3 && p->saw_r1 && p->su_framer.misses >= R1_ENDED) {
            p->rx_stage3 = 1;
            reset_rx(p);
            return;
        }
    }
}

static double spacing_now(const v32p *p)
{
    if (p->bis) return p->spacing[p->rx_mode == TM_NR ? KNR : rate_key(p->rate)];
    return p->spacing[p->data_tcm ? KTCM : p->rate == 4800 ? K4800 : K9600];
}

static int unsatisfactory(v32p *p, double xi, double xq, const coded_t *pts, double di, double dq)
{
    double d = sm_hypot(xi - di, xq - dq), err;
    int k;
    if (pts) for (k = 0; k < pts->n; k++) { double e = sm_hypot(xi - pts->pts[k].i, xq - pts->pts[k].q); if (e < d) d = e; }
    p->last_d = d;
    p->resid += (d - p->resid) / UNSAT_AVG;
    p->unsat = p->resid > UNSAT_GAP * spacing_now(p) ? p->unsat + 1 : 0;
    if (p->unsat <= UNSAT_HOLD) return 0;
    err = p->resid;
    for (k = 0; k < 6; k++) {
        int bit = 1 << k;
        i32 r = v32_rate_bps(bit);
        int key;
        if (!(p->rates & bit) || r == 4800) continue;
        if (p->bis) key = key_of(p, r);
        else key = r == 9600 && p->trellis ? KTCM : r == 4800 ? K4800 : K9600;
        if (!(r < p->rate && err < UNSAT_GAP * p->spacing[key])) p->rates &= ~bit;
    }
    p->rates |= V32R_4800;
    begin_retrain(p, "unsatisfactory");
    return 1;
}

static void rx_data_symbol(v32p *p)
{
    if (p->rx_open || p->rn_rx || ++p->rx_data_syms < E_TO_DATA) return;
    p->rx_open = 1;
    p->retrain_at = -1; p->retrain_since = -1;
    if (p->bis && p->rn) { p->rn_rx_done = 1; rn_done(p); return; }
    p->data_at = p->clock_rx;
    if (p->ready) { emit_simple(p, PEV_RETRAINED, p->rate, 0); return; }
    p->ready = 1;
    emit_simple(p, PEV_READY, p->rate, 0);
}

static void rn_done(v32p *p)
{
    if (!p->rn || !p->rn_rx_done || p->su_active) return;
    p->rn = 0; p->renegotiations++;
    emit_simple(p, PEV_RETRAINED, p->rate, 0);
}

static void rn_tx(v32p *p, int which, int rates)
{
    int k, last = ROT_A;
    if (p->tx_frame_on && p->have_tx_byte) {
        u8 by = (u8)p->tx_byte;
        sm_bq q2;
        sm_bq_init(&q2);
        sm_bq_push(&q2, by);
        for (k = 0; k < p->txq.len; k++) sm_bq_push(&q2, sm_bq_at(&p->txq, k));
        sm_bq_free(&p->txq); p->txq = q2;
    }
    p->tx_frame_on = 0;
    p->rn_rates = rates; p->have_rn_rates = 1;
    p->have_line_err = 0;
    p->su_npend = 0; p->su_pos = 0;
    for (k = 0; k < RN_PRE; k++) {
        int late = k >= RN_PRE - 8 ? 1 : 0;
        last = p->call ? (late ? ROT_C : ROT_A) : (((k & 1) ^ late) ? ROT_C : ROT_A);
        p->su_pend[p->su_npend++] = (u8)last;
    }
    p->scr = 0;
    p->head_len = p->head_k = 0;
    p->have_su = 1; p->su_enc = last; p->su_stage = SU_RATE; p->su_which = which;
    p->su_reps = 0; p->su_last_rot = last; p->su_rn = 1;
    p->su_active = 1;
    p->tx_hold = RN_ONES;
    p->rn_tx = 1;
}

static void rn_heard(v32p *p)
{
    if (p->rn_rx || (p->rn && p->rn_heard)) return;
    if (!p->rn) { p->rn = 1; p->rn_at = p->clock_rx; p->rn_heard = 0; p->rn_tx = 0; p->rn_rx_done = 0; }
    p->rn_heard = 1;
    p->have_rn_peer = 0;
    p->rx_open = 0;
    sm_resync_reset(p->rs);
    p->rn_rx = 1;
    p->rn_dec.prev = -1;
    v32_framer_init(&p->rn_framer, &V32BIS_RATES);
}

static void far_asked(v32p *p, i32 best)
{
    i32 top = v32_rate_bps(v32_rate_top(p->rates));
    int base = best < top ? p->rates : p->rates_cfg, k;
    p->rates = 0;
    for (k = 0; k < 6; k++) if ((base & (1 << k)) && v32_rate_bps(1 << k) <= best) p->rates |= 1 << k;
    if (!p->rates) p->rates = V32R_4800;
}

static void rn_enter_rx(v32p *p, int last_rot, i32 rate)
{
    p->rate = rate;
    p->rx_prev_y = V32_Y_OF_ROT[last_rot];
    p->rx_rot = last_rot;
    if (rate == 4800 || rate == 0) { p->rx_mode = TM_4800; p->rx_coded = 0; p->have_vit = 0; }
    else {
        p->rx_mode = TM_CODED;
        p->rx_coded = &p->coded[rate == 7200 ? 0 : rate == 9600 ? 1 : rate == 12000 ? 2 : 3];
        vit_init(&p->vit, p->rx_prev_y, p->rx_coded); p->have_vit = 1;
    }
    p->rn_rx = 0;
    sm_resync_reset(p->rs);
    p->rx_data_syms = E_TO_DATA - RN_ONES;
    p->resid = 0; p->unsat = 0;
}

static void rn_symbol(v32p *p, int rot)
{
    int b[2], k;
    if (!v32_ddec_bits(&p->rn_dec, rot, b)) return;
    for (k = 0; k < 2; k++) {
        v32_hit hit;
        int ob = descramble(p, b[k]);
        if (!v32_framer_push(&p->rn_framer, ob, &hit)) continue;
        if (hit.kind == 1) {
            if (p->have_rn_peer) continue;
            p->have_rn_peer = 1;
            p->peer_rates = hit.advertised; p->have_peer_rates = 1;
            p->peer_rate = hit.best;
            if (!p->rn_tx) { far_asked(p, hit.best); rn_tx(p, W_R5, p->rates); }
        } else if (!p->have_rn_peer || hit.best != selected_rate(p)) p->false_e++;
        else { rn_enter_rx(p, rot, hit.best); return; }
    }
}

static void resync_step(v32p *p)
{
    sm_resync *rs = p->rs;
    const rs_result *r;
    double sp, ahead, cr, ci, want, c, sn, lim;
    i32 q;
    if (rs->lost_at < 0) {
        if (in_drop(p, p->bpos + p->sym_idx * SPS)) return;
        if (sm_resync_watch(rs, p->last_d, spacing_now(p), p->sym_idx)) {
            rs->have_saved = 1; rs->sv_dphi = p->dphi; rs->sv_tdrift = p->tdrift;
            memcpy(rs->sv_w, p->eq.w, sizeof rs->sv_w);
            if (LOG_ON(4)) sm_log(4, "V32", "resync: lost at %ld", (long)p->sym_idx);
        }
        return;
    }
    if (!rs->busy && !rs->has_result) {
        const sm_pt *pts;
        int npts;
        if (p->sym_idx < sm_resync_due(rs)) return;
        if (p->rx_coded) { pts = p->rx_coded->pts; npts = p->rx_coded->n; }
        else if (p->rx_mode == TM_NR) { pts = p->ptsnr; npts = 16; }
        else { pts = p->pts4800; npts = 4; }
        sm_resync_begin(rs, rs_sym, rs_now, p, rs->sv_w, p->bpos, pts, npts, spacing_now(p));
    }
    r = sm_resync_step(rs, RESYNC_BUDGET);
    if (!r) return;
    sp = spacing_now(p);
    lim = SM_MIN(0.2 * sp, SM_MAX(0.1 * sp, 2 * (rs->have_settled ? rs->settled : 0)));
    if (!(r->rms < lim)) {
        sm_resync_end(rs, 0);
        if (LOG_ON(4)) sm_log(4, "V32", "resync: failed at %ld rms %.4f", (long)p->sym_idx, r->rms);
        return;
    }
    ahead = rs->sv_dphi * (p->sym_idx - r->at);
    cr = r->cr; ci = r->ci;
    want = atan2(p->gi, p->gr) - ahead;
    q = (i32)JSROUND((want - atan2(ci, cr)) / (SM_PI / 2));
    for (; q & 3; q--) { double t = cr; cr = -ci; ci = t; }
    c = cos(ahead); sn = sin(ahead);
    p->gr = cr * c - ci * sn; p->gi = cr * sn + ci * c; p->g2 = p->gr * p->gr + p->gi * p->gi;
    p->dphi = rs->sv_dphi; p->tdrift = rs->sv_tdrift; memcpy(p->eq.w, rs->sv_w, sizeof rs->sv_w);
    p->bpos += r->dt; p->have_tprev = 0;
    p->resid = SM_MIN(p->resid, rs->have_settled ? rs->settled : 0); p->unsat = 0;
    if (LOG_ON(4)) sm_log(4, "V32", "resync: taken at %ld dt %.3f rms %.4f", (long)p->sym_idx, r->dt, r->rms);
    sm_resync_end(rs, 1);
}

static void uart_consume(v32p *p)
{
    int k;
    if (p->link) { for (k = 0; k < p->nout; k++) p->link->feed_bit(p->link->ctx, p->outbits[k]); p->nout = 0; return; }
    for (k = 0; k < p->nout; k++) {
        int bit = p->outbits[k];
        if (p->ustate == 0) {
            if (bit == 1) { if (!p->uarmed && p->umarks < 255 && ++p->umarks >= UART_ARM_MARKS) p->uarmed = 1; }
            else if (p->uarmed) { p->ustate = 1; p->ubit = 0; p->ubyte = 0; }
        } else if (p->ustate == 1) {
            p->ubyte |= bit << p->ubit; p->ubit++;
            if (p->ubit == 8) p->ustate = 2;
        } else {
            if (bit == 1) { u8 c = (u8)p->ubyte; sm_proto_emit_data(&p->base, &c, 1); p->ustate = 0; }
            else { p->ustate = 0; p->uarmed = 0; p->umarks = 0; }
        }
    }
    p->nout = 0;
}

static void slice4800(v32p *p, double xi, double xq, int *bits, int *nb, double *di, double *dq)
{
    int r = 0, k, d;
    double bd = HUGE_VAL;
    for (k = 0; k < 4; k++) {
        double a = xi - V32_ROT_I[k] * p->su_gain, b = xq - V32_ROT_Q[k] * p->su_gain, dd = a * a + b * b;
        if (dd < bd) { bd = dd; r = k; }
    }
    d = V32_CHANGE_TO_DIBIT[(r - p->rx_rot) & 3];
    p->rx_rot = r;
    bits[0] = (d >> 1) & 1; bits[1] = d & 1; *nb = 2;
    *di = V32_ROT_I[r] * p->su_gain; *dq = V32_ROT_Q[r] * p->su_gain;
}

static void slice_nr(v32p *p, double xi, double xq, int *bits, int *nb, double *di, double *dq)
{
    double li = level4(xi / p->su_gain), lq = level4(xq / p->su_gain);
    int rot, q3, q4, d;
    data_bits(li, lq, &rot, &q3, &q4);
    d = V32_CHANGE_TO_DIBIT[(rot - p->rx_quad) & 3];
    p->rx_quad = rot;
    bits[0] = (d >> 1) & 1; bits[1] = d & 1; bits[2] = q3; bits[3] = q4; *nb = 4;
    *di = li * p->su_gain; *dq = lq * p->su_gain;
}

static void process(v32p *p)
{
    if (!p->rx_data) {
        hunt_startup(p);
        if (!p->rx_data) { trim_startup(p); return; }
    }
    for (;;) {
        double pos = p->bpos + p->sym_idx * SPS, raw[2], s[2], xi, xq, di, dq;
        i32 end = p->rx_base + p->rx_len - 1, drop, keep;
        int bits[8], nb = 0, lost, k;
        const coded_t *upts;
        if (pos + (EQ_L + 1) * SPS + SPAN / 2 * SPS >= end) break;
        sym_at(p, pos, raw);
        { const double *y = eq_run(p, pos); s[0] = y[0]; s[1] = y[1]; }
        xi = (s[0] * p->gr + s[1] * p->gi) / p->g2;
        xq = (s[1] * p->gr - s[0] * p->gi) / p->g2;
        if (p->rn_rx) slice4800(p, xi, xq, bits, &nb, &di, &dq);
        else if (p->have_vit) {
            nb = vit_push(&p->vit, xi, xq, bits);
            di = p->vit.tentative->i; dq = p->vit.tentative->q;
        } else if (p->rx_mode == TM_NR) slice_nr(p, xi, xq, bits, &nb, &di, &dq);
        else slice4800(p, xi, xq, bits, &nb, &di, &dq);
        upts = p->have_vit ? p->rx_coded : 0;
        lost = in_drop(p, pos);
        if (lost || (p->bis && p->rs->lost_at >= 0)) {
            double c, sn, gr;
            if (!lost && !p->rn_rx && unsatisfactory(p, xi, xq, upts, di, dq)) return;
            c = cos(p->dphi); sn = sin(p->dphi);
            gr = p->gr * c - p->gi * sn; p->gi = p->gr * sn + p->gi * c; p->gr = gr;
            p->bpos += SM_MAX(-0.1, SM_MIN(0.1, p->tdrift));
            p->have_tprev = 0;
        } else if (!p->rn_rx && unsatisfactory(p, xi, xq, upts, di, dq)) return;
        else {
            double ei = s[0] - (p->gr * di - p->gi * dq), eq = s[1] - (p->gr * dq + p->gi * di);
            double kk = TRK_GAIN / (di * di + dq * dq), pr, pq, den, c, sn, gr, gear;
            p->gr += kk * (ei * di + eq * dq);
            p->gi += kk * (eq * di - ei * dq);
            pr = p->gr * di - p->gi * dq; pq = p->gr * dq + p->gi * di;
            den = pr * pr + pq * pq;
            if (den == 0 || den != den) den = 1e-9;
            p->dphi += TRK_FREQ * (eq * pr - ei * pq) / den;
            c = cos(p->dphi); sn = sin(p->dphi);
            gr = p->gr * c - p->gi * sn; p->gi = p->gr * sn + p->gi * c; p->gr = gr;
            p->g2 = p->gr * p->gr + p->gi * p->gi;
            if (p->g2 == 0 || p->g2 != p->g2) p->g2 = 1e-9;
            gear = p->resid / (EQ_GEAR_FROM * spacing_now(p));
            if (gear < 1 || gear != gear) gear = 1;
            if (gear > EQ_GEAR_MAX) gear = EQ_GEAR_MAX;
            sm_symeq_update(&p->eq, p->gr * di - p->gi * dq, p->gr * dq + p->gi * di, EQ_MU_DATA * gear);
            p->bpos += timing(p, pos, raw);
        }
        if (p->bis && !p->rn_rx) resync_step(p);
        if (p->rn_rx) {
            nb = 0;
            rn_symbol(p, p->rx_rot);
            if (p->rn_rx) { p->sym_idx++; continue; }
        }
        for (k = 0; k < nb; k++) p->outbits[p->nout++] = (u8)descramble(p, bits[k]);
        p->sym_idx++;
        rx_data_symbol(p);
        if (!p->rx_open || (p->have_rtw && p->rtw.held > RETRAIN_MUTE * SPS)) p->nout = 0;
        uart_consume(p);
        if (p->bis) {
            keep = p->rs->lost_at >= 0 ? p->rs->lost_at : p->sym_idx;
            drop = (i32)floor(p->bpos + (keep - SPAN - EQ_L - 1) * SPS) - p->rx_base;
        } else drop = (i32)floor(p->bpos + (p->sym_idx - SPAN - EQ_L) * SPS) - p->rx_base;
        if (drop > 512) rx_drop(p, drop);
    }
}

static void begin_retrain(v32p *p, const char *why)
{
    p->retrains++;
    if (p->bis) {
        int soon = p->data_at >= 0 && p->clock_rx - p->data_at < STEP_WINDOW * SR;
        int forced = !strcmp(why, "asked") || !strcmp(why, "unsatisfactory") || !strcmp(why, "renegotiation");
        if (!strcmp(why, "stalled") || (soon && !forced)) {
            int top = v32_rate_top(p->rates);
            if (p->rates != top) p->rates &= ~top;
        }
        p->data_at = -1;
    }
    p->retrain_at = p->clock_rx;
    if (p->retrain_since < 0) p->retrain_since = p->clock_rx;
    if (LOG_ON(3)) sm_log(3, "V32", "%s retrain (%s)", p->bis ? "V.32bis" : "V.32", why);
    emit_simple(p, PEV_RETRAIN, 0, why);
    if (p->tx_frame_on && p->have_tx_byte) {
        sm_bq q2;
        i32 k;
        sm_bq_init(&q2);
        sm_bq_push(&q2, (u8)p->tx_byte);
        for (k = 0; k < p->txq.len; k++) sm_bq_push(&q2, sm_bq_at(&p->txq, k));
        sm_bq_free(&p->txq); p->txq = q2;
    }
    p->tx_active = 0;
    reset_tx_burst(p);
    build_script(p, 1);
    v32_preface_init(&p->pre, p->call, SPS, PF_RETRAIN_AC);
    v32_preface_skip_listen(&p->pre);
    p->rx_gated = 1;
    p->saw_peer_s = p->saw_r1 = p->saw_r2 = p->saw_r3 = p->saw_peer_e = 0;
    p->have_line_err = 0; p->line_frozen = 0;
    p->rx_stage3 = 0;
    p->rx_open = 0;
    if (p->bis) { p->rn = 0; p->rn_rx = 0; p->have_rn_rates = 0; p->tx_hold = E_TO_DATA; }
    p->have_rtw = 0;
    p->rx_on = 0; p->rx_low = 0;
    reset_rx(p);
    p->ec_state = p->ec.kept ? EC_HELD : EC_BEFORE;
    /* the old span lives on for whatever closure (here: the canceller's search) still reads it */
    p->cur_span ^= 1;
    p->span[p->cur_span].start = p->span[p->cur_span].trn_start = p->span[p->cur_span].search_from = -1;
    p->span[p->cur_span].trn_end = p->span[p->cur_span].end = -1;
}

static void v32_receive(sm_proto *b, const float *in, i32 count)
{
    v32p *p = (v32p *)b;
    span_t *e = &p->span[p->cur_span];
    i32 i;
    int in_r1, last;
    for (i = 0; i < count; i++) {
        i32 n = p->clock_rx++, run;
        double s = in[i];
        int drop;
        if (p->have_drop_val && s == p->drop_val && fabs(s) < DROP_LEVEL) p->drop_run++;
        else { p->drop_val = s; p->have_drop_val = 1; p->drop_run = 1; }
        run = p->drop_run;
        if (p->ec_on) {
            if (p->ec_state == EC_BEFORE && e->trn_start >= 0 && n >= e->trn_start) {
                sm_echo_begin_training(&p->ec, &e->search_from); p->ec_state = EC_TRAINING;
            }
            if (p->ec_state == EC_TRAINING && e->trn_end >= 0 && n >= e->trn_end) {
                sm_echo_end_training(&p->ec); p->ec_state = EC_HELD;
            }
            s = sm_echo_process(&p->ec, n, s);
            if (e->start >= 0 && n >= e->start && (e->end < 0 || n < e->end + EC_GUARD)) s = 0;
        }
        if (p->rx_gated) {
            v32_preface_rx(&p->pre, s, n);
            p->rx_level += RX_A * (fabs(s) - p->rx_level);
            if (!p->pre.hunt_armed) continue;
            p->rx_gated = 0;
            p->rx_on = 0; p->rx_low = 0;
            reset_rx(p);
        }
        if (p->have_rtw && p->rx_data) {
            if (v32_rtwatch_push(&p->rtw, s, n)) { begin_retrain(p, "far end"); continue; }
            if (p->bis && p->rtw.ended >= RN_MIN * SPS) rn_heard(p);
        }
        drop = p->rx_on && run >= DROP_MIN;
        if (drop && run > DROP_MAX) { p->rx_level = 0; p->rx_low = RX_HANG + 1; }
        else if (drop) {
            i32 at = p->rx_base + p->rx_len;
            if (run == DROP_MIN || !p->ndrops) {
                if (p->ndrops == NDROPS) { memmove(p->drops, p->drops + 1, sizeof(p->drops[0]) * (NDROPS - 1)); p->ndrops--; }
                p->drops[p->ndrops][0] = at - (run - 1); p->drops[p->ndrops][1] = at; p->ndrops++;
                p->dropouts++;
            } else p->drops[p->ndrops - 1][1] = at;
        } else p->rx_level += RX_A * (fabs(s) - p->rx_level);
        if (drop) { /* held */ }
        else if (p->rx_level > RX_HI) { p->rx_on = 1; p->rx_low = 0; }
        else if (p->rx_level < RX_LO && p->rx_on) p->rx_low++;
        if (p->rx_on) {
            double ph = 2 * SM_PI * FC * (double)(p->rx_base + p->rx_len) / SR;
            rx_push(p, s, s * cos(ph) * 2, -s * sin(ph) * 2);
        }
        if (p->rx_on && p->rx_low > RX_HANG) {
            process(p);
            if (p->call && !p->rx_stage3 && p->saw_r1) p->rx_stage3 = 1;
            p->rx_on = 0;
            reset_rx(p);
        }
    }
    if (p->rx_on) process(p);
    if (p->retrain_at >= 0 && p->clock_rx - p->retrain_at > RETRAIN_PATIENCE * SR) begin_retrain(p, "stalled");
    if (p->bis && p->rn && p->clock_rx - p->rn_at > RN_PATIENCE * SR) begin_retrain(p, "renegotiation");
    in_r1 = !p->call && p->have_su && p->su_which == W_R1 && p->su_stage == SU_RATE && !p->saw_peer_s;
    if (!in_r1) p->r1_at = -1;
    else if (p->r1_at < 0) p->r1_at = p->clock_rx;
    else if (p->retrain_at < 0 && p->clock_rx - p->r1_at > R1_PATIENCE * SR) begin_retrain(p, "no S after R1");
    last = p->have_su && p->su_stage == SU_RATE && p->su_which == (p->call ? W_R2 : W_R3);
    if (!last) p->rate_at = -1;
    else if (p->rate_at < 0) p->rate_at = p->clock_rx;
    else if (p->retrain_at < 0 && p->clock_rx - p->rate_at > RATE_PATIENCE * SR)
        begin_retrain(p, p->call ? "no R3 after R2" : "no E after R3");
}

/* ---- the interface ---------------------------------------------------------- */
static void v32_destroy(sm_proto *b)
{
    v32p *p = (v32p *)b;
    sm_bq_free(&p->txq);
    sm_echo_free(&p->ec);
    SM_FREE(p->rxs); SM_FREE(p->rxi); SM_FREE(p->rxq);
    if (p->rs) { sm_resync_free(p->rs); free(p->rs); }
    free(p);
}

static void v32_write(sm_proto *b, const u8 *d, i32 n) { sm_bq_pushn(&((v32p *)b)->txq, d, n); }
static i32 v32_pending(sm_proto *b) { return ((v32p *)b)->txq.len; }
static int v32_cd(sm_proto *b) { v32p *p = (v32p *)b; return p->rx_on || p->acq; }
static int v32_con(sm_proto *b)
{
    v32p *p = (v32p *)b;
    return p->rx_on || (p->retrain_since >= 0 && p->clock_rx - p->retrain_since < RETRAIN_HOLD * SR);
}
static int v32_carrying(sm_proto *b) { v32p *p = (v32p *)b; return p->rx_open && p->data_syms >= p->tx_hold; }
static i32 v32_bps(sm_proto *b) { return ((v32p *)b)->rate; }
static void v32_set_link(sm_proto *b, const sm_bitlink *l) { ((v32p *)b)->link = l; }
static double v32_rtt(sm_proto *b)
{
    v32p *p = (v32p *)b;
    return (p->call ? p->pre.nt : p->pre.mt) * 1000.0 / BAUD;
}

static void v32_v8(sm_proto *b, int done)
{
    v32p *p = (v32p *)b;
    int k, n = 0;
    if (!done) return;
    for (k = 0; k < p->nconn; k++) if (p->conn[k].kind != ST_TONE) p->conn[n++] = p->conn[k];
    p->nconn = n;
    v32_preface_skip_listen(&p->pre);
}

static int v32_describe(sm_proto *b, sm_desc *d)
{
    static const char *const RNAME[5] = { "R1", "R2", "R3", "R4", "R5" };
    static const char *const PNAME[5] = { "silent", "AA", "CC", "CA", "AC" };
    v32p *p = (v32p *)b;
    if (p->tx_active && p->tx_tone) { d->phase = 1; d->signal = "ANS"; return 1; }
    if (p->pre_active) { d->phase = 2; d->signal = PNAME[p->pre.signal]; return 1; }
    if (p->su_active && p->head_k < p->head_len) { d->phase = 3; d->signal = "TRN"; return 1; }
    if (p->have_su) {
        d->phase = 3;
        if (p->su_stage == SU_RATE) d->signal = RNAME[p->su_which];
        else if (p->su_stage == SU_E) d->signal = "E";
        else if (p->su_stage == SU_CEASE) d->signal = "cease";
        else { d->phase = 5; d->signal = "data"; }
        return 1;
    }
    if (p->tx_active) { d->phase = 3; d->signal = "TRN"; return 1; }
    return 0;
}

static int v32_retrain(sm_proto *b)
{
    v32p *p = (v32p *)b;
    if (!p->ready || !p->rx_open || p->rn || p->retrain_at >= 0) return 0;
    begin_retrain(p, "asked");
    return 1;
}

static int v32_renegotiate(sm_proto *b, i32 bps)
{
    v32p *p = (v32p *)b;
    int rates = 0, k;
    for (k = 0; k < 6; k++) if ((p->rates_cfg & (1 << k)) && v32_rate_bps(1 << k) <= bps) rates |= 1 << k;
    if (!p->ready || !p->rx_open || p->rn || p->su_active || p->v32c || p->retrain_at >= 0 || !rates) return 0;
    p->rates = rates;
    p->rn = 1; p->rn_at = p->clock_rx; p->rn_heard = 0; p->rn_tx = 0; p->rn_rx_done = 0;
    p->have_rn_peer = 0;
    rn_tx(p, W_R4, rates);
    return 1;
}

static const sm_proto_ops v32_ops = {
    v32_destroy, v32_generate, v32_receive, v32_write, v32_pending,
    v32_cd, v32_con, 0, v32_carrying, 0, v32_describe, v32_set_link, v32_v8, 0,
    v32_bps, v32_rtt, 0, 0, 0
};

static const sm_proto_ops v32bis_ops = {
    v32_destroy, v32_generate, v32_receive, v32_write, v32_pending,
    v32_cd, v32_con, 0, v32_carrying, 0, v32_describe, v32_set_link, v32_v8, 0,
    v32_bps, v32_rtt, 0, v32_retrain, v32_renegotiate
};

static sm_proto *v32_new(int bis, sm_role role, const sm_config *cfg)
{
    v32p *p = SM_NEW(v32p);
    int k;
    p->base.cfg = cfg;
    p->base.id = bis ? SM_V32BIS : SM_V32;
    p->base.ops = bis ? &v32bis_ops : &v32_ops;
    p->bis = bis;
    p->call = role == SM_ORIGINATE;
    if (p->call) { p->tx_tap = 17; p->rx_tap = 4; } else { p->tx_tap = 4; p->rx_tap = 17; }
    p->su_gain = sqrt((bis ? 41.0 : 10.0) / V32_STATE_MEAN_E);
    p->state_r = sqrt(V32_STATE_MEAN_E) * p->su_gain;
    p->tx_gain = bis ? 0.04526 * LINE_RMS / sm_rms_at(-7.6) : 0.09 * LINE_RMS / sm_rms_at(-7.7);
    scaled(p->c16, C16, 16); scaled(p->c32, C32, 32); scaled(p->c64, C64, 64); scaled(p->c128, C128, 128);
    for (k = 0; k < 32; k++) { p->c32raw[k].i = C32[k][0]; p->c32raw[k].q = C32[k][1]; }
    for (k = 0; k < 4; k++) { p->pts4800[k].i = V32_ROT_I[k] * p->su_gain; p->pts4800[k].q = V32_ROT_Q[k] * p->su_gain; }
    for (k = 0; k < 16; k++) {
        p->ptsnr[k].i = (-3 + 2 * (k / 4)) * p->su_gain;
        p->ptsnr[k].q = (-3 + 2 * (k % 4)) * p->su_gain;
    }
    p->coded[0].pts = p->c16; p->coded[0].bits = 3; p->coded[0].n = 16;
    p->coded[1].pts = p->c32; p->coded[1].bits = 4; p->coded[1].n = 32;
    p->coded[2].pts = p->c64; p->coded[2].bits = 5; p->coded[2].n = 64;
    p->coded[3].pts = p->c128; p->coded[3].bits = 6; p->coded[3].n = 128;
    p->tcm9600.pts = p->c32raw; p->tcm9600.bits = 4; p->tcm9600.n = 32;
    p->spacing[K4800] = closest(p->pts4800, 4);
    if (bis) {
        p->spacing[K7200] = closest(p->c16, 16); p->spacing[K9600] = closest(p->c32, 32);
        p->spacing[K12000] = closest(p->c64, 64); p->spacing[K14400] = closest(p->c128, 128);
        p->spacing[KNR] = 2 * p->su_gain;
        p->all_rates = V32R_4800 | V32R_7200 | V32R_9600 | V32R_12000 | V32R_14400;
        p->rate = 14400;
    } else {
        p->spacing[K9600] = 2; p->spacing[KTCM] = closest(p->c32raw, 32);
        p->all_rates = V32R_4800 | V32R_9600;
        p->rate = 9600;
    }
    p->rates = p->rates_cfg = p->all_rates;
    p->tx_hold = E_TO_DATA;
    sm_bq_init(&p->txq);
    sm_echo_init(&p->ec);
    p->ec_on = 1; p->ec_state = EC_BEFORE;
    for (k = 0; k < 2; k++) {
        p->span[k].start = p->span[k].trn_start = p->span[k].search_from = -1;
        p->span[k].trn_end = p->span[k].end = -1;
    }
    v32_preface_init(&p->pre, p->call, SPS, PF_MIN_AC);
    p->rx_gated = 1;
    build_script(p, 0);
    reset_tx_burst(p);
    p->retrain_at = p->retrain_since = p->r1_at = p->rate_at = p->data_at = -1;
    p->rs = SM_NEW(sm_resync);
    sm_resync_init(p->rs, SPS, EQ_L);
    reset_rx(p);
    return &p->base;
}

sm_proto *sm_v32_new(sm_role role, const sm_config *cfg) { return v32_new(0, role, cfg); }
sm_proto *sm_v32bis_new(sm_role role, const sm_config *cfg) { return v32_new(1, role, cfg); }
