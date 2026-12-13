/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * C port of SynthLink's protocols/V29.js: V.29 (11/88), 9600 bit/s, run
 * half-duplex ping-pong as consumer modems (Hayes's Express 96) ran it before
 * V.32.  2400 baud on 1700 Hz, 16 points, scrambler 1 + x^-18 + x^-23 reset at
 * each burst; each burst opens with an alternating segment then a constant one
 * whose boundary is frame sync.  Bytes are start-stop framed (no V.42).
 */
#include "smcore.h"

#define BAUD 2400
#define FC 1700
#define SPS (8000.0 / 2400.0)
#define ROLLOFF 0.25
#define SPAN 10
#define SEG_A 32
#define SEG_B 16
#define PRE (SEG_A + SEG_B)
#define WARMUP_BITS 40
#define TRAILER_SYMS 12
#define MAX_BURST_BYTES 256
#define KEEPALIVE_GAP 9600                  /* 1.2 s */
#define TURNAROUND_GUARD 360
#define RX_A 0.02
#define RX_HI 0.015
#define RX_LO 0.006
#define RX_HANG 48
#define UART_ARM_MARKS 8
#define ANS_TONE_FREQ 2100
#define ANS_TONE_SAMPLES 8000
#define LONGTRAIN_SEG1 120                  /* round(0.05 * 2400) */
#define LONGTRAIN_ALT 480
#define CONNECT_GAP 640
#define ORIG_LEAD 4800
#define RX_CAP 30000L                       /* a carrier no burst ends: start again */

static const int CI[16] = { 3, 1, 0, -1, -3, -1, 0, 1, 5, 3, 0, -3, -5, -3, 0, 3 };
static const int CQ[16] = { 0, 1, 3, 1, 0, -1, -3, -1, 0, 3, 5, 3, 0, -3, -5, -3 };
static const int DPHASE[8] = { 1, 0, 2, 3, 6, 7, 5, 4 };      /* by Q2Q3Q4 */
static const int DINV[8] = { 1, 0, 2, 3, 7, 6, 4, 5 };

enum { K_TONE, K_LONGTRAIN, K_LOCK, K_DATA, K_TRAIN };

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
        double s = 0;
        int k;
        for (k = -SPAN * 4; k <= SPAN * 4; k++) { double v = rrc_at(k / 4.0); s += v * v; }
        rrc_g = 1 / sqrt(s / 4);
    }
    return rrc_at(t) * rrc_g;
}

typedef struct {
    sm_proto base;
    int answer, ready;
    sm_bq txq;
    u8 scr[23];
    int active, tone;
    int conn_kind[3], conn_gap[3], nconn, conn_at;
    i32 idle;
    /* the burst */
    sm_bq syms;
    i32 burst_n; int tx_phase;
    int frame[10], frame_len, frame_pos;
    int warmup; i32 burst_bytes; int data_done, trailer; i32 end_sample;
    /* receive */
    double level; int rx_on; i32 rx_low;
    sm_fq rx;
    int acq; double sbase; i32 sym_idx;
    u8 des[23];
    int rx_phase; double prev_ang, A;
    int ustate, armed, marks, ubit, ubyte;
} v29p;

static int scramble(u8 *r, int bit)
{
    int out = bit ^ r[17] ^ r[22];
    memmove(r + 1, r, 22);
    r[0] = (u8)out;
    return out;
}

static void reset_burst(v29p *p)
{
    sm_bq_clear(&p->syms);
    p->tone = 0; p->burst_n = 0; p->tx_phase = 0;
    p->frame_len = 0; p->frame_pos = 0; p->warmup = 0; p->burst_bytes = 0;
    p->data_done = 0; p->trailer = 0; p->end_sample = -1;
}

static void reset_rx(v29p *p)
{
    sm_fq_clear(&p->rx);
    p->acq = 0; p->sbase = 0; p->sym_idx = 0;
    memset(p->des, 0, sizeof p->des);
    p->rx_phase = 0; p->prev_ang = 0; p->A = 1;
    p->ustate = 0; p->armed = 0; p->marks = 0; p->ubit = 0; p->ubyte = 0;
}

static void start_burst(v29p *p, int kind)
{
    int k;
    reset_burst(p);
    memset(p->scr, 0, sizeof p->scr);          /* known scrambler state at turn-on */
    p->active = 1; p->idle = 0;
    if (kind == K_TONE) { p->tone = 1; p->end_sample = ANS_TONE_SAMPLES; return; }
    if (kind == K_LONGTRAIN) {                 /* audible training the peer won't sync on */
        for (k = 0; k < LONGTRAIN_SEG1; k++) sm_bq_push(&p->syms, 8);
        for (k = 0; k < LONGTRAIN_ALT; k++) sm_bq_push(&p->syms, (u8)((k & 1) ? 12 : 8));
        p->data_done = 1;
        p->end_sample = (i32)ceil((p->syms.len + SPAN / 2) * SPS);
        return;
    }
    p->warmup = WARMUP_BITS;
    for (k = 0; k < SEG_A; k++) sm_bq_push(&p->syms, (u8)((k & 1) ? 12 : 8));
    for (k = 0; k < SEG_B; k++) sm_bq_push(&p->syms, 8);
    if (kind == K_LOCK || kind == K_TRAIN) p->data_done = 1;
}

static void maybe_start(v29p *p)
{
    if (p->conn_at < p->nconn) {
        if (p->idle < p->conn_gap[p->conn_at]) return;
        start_burst(p, p->conn_kind[p->conn_at++]);
        return;
    }
    if (p->idle < TURNAROUND_GUARD) return;
    if (p->txq.len && !p->rx_on) { start_burst(p, K_DATA); return; }
    if (!p->rx_on && p->idle >= KEEPALIVE_GAP) start_burst(p, K_TRAIN);
}

static int tx_bit(v29p *p)
{
    if (p->warmup > 0) { p->warmup--; return scramble(p->scr, 1); }
    if (p->frame_len) {
        int b = p->frame[p->frame_pos++];
        if (p->frame_pos >= p->frame_len) p->frame_len = 0;
        return scramble(p->scr, b);
    }
    if (!p->data_done && p->burst_bytes < MAX_BURST_BYTES && p->txq.len) {
        int by = sm_bq_shift(&p->txq), i;
        p->burst_bytes++;
        p->frame[0] = 0;
        for (i = 0; i < 8; i++) p->frame[1 + i] = (by >> i) & 1;
        p->frame[9] = 1;
        p->frame_len = 10; p->frame_pos = 1;
        return scramble(p->scr, 0);
    }
    p->data_done = 1;                          /* no (more) data: trailer, then idle mark */
    return scramble(p->scr, 1);
}

static void ensure_symbols(v29p *p, i32 k)
{
    while (p->syms.len <= k) {
        int q1, q2, q3, q4;
        if (p->end_sample >= 0) break;
        q1 = tx_bit(p); q2 = tx_bit(p); q3 = tx_bit(p); q4 = tx_bit(p);
        p->tx_phase = (p->tx_phase + DPHASE[(q2 << 2) | (q3 << 1) | q4]) & 7;
        sm_bq_push(&p->syms, (u8)((q1 << 3) | p->tx_phase));
        if (p->data_done && ++p->trailer >= TRAILER_SYMS) p->end_sample = (i32)ceil(p->syms.len * SPS);
    }
}

static void v29_generate(sm_proto *b, float *out, i32 n)
{
    v29p *p = (v29p *)b;
    i32 c;
    memset(out, 0, sizeof(float) * (size_t)n);
    if (!p->active) {
        maybe_start(p);
        if (!p->active) { p->idle += n; return; }
    }
    for (c = 0; c < n; c++) {
        i32 bn = p->burst_n++, k, klo, khi, top;
        double st, ai = 0, aq = 0, ph;
        if (p->end_sample >= 0 && bn >= p->end_sample) { p->active = 0; reset_burst(p); break; }
        if (p->tone) { out[c] = (float)(sin(TWO_PI * ANS_TONE_FREQ * bn / SR) * TONE_AMP); continue; }
        st = bn / SPS;
        klo = (i32)SM_MAX(0, ceil(st - SPAN / 2)); khi = (i32)floor(st + SPAN / 2);
        ensure_symbols(p, khi);
        top = SM_MIN(khi, p->syms.len - 1);
        for (k = klo; k <= top; k++) {
            double r = rrc(st - k);
            int s = sm_bq_at(&p->syms, k);
            ai += CI[s] * r; aq += CQ[s] * r;
        }
        ph = TWO_PI * FC * bn / SR;
        out[c] = (float)((ai * cos(ph) - aq * sin(ph)) * (0.06 * LINE_RMS / sm_rms_at(-9.05)));
    }
}

/* ---- receive ------------------------------------------------------------- */
static void bb(const v29p *p, i32 n, double *re, double *im)
{
    double ph = TWO_PI * FC * n / SR, s = sm_fq_at(&p->rx, n);
    *re = s * cos(ph) * 2; *im = -s * sin(ph) * 2;
}

/* the matched filter at a fractional (burst-local) sample position */
static void sym_at(const v29p *p, double pos, double *ai, double *aq)
{
    i32 end = p->rx.len - 1, nlo, nhi, n;
    double a = 0, q = 0;
    nlo = (i32)SM_MAX(0, ceil(pos - SPAN / 2 * SPS));
    nhi = (i32)SM_MIN(end, floor(pos + SPAN / 2 * SPS));
    for (n = nlo; n <= nhi; n++) {
        double re, im, r;
        bb(p, n, &re, &im);
        r = rrc((n - pos) / SPS);
        a += re * r; q += im * r;
    }
    *ai = a; *aq = q;
}

static void uart_bit(v29p *p, int bit)
{
    if (p->ustate == 0) {
        if (bit == 1) { if (!p->armed && p->marks < 255 && ++p->marks >= UART_ARM_MARKS) p->armed = 1; }
        else if (p->armed) { p->ustate = 1; p->ubit = 0; p->ubyte = 0; }
    } else if (p->ustate == 1) {
        p->ubyte |= bit << p->ubit;
        if (++p->ubit == 8) p->ustate = 2;
    } else {
        if (bit == 1) { u8 c = (u8)p->ubyte; sm_proto_emit_data(&p->base, &c, 1); p->ustate = 0; }
        else { p->ustate = 0; p->armed = 0; p->marks = 0; }   /* framing error: resync */
    }
}

static int acquire(v29p *p)
{
    double ang[PRE + 8], mag[PRE + 8], dphi[PRE + 8];
    i32 onset = -1, n;
    double e = 0, best, best_score = -1, bo, lo;
    int nsy = PRE + 8, j, jb = -1, cnt = 0, start;
    double gm = 0;
    if (p->rx.len < (i32)ceil((PRE + 10) * SPS)) return 0;
    for (n = 0; n < p->rx.len; n++) {
        double re, im;
        bb(p, n, &re, &im);
        e = 0.85 * e + 0.15 * sm_hypot(re, im);
        if (e > 0.04) { onset = SM_MAX(0, n - 4); break; }
    }
    if (onset < 0) return 0;
    best = onset;
    lo = SM_MAX(0, onset - 2 * SPS);
    for (bo = lo; bo <= onset + 2 * SPS; bo += SPS / 16) {
        double sc = 0;
        int k;
        for (k = 0; k < 12; k++) { double a, q; sym_at(p, bo + k * SPS, &a, &q); sc += sm_hypot(a, q); }
        if (sc > best_score) { best_score = sc; best = bo; }
    }
    for (j = 0; j < nsy; j++) {
        double a, q;
        sym_at(p, best + j * SPS, &a, &q);
        ang[j] = atan2(q, a); mag[j] = sm_hypot(a, q);
    }
    for (j = 1; j < nsy; j++) {
        double d = ang[j] - ang[j - 1];
        while (d > SM_PI) d -= TWO_PI;
        while (d < -SM_PI) d += TWO_PI;
        dphi[j - 1] = fabs(d);
    }
    /* the alternating segment's end, where the constant one begins */
    for (j = 3; j < (nsy - 1) - 4; j++) {
        if (dphi[j - 1] > 2.0 && dphi[j - 2] > 2.0 && dphi[j] < 0.6 && dphi[j + 1] < 0.6 && dphi[j + 2] < 0.6) { jb = j; break; }
    }
    if (jb < 0) return 0;                      /* not synced yet; wait for more of the burst */
    for (j = jb + 1; j < jb + SEG_B - 1 && j < nsy; j++) { gm += mag[j]; cnt++; }
    p->A = (gm / SM_MAX(1, cnt)) / 5;
    start = jb + SEG_B;
    p->sbase = best; p->sym_idx = start;
    p->prev_ang = ang[start - 1]; p->rx_phase = 0;
    p->acq = 1;
    if (!p->ready) {
        sm_pevent ev;
        p->ready = 1;
        memset(&ev, 0, sizeof ev);
        ev.type = PEV_READY; ev.bps = 9600; ev.remote = 1;
        sm_proto_emit(&p->base, &ev);
    }
    return 1;
}

static void process(v29p *p)
{
    if (!p->acq && !acquire(p)) return;
    for (;;) {
        double pos = p->sbase + p->sym_idx * SPS, a, q, mag, ang, r, thr;
        i32 d;
        int q234, q1, bits[4], k;
        if (pos + SPAN / 2 * SPS >= p->rx.len - 1) break;      /* not enough samples yet */
        sym_at(p, pos, &a, &q);
        mag = sm_hypot(a, q);
        if (mag < 0.6 * p->A) break;
        ang = atan2(q, a);
        d = IROUND((ang - p->prev_ang) / (SM_PI / 4));
        d = ((d % 8) + 8) & 7;
        p->prev_ang = ang;
        p->rx_phase = (int)((p->rx_phase + d) & 7);
        q234 = DINV[d]; r = mag / p->A;
        thr = (p->rx_phase & 1) ? (SQRT2 + 3 * SQRT2) / 2 : 4;
        q1 = r > thr ? 1 : 0;
        bits[0] = q1; bits[1] = (q234 >> 2) & 1; bits[2] = (q234 >> 1) & 1; bits[3] = q234 & 1;
        for (k = 0; k < 4; k++) {
            int ob = bits[k] ^ p->des[17] ^ p->des[22];
            memmove(p->des + 1, p->des, 22);
            p->des[0] = (u8)bits[k];
            uart_bit(p, ob);
        }
        p->sym_idx++;
    }
}

static void v29_receive(sm_proto *b, const float *x, i32 n)
{
    v29p *p = (v29p *)b;
    i32 i;
    for (i = 0; i < n; i++) {
        double s = x[i];
        p->level += RX_A * (fabs(s) - p->level);
        if (p->level > RX_HI) { p->rx_on = 1; p->rx_low = 0; }
        else if (p->level < RX_LO && p->rx_on) p->rx_low++;
        if (p->rx_on) {
            if (p->rx.len >= RX_CAP) { process(p); reset_rx(p); }
            sm_fq_pushn(&p->rx, x + i, 1);
        }
        if (p->rx_on && p->rx_low > RX_HANG) { process(p); p->rx_on = 0; reset_rx(p); }
    }
    if (p->rx_on) process(p);
}

static void v29_destroy(sm_proto *b)
{
    v29p *p = (v29p *)b;
    sm_bq_free(&p->txq); sm_bq_free(&p->syms); sm_fq_free(&p->rx);
    free(p);
}
static void v29_write(sm_proto *b, const u8 *d, i32 n) { sm_bq_pushn(&((v29p *)b)->txq, d, n); }
static i32 v29_pending(sm_proto *b) { return ((v29p *)b)->txq.len; }
static int v29_cd(sm_proto *b) { v29p *p = (v29p *)b; return p->rx_on || p->acq; }
static i32 v29_bps(sm_proto *b) { (void)b; return 9600; }

static const sm_proto_ops v29_ops = {
    v29_destroy, v29_generate, v29_receive, v29_write, v29_pending,
    v29_cd, 0, 0, 0, 0, 0, 0, 0, 0, v29_bps, 0, 0, 0, 0
};

sm_proto *sm_v29_new(sm_role role, const sm_config *cfg)
{
    v29p *p = SM_NEW(v29p);
    p->base.cfg = cfg; p->base.id = SM_V29; p->base.ops = &v29_ops;
    p->answer = role == SM_ANSWER;
    sm_bq_init(&p->txq); sm_bq_init(&p->syms); sm_fq_init(&p->rx);
    if (p->answer) {
        p->conn_kind[0] = K_TONE; p->conn_gap[0] = 0;
        p->conn_kind[1] = K_LONGTRAIN; p->conn_gap[1] = CONNECT_GAP;
        p->conn_kind[2] = K_LOCK; p->conn_gap[2] = CONNECT_GAP;
        p->nconn = 3;
    } else {
        p->conn_kind[0] = K_LONGTRAIN; p->conn_gap[0] = ORIG_LEAD;
        p->conn_kind[1] = K_LOCK; p->conn_gap[1] = CONNECT_GAP;
        p->nconn = 2;
    }
    reset_burst(p);
    reset_rx(p);
    return &p->base;
}
