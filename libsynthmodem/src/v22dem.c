/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2003-2009 Steve Underwood <steveu@coppice.org>   (original C)
 * Copyright (C) 2026 Joseph Quinn                                 (JavaScript port, and this C port of it)
 *
 * C port of SynthLink's V22Demodulator.js, itself derived from spandsp
 * <https://github.com/freeswitch/spandsp> src/v22bis_rx.c, licensed under the
 * GNU Lesser General Public License version 2.1.  Distributed here under the
 * GNU General Public License version 3 or later, as permitted by LGPL-2.1
 * section 3.  The original work remains LGPL-2.1 upstream.
 *
 * Also carries V22Common.js's scrambler and RRC impulse (independently
 * authored from the V.22bis specification).
 *
 * Float32Array state is kept as float and widened to double before any
 * arithmetic, as JavaScript does when it reads one.
 */
#include "v22.h"

/* ---- V22Common.js ---------------------------------------------------------- */
void v22_scr_reset(v22_scr *s) { memset(s, 0, sizeof *s); }

static void shift_in(v22_scr *s, int ds)
{
    int i;
    for (i = 16; i > 0; i--) s->reg[i] = s->reg[i - 1];
    s->reg[0] = (u8)ds;
    if (ds == 1) { if (++s->ones >= 64) { s->invert = 1; s->ones = 0; } }   /* the 64-ones rule */
    else s->ones = 0;
}

int v22_scramble(v22_scr *s, int bit)
{
    int di = bit & 1, ds;
    if (s->invert) { di ^= 1; s->invert = 0; }
    ds = di ^ s->reg[13] ^ s->reg[16];
    shift_in(s, ds);
    return ds;
}

int v22_descramble(v22_scr *s, int bit)
{
    int ds = bit & 1, dout = ds ^ s->reg[13] ^ s->reg[16];
    if (s->invert) { dout ^= 1; s->invert = 0; }
    shift_in(s, ds);
    return dout;
}

double v22_rrc_impulse(double t, double beta)
{
    const double EPS = 1e-8;
    double tc, pit, num, den;
    if (fabs(t) < EPS) return 1 + beta * (4 / SM_PI - 1);
    tc = 1 / (4 * beta);
    if (fabs(fabs(t) - tc) < EPS)
        return (beta / sqrt(2.0)) * ((1 + 2 / SM_PI) * sin(SM_PI / (4 * beta)) + (1 - 2 / SM_PI) * cos(SM_PI / (4 * beta)));
    pit = SM_PI * t;
    num = sin(pit * (1 - beta)) + 4 * beta * t * cos(pit * (1 + beta));
    den = pit * (1 - (4 * beta * t) * (4 * beta * t));
    return num / den;
}

/* ---- V22Demodulator.js ----------------------------------------------------- */
#define RX_AMP_SCALE 32768.0
#define ERR_LONG_BAUDS 512
#define S1_CLAMP_BAUDS 24
#define EQ_PRE_LEN 8
#define EQ_DELTA 0.25
#define LMS_LEAK 0.9999
#define PM_SHIFT 5
#define MAG_AT_MINUS10 0.0595
#define CARRIER_OFF_HOLD 320               /* 40 ms */
#define AGC_NUM (0.18 * 3.60)
#define AGC_INITIAL (0.0005 * 0.025)
#define PHASE_UNITS (TWO_PI / 4294967296.0)
#define TRACK_P (8000000.0 * PHASE_UNITS)
#define TRACK_I_CALLER (8000.0 * PHASE_UNITS)
#define TRACK_I_ANSWERER (40000.0 * PHASE_UNITS)
#define TRACK_I_NORMAL (8000.0 * PHASE_UNITS)
#define EQ_STEP_HALF_BAUD 80
#define G_THRESHOLD 16
#define G_INITIAL 256
#define G_COARSE 32
#define G_NORMAL 4
#define ROT_RE 0.894427
#define ROT_IM 0.44721
#define MS_TO_SYM(ms) ((i32)(((ms) * 600L) / 1000))

static const int PHASE_STEPS_RX[4] = { 1, 0, 2, 3 };
static const int SPACE_MAP[6][6] = {
    { 11, 9, 9, 6, 6, 7 }, { 10, 8, 8, 4, 4, 5 }, { 10, 8, 8, 4, 4, 5 },
    { 13, 12, 12, 0, 0, 2 }, { 13, 12, 12, 0, 0, 2 }, { 15, 14, 14, 1, 1, 3 },
};
static const int CONST_RE[16] = { 1, 3, 1, 3, -1, -1, -3, -3, -1, -3, -1, -3, 1, 1, 3, 3 };
static const int CONST_IM[16] = { 1, 1, 3, 3, 1, 3, 1, 3, -1, -1, -3, -3, -1, -3, -1, -3 };

static double power_at(double dbm0)
{
    double v = MAG_AT_MINUS10 * sm_pow(10, (dbm0 + 10) / 20) * RX_AMP_SCALE;
    return v * v;
}

static void emit(v22dem *d, int type, i32 val) { if (d->ev) d->ev(d->ctx, type, val); }

static void eq_reset(v22dem *d)
{
    int i;
    for (i = 0; i < V22_EQ_LEN; i++) { d->eqcr[i] = 0; d->eqci[i] = 0; }
    d->eqcr[EQ_PRE_LEN] = 3.0f;
    d->eq_delta = EQ_DELTA / V22_EQ_LEN;
}

void v22dem_init(v22dem *d, int carrier, int bit_rate)
{
    memset(d, 0, sizeof *d);
    d->calling = carrier == V22_CARRIER_HIGH;
    d->bit_rate = bit_rate;
    d->gate = 1;
    d->rrc_re = d->calling ? V22_RRC_2400_RE : V22_RRC_1200_RE;
    d->rrc_im = d->calling ? V22_RRC_2400_IM : V22_RRC_1200_IM;
    d->cbase = TWO_PI * carrier / SR;
    d->ctrack_p = TRACK_P;
    v22dem_reset(d);
}

void v22dem_reset(v22dem *d)
{
    v22_scr_reset(&d->ds);
    d->signal_present = 0; d->gated = 0;
    memset(d->rrc, 0, sizeof d->rrc); d->rrc_step = 0;
    d->pm = 0;
    memset(d->eqbr, 0, sizeof d->eqbr); memset(d->eqbi, 0, sizeof d->eqbi);
    d->eq_step = 0; d->eq_put_step = 20 - 1;
    d->cphase = 0; d->crate = d->cbase;
    d->ctrack_i = d->calling ? TRACK_I_CALLER : TRACK_I_ANSWERER;
    d->agc = AGC_INITIAL;
    d->gint = 0; d->gstep = G_INITIAL; d->total_corr = 0; d->baud_phase = 0;
    d->training = RXT_SYMBOL_ACQ; d->tcount = 0; d->repeats = 0;
    d->last_raw = 0; d->cstate = 0; d->sixteen = 0; d->neg_rate = 1200;
    d->rt_hunt = 0; d->rt_armed = 0; d->s1_repeats = 0;
    d->prev_re = d->prev_im = 0; d->err_long = 0;
    d->ustate = 0; d->ubyte = 0; d->ucount = 0;
    d->nheld = 0;
    d->mag_s = d->mag_l = 0;
    eq_reset(d);
}

void v22dem_retrain_rx(v22dem *d)
{
    d->training = RXT_NORMAL;
    d->ctrack_i = TRACK_I_NORMAL;
    d->crate = d->cbase;                     /* noise may have pulled the loop off frequency */
    d->rt_hunt = 1;
    d->sixteen = 0;
    d->repeats = 0;
    eq_reset(d);
}

/* S1 (alternating 00/11) heard in data mode: the far end has begun a retrain. */
static int s1_retrain(v22dem *d, int raw)
{
    int hit;
    if ((d->last_raw ^ raw) == 0x3) { d->s1_repeats++; return 0; }
    hit = d->s1_repeats >= 50 && (d->last_raw == 0x3 || d->last_raw == 0x0);
    d->s1_repeats = 0;
    if (!hit) return 0;
    d->repeats = 0;
    d->tcount = d->calling ? MS_TO_SYM(100) : 0;
    d->training = RXT_SCR_ONES_1200;
    d->neg_rate = 2400;                    /* a carrier drop's restart may have set 1200 */
    d->sixteen = 0;
    d->rt_hunt = 0;
    d->err_long = 0;
    eq_reset(d);
    d->crate = d->cbase;
    d->ctrack_i = d->calling ? TRACK_I_CALLER : TRACK_I_ANSWERER;
    emit(d, DEV_RETRAIN_S1, 0);
    return 1;
}

static void eq_get(const v22dem *d, double *zr, double *zi)
{
    double re = 0, im = 0;
    int p = d->eq_step, k;
    for (k = 0; k < V22_EQ_LEN; k++) {
        double br = d->eqbr[p], bi = d->eqbi[p], cr = d->eqcr[k], ci = d->eqci[k];
        re += br * cr - bi * ci;
        im += br * ci + bi * cr;
        if (++p >= V22_EQ_LEN) p = 0;
    }
    *zr = re; *zi = im;
}

static void tune_eq(v22dem *d, double zr, double zi, double tr, double ti)
{
    double er = (tr - zr) * d->eq_delta, ei = (ti - zi) * d->eq_delta;
    int p = d->eq_step, k;
    for (k = 0; k < V22_EQ_LEN; k++) {
        double br = d->eqbr[p], bi = d->eqbi[p];
        d->eqcr[k] = (float)((double)d->eqcr[k] * LMS_LEAK + (br * er + bi * ei));
        d->eqci[k] = (float)((double)d->eqci[k] * LMS_LEAK + (br * ei - bi * er));
        if (++p >= V22_EQ_LEN) p = 0;
    }
}

static void track_carrier(v22dem *d, double zr, double zi, double tr, double ti)
{
    double error = zi * tr - zr * ti;
    d->crate += d->ctrack_i * error;
    d->cphase += d->ctrack_p * error;
}

/* Gardner timing recovery, as spandsp's symbol_sync */
static void symbol_sync(v22dem *d)
{
    int aa[3], j = d->eq_step, i;
    double nr, ni, mr, mi, orr, oi, p, q;
    for (i = 0; i < 3; i++) { if (--j < 0) j = V22_EQ_LEN - 1; aa[i] = j; }
    nr = d->eqbr[aa[0]]; ni = d->eqbi[aa[0]];
    mr = d->eqbr[aa[1]]; mi = d->eqbi[aa[1]];
    orr = d->eqbr[aa[2]]; oi = d->eqbi[aa[2]];
    if (d->sixteen) { p = (orr - nr) * mr; q = (oi - ni) * mi; }
    else {
        double ar = orr * ROT_RE - oi * ROT_IM, ai = orr * ROT_IM + oi * ROT_RE;
        double br = mr * ROT_RE - mi * ROT_IM, bi = mr * ROT_IM + mi * ROT_RE;
        double cr = nr * ROT_RE - ni * ROT_IM, ci = nr * ROT_IM + ni * ROT_RE;
        p = (ar - cr) * br; q = (ai - ci) * bi;
    }
    d->gint += (p + q > 0) ? d->gstep : -d->gstep;
    if (SM_ABS(d->gint) >= G_THRESHOLD) {
        i32 kick = d->gint >= 0 ? d->gint / G_THRESHOLD : -(-d->gint / G_THRESHOLD);   /* JS | 0 truncates */
        d->eq_put_step += kick;
        d->total_corr += kick;
        d->gint = 0;
    }
}

static void put_bit(v22dem *d, int bit)
{
    if (d->link) {
        if ((!d->gate || d->signal_present) && d->training == RXT_NORMAL) d->link->feed_bit(d->link->ctx, bit);
        return;
    }
    if (d->ustate == 0) {
        if (bit == 0) { d->ustate = 1; d->ubyte = 0; d->ucount = 0; }
    } else if (d->ustate == 1) {
        d->ubyte |= bit << d->ucount;
        if (++d->ucount == 8) d->ustate = 2;
    } else {
        int by_carrier = d->gate && !d->signal_present, by_training = d->training != RXT_NORMAL;
        if (!by_carrier && d->training == RXT_SCR_ONES_1200_SUST) {
            if (d->nheld < 256) d->held[d->nheld++] = (u8)d->ubyte;
        } else if (by_carrier || by_training) d->gated++;
        else if (d->on_byte) d->on_byte(d->ctx, d->ubyte);
        d->ustate = 0;
    }
}

static int decode_baud(v22dem *d, int nearest, int *out_bits)
{
    int raw = PHASE_STEPS_RX[((nearest >> 2) - (d->cstate >> 2)) & 3], o;
    d->cstate = nearest;
    o = v22_descramble(&d->ds, (raw >> 1) & 1);
    o = (o << 1) | v22_descramble(&d->ds, raw & 1);
    if (d->sixteen) {
        o = (o << 1) | v22_descramble(&d->ds, (nearest >> 1) & 1);
        o = (o << 1) | v22_descramble(&d->ds, nearest & 1);
    }
    if (out_bits) *out_bits = o;
    return raw;
}

/* decodeBaud: the bits go out as they come */
static void decode_baud_put(v22dem *d, int nearest)
{
    int raw = PHASE_STEPS_RX[((nearest >> 2) - (d->cstate >> 2)) & 3];
    d->cstate = nearest;
    put_bit(d, v22_descramble(&d->ds, (raw >> 1) & 1));
    put_bit(d, v22_descramble(&d->ds, raw & 1));
    if (d->sixteen) {
        put_bit(d, v22_descramble(&d->ds, (nearest >> 1) & 1));
        put_bit(d, v22_descramble(&d->ds, nearest & 1));
    }
}

static void half_baud(v22dem *d, double sr, double si)
{
    double zr, zi, tr, ti;
    int nearest, raw = 0, bits = 0, prev_training, prev_sixteen;
    i32 prev_neg;
    d->eqbr[d->eq_step] = (float)sr;
    d->eqbi[d->eq_step] = (float)si;
    if (++d->eq_step >= V22_EQ_LEN) d->eq_step = 0;
    d->baud_phase ^= 1;
    if (d->baud_phase) return;
    symbol_sync(d);
    eq_get(d, &zr, &zi);
    prev_training = d->training; prev_neg = d->neg_rate; prev_sixteen = d->sixteen;
    if (d->sixteen) {
        i32 re = sm_toi32(zr + 3.0), im = sm_toi32(zi + 3.0);
        if (re > 5) re = 5; else if (re < 0) re = 0;
        if (im > 5) im = 5; else if (im < 0) im = 0;
        nearest = SPACE_MAP[re][im];
    } else {
        double r = zr * ROT_RE - zi * ROT_IM, i = zr * ROT_IM + zi * ROT_RE;
        nearest = 0x01;
        if (r < 0) nearest |= 0x04;
        if (i < 0) { nearest ^= 0x04; nearest |= 0x08; }
    }
    tr = CONST_RE[nearest]; ti = CONST_IM[nearest];
    d->symbols_seen++;
    switch (d->training) {
    case RXT_NORMAL:
        if (!d->rt_hunt) {
            double er, ei;
            track_carrier(d, zr, zi, tr, ti);
            tune_eq(d, zr, zi, tr, ti);
            er = zr - tr; ei = zi - ti;
            d->err_long += (er * er + ei * ei - d->err_long) / ERR_LONG_BAUDS;
        }
        if (d->rt_hunt) {
            /* hunting S1 with the equaliser reset: differential phase alone */
            double dd = atan2(zi * d->prev_re - zr * d->prev_im, zr * d->prev_re + zi * d->prev_im);
            raw = PHASE_STEPS_RX[IROUND(dd / (SM_PI / 2)) & 3];
        } else raw = PHASE_STEPS_RX[((nearest >> 2) - (d->cstate >> 2)) & 3];
        d->prev_re = zr; d->prev_im = zi;
        if (s1_retrain(d, raw)) break;
        if (d->rt_hunt || d->s1_repeats >= S1_CLAMP_BAUDS) d->cstate = nearest;
        else decode_baud_put(d, nearest);
        break;
    case RXT_SYMBOL_ACQ:
        if (++d->tcount >= 40) {
            d->gstep = G_NORMAL;
            d->repeats = 0;
            d->training = d->calling ? RXT_UNSCR_ONES : RXT_SCR_ONES_1200;
            if (d->neg_rate != 2400) d->neg_rate = 1200;
        } else if (d->tcount == 30) d->gstep = G_COARSE;
        break;
    case RXT_UNSCR_ONES:
        track_carrier(d, zr, zi, tr, ti);
        raw = PHASE_STEPS_RX[((nearest >> 2) - (d->cstate >> 2)) & 3];
        d->cstate = nearest;
        if (raw != d->last_raw) d->repeats = 0; else d->repeats++;
        if (++d->tcount == MS_TO_SYM(155 + 456)) {
            d->repeats = 0;
            d->tcount = 0;
            d->training = RXT_UNSCR_ONES_SUST;
        }
        break;
    case RXT_UNSCR_ONES_SUST:
        track_carrier(d, zr, zi, tr, ti);
        raw = PHASE_STEPS_RX[((nearest >> 2) - (d->cstate >> 2)) & 3];
        d->cstate = nearest;
        if (raw != d->last_raw) { d->tcount = 0; d->training = RXT_SCR_ONES_1200; d->repeats = 0; }
        break;
    case RXT_SCR_ONES_1200:
        track_carrier(d, zr, zi, tr, ti);
        tune_eq(d, zr, zi, tr, ti);
        raw = decode_baud(d, nearest, &bits);
        d->tcount++;
        if (d->neg_rate == 1200) {
            if ((d->last_raw ^ raw) == 0x3) d->repeats++;
            else {
                if (d->repeats >= 15 && (d->last_raw == 0x3 || d->last_raw == 0x0) && d->bit_rate == 2400)
                    d->neg_rate = 2400;
                d->repeats = 0;
            }
            if (d->tcount >= MS_TO_SYM(270)) {
                if (d->calling) { d->training = RXT_NORMAL; d->ctrack_i = TRACK_I_NORMAL; }
                else { d->training = RXT_SCR_ONES_1200_SUST; d->tcount = 0; }
            }
        } else if (d->rt_armed && s1_retrain(d, raw)) {
            break;
        } else if (d->calling) {
            if (d->tcount >= MS_TO_SYM(100 + 450)) {
                d->sixteen = 1; d->training = RXT_WAIT_SCR_ONES_2400; d->repeats = 0;
                d->ctrack_i = TRACK_I_NORMAL;
            }
        } else if (d->tcount >= MS_TO_SYM(450)) {
            d->sixteen = 1; d->training = RXT_WAIT_SCR_ONES_2400; d->repeats = 0;
        }
        break;
    case RXT_SCR_ONES_1200_SUST:
        track_carrier(d, zr, zi, tr, ti);
        tune_eq(d, zr, zi, tr, ti);
        decode_baud_put(d, nearest);
        if (++d->tcount > MS_TO_SYM(270 + 765)) {
            int k, n = d->nheld;
            d->training = RXT_NORMAL;
            d->nheld = 0;
            for (k = 0; k < n; k++) if (d->on_byte) d->on_byte(d->ctx, d->held[k]);
        }
        break;
    case RXT_WAIT_SCR_ONES_2400:
        track_carrier(d, zr, zi, tr, ti);
        tune_eq(d, zr, zi, tr, ti);
        raw = decode_baud(d, nearest, &bits);
        if (d->rt_armed && s1_retrain(d, raw)) break;
        if (bits == 0xF) { if (++d->repeats >= 9) d->training = RXT_NORMAL; }
        else d->repeats = 0;
        break;
    default:
        break;
    }
    d->last_raw = raw;
    if (d->neg_rate != prev_neg) emit(d, DEV_RATE, d->neg_rate);
    if (d->sixteen != prev_sixteen) emit(d, DEV_SIXTEEN, d->sixteen);
    if (d->training != prev_training && d->training == RXT_NORMAL) emit(d, DEV_TRAINED, d->neg_rate);
}

static void soft_carrier_down(v22dem *d)
{
    if (d->signal_present) emit(d, DEV_CARRIER_DOWN, 0);
    d->signal_present = 0;
    v22_scr_reset(&d->ds);
    d->eq_step = 0; d->eq_put_step = 20 - 1;
    d->cphase = 0; d->crate = d->cbase;
    d->ctrack_i = d->calling ? TRACK_I_CALLER : TRACK_I_ANSWERER;
    d->agc = AGC_INITIAL;
    d->gint = 0; d->gstep = G_INITIAL; d->total_corr = 0; d->baud_phase = 0;
    d->training = RXT_SYMBOL_ACQ; d->tcount = 0; d->repeats = 0;
    d->last_raw = 0; d->cstate = 0; d->sixteen = 0; d->neg_rate = 1200;
    d->rt_hunt = 0;
    d->ustate = 0; d->ubyte = 0; d->ucount = 0;
    eq_reset(d);
}

void v22dem_process(v22dem *d, const float *x, i32 n)
{
    static double on_power = -1, off_power;
    const double *center = d->rrc_re[6];
    i32 i;
    if (on_power < 0) { on_power = power_at(-43); off_power = power_at(-48); }
    for (i = 0; i < n; i++) {
        double ii = 0, power;
        int p, k;
        d->total++;
        d->rrc[d->rrc_step] = (float)(x[i] * RX_AMP_SCALE);
        if (++d->rrc_step >= V22_RRC_STEPS) d->rrc_step = 0;
        p = d->rrc_step;
        for (k = 0; k < V22_RRC_STEPS; k++) {
            ii += (double)d->rrc[p] * center[k];
            if (++p >= V22_RRC_STEPS) p = 0;
        }
        d->pm += (double)(sm_toi32(ii * ii - d->pm) >> PM_SHIFT);
        power = d->pm;
        d->mag_s = sqrt(power) / RX_AMP_SCALE;
        d->mag_l += (d->mag_s - d->mag_l) / 160;
        if (d->signal_present) {
            if (power >= off_power) d->low_run = 0;
            else if (++d->low_run >= CARRIER_OFF_HOLD) {      /* 3.2: 40 ms below the off level */
                d->low_run = 0;
                soft_carrier_down(d);
                continue;
            }
        } else {
            if (power < on_power) continue;
            d->signal_present = 1;
            d->low_run = 0;
            emit(d, DEV_CARRIER_UP, 0);
        }
        if (d->training == RXT_PARKED) continue;
        d->eq_put_step -= V22_RRC_SETS;
        if (d->eq_put_step <= 0) {
            const double *rc, *ic;
            double fii = 0, fqq = 0, sr, si, cs, sn;
            i32 step;
            if (d->training == RXT_SYMBOL_ACQ) {
                double root = sqrt(power);
                if (root < 1) root = 1;
                d->agc = AGC_NUM / root;
            }
            step = -d->eq_put_step;
            if (step > V22_RRC_SETS - 1) step = V22_RRC_SETS - 1;
            rc = d->rrc_re[step]; ic = d->rrc_im[step];
            p = d->rrc_step;
            for (k = 0; k < V22_RRC_STEPS; k++) {
                double v = d->rrc[p];
                fii += v * rc[k];
                fqq += v * ic[k];
                if (++p >= V22_RRC_STEPS) p = 0;
            }
            sr = fii * d->agc; si = fqq * d->agc;
            cs = cos(d->cphase); sn = sin(d->cphase);
            d->eq_put_step += EQ_STEP_HALF_BAUD;
            half_baud(d, sr * cs - si * sn, -sr * sn - si * cs);
        }
        d->cphase += d->crate;
        if (d->cphase >= TWO_PI) d->cphase -= TWO_PI;
        else if (d->cphase < 0) d->cphase += TWO_PI;
    }
}
