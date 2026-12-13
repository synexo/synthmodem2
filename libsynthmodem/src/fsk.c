/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2003-2009 Steve Underwood <steveu@coppice.org>   (original C)
 * Copyright (C) 2026 Joseph Quinn                                 (JavaScript port)
 *
 * Derived from spandsp <https://github.com/freeswitch/spandsp>, src/fsk.c, which is
 * licensed under the GNU Lesser General Public License version 2.1.
 * The port covers the coherent demodulator ONLY.  The incoherent demodulator and
 * the modulator in this file are independently authored; the modulator follows
 * fsk_tx's fractional-accumulator approach, which is an approach and not a port.
 * Distributed here under the GNU General Public License version 3 or later, as
 * permitted by LGPL-2.1 section 3.  The original work remains LGPL-2.1 upstream.
 *
 * This program is free software: you can redistribute it and/or modify it under
 * the terms of the GNU General Public License as published by the Free Software
 * Foundation, either version 3 of the License, or (at your option) any later
 * version.  Distributed WITHOUT ANY WARRANTY; without even the implied warranty
 * of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.
 *
 * C port of vendor/src/dsp/protocols/FskCommon.js, V21.js, Bell103.js, V23.js.
 */
#include "fsk.h"

#define LVL_A 0.01   /* the coherent demodulator's per-tone level, per sample */

/* ---- biquads (Primitives.js BiquadFilter, RBJ) ------------------------------ */
static void bq_set(sm_biquad *f, double b0, double b1, double b2, double a0, double a1, double a2)
{
    f->b0 = b0 / a0; f->b1 = b1 / a0; f->b2 = b2 / a0; f->a1 = a1 / a0; f->a2 = a2 / a0;
    f->w1 = f->w2 = 0;
}
void sm_biquad_bandpass(sm_biquad *f, double fc, double q)
{
    double om = TWO_PI * fc / SR, sn = sin(om), cs = cos(om), al = sn / (2 * q);
    bq_set(f, al, 0, -al, 1 + al, -2 * cs, 1 - al);
}
void sm_biquad_lowpass(sm_biquad *f, double fc, double q)
{
    double om = TWO_PI * fc / SR, sn = sin(om), cs = cos(om), al = sn / (2 * q);
    double b0 = (1 - cs) / 2;
    bq_set(f, b0, 1 - cs, b0, 1 + al, -2 * cs, 1 - al);
}
void sm_biquad_highpass(sm_biquad *f, double fc, double q)
{
    double om = TWO_PI * fc / SR, sn = sin(om), cs = cos(om), al = sn / (2 * q);
    double b0 = (1 + cs) / 2;
    bq_set(f, b0, -(1 + cs), b0, 1 + al, -2 * cs, 1 - al);
}
double sm_biquad_run(sm_biquad *f, double x)
{
    double w = x - f->a1 * f->w1 - f->a2 * f->w2;
    double y = f->b0 * w + f->b1 * f->w1 + f->b2 * f->w2;
    f->w2 = f->w1; f->w1 = w;
    return y;
}

/* ---- modulator ------------------------------------------------------------- */
void sm_fskmod_init(sm_fskmod *m, double mark, double space, double baud, double amp)
{
    m->mark = mark; m->space = space; m->baud = baud; m->amp = amp;
    m->cur = mark; m->phase = 0;
    sm_bq_init(&m->bits);
    m->sps = (double)SR / baud; m->symphase = 0; m->left = 0;
}
void sm_fskmod_free(sm_fskmod *m) { sm_bq_free(&m->bits); }

void sm_fskmod_write(sm_fskmod *m, const u8 *bytes, i32 n)
{
    i32 i; int b;
    for (i = 0; i < n; i++) {
        sm_bq_push(&m->bits, 0);
        for (b = 0; b < 8; b++) sm_bq_push(&m->bits, (u8)((bytes[i] >> b) & 1));
        sm_bq_push(&m->bits, 1);
    }
}
void sm_fskmod_write_bits(sm_fskmod *m, const u8 *bits, i32 n)
{
    i32 i;
    for (i = 0; i < n; i++) sm_bq_push(&m->bits, (u8)(bits[i] & 1));
}
void sm_fskmod_generate(sm_fskmod *m, float *out, i32 n)
{
    i32 pos = 0, chunk, i;
    double inc;
    while (pos < n) {
        if (m->left <= 0) {
            int bit = m->bits.len > 0 ? sm_bq_shift(&m->bits) : 1;
            m->cur = bit == 1 ? m->mark : m->space;
            m->symphase += m->sps;
            m->left = IFLOOR(m->symphase);
            m->symphase -= m->left;
        }
        chunk = SM_MIN(m->left, n - pos);
        inc = TWO_PI * m->cur / SR;
        for (i = 0; i < chunk; i++) {
            out[pos + i] = (float)(m->amp * cos(m->phase));
            m->phase = fmod(m->phase + inc, TWO_PI);
        }
        m->left -= chunk;
        pos += chunk;
    }
}
i32 sm_fskmod_pending(const sm_fskmod *m) { return (m->bits.len + 9) / 10; }

/* ---- incoherent demodulator ------------------------------------------------- */
void sm_fskdem_init(sm_fskdem *d, double mark, double space, double baud, double q)
{
    double fast, slow;
    memset(d, 0, sizeof *d);
    d->mark = mark; d->space = space; d->baud = baud;
    sm_biquad_bandpass(&d->bpm, mark, q);
    sm_biquad_bandpass(&d->bps, space, q);
    fast = 1 - exp(-TWO_PI * (baud * 0.8) / SR);
    d->em.alpha = fast; d->es.alpha = fast;
    slow = 1 - exp(-TWO_PI * (baud / 2) / SR);
    d->sem.alpha = slow; d->ses.alpha = slow;
    d->sps = (double)SR / baud;
    d->cd_on = 0.0022; d->cd_off = 0.00176;
    d->hold_max = IROUND(SR * 0.010);
    d->warm_max = IROUND(SR * 0.012);
    d->last_bit = 1;
    d->stable_needed = 4;
}

void sm_fskdem_reset(sm_fskdem *d)
{
    sm_biquad_reset(&d->bpm); sm_biquad_reset(&d->bps);
    d->em.y = d->es.y = d->sem.y = d->ses.y = 0;
    d->cd = 0; d->hold = 0; d->warm = 0; d->stable = 0;
    d->timer = 0; d->bphase = 0; d->state = 0; d->nbits = 0; d->votes = 0; d->ones = 0;
}

static void dem_schedule(sm_fskdem *d, int initial, i32 offset)
{
    if (initial) d->bphase += d->sps / 2 + d->sps - offset;
    else d->bphase += d->sps;
    d->timer = IFLOOR(d->bphase);
    d->bphase -= d->timer;
    d->votes = 0; d->ones = 0;
}

void sm_fskdem_process(sm_fskdem *d, const float *xs, i32 n)
{
    i32 i;
    for (i = 0; i < n; i++) {
        double x = xs[i];
        double me = sm_lpf1_run(&d->em, fabs(sm_biquad_run(&d->bpm, x)));
        double se = sm_lpf1_run(&d->es, fabs(sm_biquad_run(&d->bps, x)));
        double sm = sm_lpf1_run(&d->sem, me);
        double ss = sm_lpf1_run(&d->ses, se);
        double top = sm + ss;
        int bit, edge;

        if (!d->cd && top > d->cd_on) {
            d->cd = 1; d->hold = d->hold_max; d->warm = d->warm_max;
            d->state = 0; d->stable = 0; d->nbits = 0;
        } else if (d->cd && top < d->cd_off) {
            if (d->hold > 0) d->hold--;
            else { d->cd = 0; d->warm = 0; d->state = 0; d->stable = 0; d->nbits = 0; }
        } else if (d->cd) {
            if (top >= d->cd_off) d->hold = d->hold_max;
        }

        if (!d->cd) continue;
        if (d->warm > 0) { d->warm--; continue; }

        bit = me > se ? 1 : 0;
        edge = bit != d->last_bit;
        d->last_bit = bit;

        if (d->state == 0) {
            if (bit == 0) {
                d->stable++;
                if (d->stable >= d->stable_needed) {
                    d->state = 1; d->nbits = 0; d->bphase = 0;
                    dem_schedule(d, 1, d->stable_needed);
                    d->stable = 0;
                }
            } else d->stable = 0;
            continue;
        }

        if (edge && d->votes == 0) {
            double err = d->timer - d->sps / 2;
            if (fabs(err) < d->sps * 0.35) d->timer -= IROUND(err / 2);
        }
        d->timer--;
        if (d->timer <= 1 && d->timer >= -1 && d->votes < 3) { d->ones += bit; d->votes++; }
        if (d->timer <= -1) {
            int decided = d->ones >= 2 ? 1 : 0;
            if (d->state == 1) {
                d->data[d->nbits] = decided;
                if (d->on_bit) d->on_bit(d->ctx, decided);
                if (++d->nbits == 8) d->state = 2;
                dem_schedule(d, 0, 0);
            } else {
                if (decided == 1) {
                    int byte = 0, b;
                    for (b = 0; b < 8; b++) byte |= d->data[b] << b;
                    if (d->on_byte) d->on_byte(d->ctx, byte);
                }
                d->state = 0; d->stable = 0; d->nbits = 0;
            }
        }
    }
}

/* ---- coherent demodulator (spandsp fsk.c port) ---------------------------- */
#define CD_ON_DBM0  (-44.0)
#define CD_OFF_DBM0 (-48.0)

static void rbj_bandpass(sm_rbj *f, double f0, double bw)
{
    double w = TWO_PI * f0 / SR, q = f0 / bw, al = sin(w) / (2 * q), a0 = 1 + al;
    f->b0 = al / a0; f->b2 = -al / a0; f->a1 = -2 * cos(w) / a0; f->a2 = (1 - al) / a0;
    f->x1 = f->x2 = f->y1 = f->y2 = 0;
}
static double rbj_run(sm_rbj *f, double x)
{
    double y = f->b0 * x + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;
    f->x2 = f->x1; f->x1 = x; f->y2 = f->y1; f->y1 = y;
    return y;
}
static double bp_gain2(const sm_rbj *fs, int nf, double f)
{
    double w = TWO_PI * f / SR, g = 1;
    int k;
    for (k = 0; k < nf; k++) {
        const sm_rbj *c = &fs[k];
        double nr = c->b0 + c->b2 * cos(2 * w), ni = -c->b2 * sin(2 * w);
        double dr = 1 + c->a1 * cos(w) + c->a2 * cos(2 * w), di = -c->a1 * sin(w) - c->a2 * sin(2 * w);
        g *= (nr * nr + ni * ni) / (dr * dr + di * di);
    }
    return g;
}

void sm_cfskdem_init(sm_cfskdem *d, double mark, double space, double baud)
{
    double f0, bw, g2, a, b, ron, roff;
    int j;
    memset(d, 0, sizeof *d);
    d->mark = mark; d->space = space; d->baud = baud;
    d->inc_m = TWO_PI * mark / SR;
    d->inc_s = TWO_PI * space / SR;
    d->win = (i32)SM_MAX(2, floor(SR / baud));
    for (j = 0; j < 2; j++) {
        d->wre[j] = SM_NEWN(double, d->win);
        d->wim[j] = SM_NEWN(double, d->win);
    }
    d->baud_inc = (i32)baud;
    d->vote_th = IFLOOR(SR * 0.8);
    d->sps_th = SR;
    d->seed = IFLOOR(SR * 0.5);
    f0 = sqrt(mark * space);
    bw = SM_MAX(200, 2 * fabs(mark - space));
    rbj_bandpass(&d->bp[0], f0, bw);
    rbj_bandpass(&d->bp[1], f0, bw);
    a = bp_gain2(d->bp, 2, mark); b = bp_gain2(d->bp, 2, space);
    g2 = SM_MIN(a, b);
    ron = sm_rms_at(CD_ON_DBM0); roff = sm_rms_at(CD_OFF_DBM0);
    d->on_pow = g2 * ron * ron;
    d->off_pow = g2 * roff * roff;
    d->palpha = 1 - exp(-1.0 / SM_MAX(64, d->win * 4));
    d->fpos = -2;
}

void sm_cfskdem_free(sm_cfskdem *d)
{
    int j;
    for (j = 0; j < 2; j++) { SM_FREE(d->wre[j]); SM_FREE(d->wim[j]); }
}

static void cfsk_frame_bit(sm_cfskdem *d, int bs)
{
    int bit;
    if (d->fpos == -2) {
        if (bs == 0) { d->bphase = d->seed; d->fpos = -1; d->finprog = 0; d->vote = 0; }
        return;
    }
    if (d->fpos == -1) {
        if (bs != 0) { d->fpos = -2; return; }
        d->bphase += d->baud_inc;
        if (d->bphase >= d->sps_th) { d->fpos = 0; d->vote = 0; d->bphase -= d->sps_th; }
        return;
    }
    d->bphase += d->baud_inc;
    if (d->bphase < d->vote_th) return;
    d->vote += bs ? 1 : -1;
    if (d->bphase < d->sps_th) return;
    bit = d->vote > 0 ? 1 : d->vote < 0 ? 0 : bs;
    if (d->fpos > 7) {
        if (bit == 1 && d->on_byte) d->on_byte(d->ctx, d->finprog & 0xff);
        d->fpos = -2; d->finprog = 0;
    } else {
        d->finprog |= bit << d->fpos;
        if (d->on_bit) d->on_bit(d->ctx, bit);
        d->fpos++;
    }
    d->bphase -= d->sps_th;
    d->vote = 0;
}

void sm_cfskdem_process(sm_cfskdem *d, const float *xs, i32 n)
{
    i32 wl = d->win, wp = d->wp, i;
    int j;
    for (i = 0; i < n; i++) {
        double x = xs[i], y, sm, ss;
        int bs;
        for (j = 0; j < 2; j++) {
            double ph = j == 0 ? d->ph_m : d->ph_s;
            double re = cos(ph) * x, im = sin(ph) * x;
            d->dre[j] -= d->wre[j][wp];
            d->dim[j] -= d->wim[j][wp];
            d->wre[j][wp] = re; d->wim[j][wp] = im;
            d->dre[j] += re; d->dim[j] += im;
        }
        d->ph_m += d->inc_m; d->ph_s += d->inc_s;
        if (d->ph_m >= TWO_PI) d->ph_m -= TWO_PI;
        if (d->ph_s >= TWO_PI) d->ph_s -= TWO_PI;

        y = rbj_run(&d->bp[1], rbj_run(&d->bp[0], x));
        d->pest += d->palpha * (y * y - d->pest);

        if (d->present > 0) {
            if (d->pest < d->off_pow) {
                if (--d->present <= 0) {
                    d->bphase = 0; d->fpos = -2; d->finprog = 0; d->vote = 0;
                    if (++wp >= wl) wp = 0;
                    continue;
                }
            } else d->present = 1;
        } else {
            if (d->pest < d->on_pow) { d->preroll = 0; if (++wp >= wl) wp = 0; continue; }
            if (d->preroll < (wl >> 1)) { d->preroll++; if (++wp >= wl) wp = 0; continue; }
            d->present = 1;
            d->lvl[0] = d->lvl[1] = 0;
            d->bphase = 0; d->fpos = -2; d->finprog = 0; d->vote = 0;
        }

        sm = d->dre[0] * d->dre[0] + d->dim[0] * d->dim[0];
        ss = d->dre[1] * d->dre[1] + d->dim[1] * d->dim[1];
        if (!d->lvl[0]) { double mx = SM_MAX(sm, ss); d->lvl[0] = d->lvl[1] = SM_MAX(mx, 1e-12); }
        bs = sm * d->lvl[1] > ss * d->lvl[0] ? 1 : 0;
        d->lvl[1 - bs] += LVL_A * ((bs ? sm : ss) - d->lvl[1 - bs]);
        cfsk_frame_bit(d, bs);
        if (++wp >= wl) wp = 0;
    }
    d->wp = wp;
}

/* ---- V.21 / Bell 103 / V.23 protocols -------------------------------------- */
void sm_v21mod_init(sm_fskmod *m, int channel)
{
    if (channel == 2) sm_fskmod_init(m, V21_CH2_MARK, V21_CH2_SPACE, 300, TONE_AMP);
    else sm_fskmod_init(m, V21_CH1_MARK, V21_CH1_SPACE, 300, TONE_AMP);
}
void sm_v21dem_init(sm_fskdem *d, int txchannel)
{
    if (txchannel == 2) sm_fskdem_init(d, V21_CH1_MARK, V21_CH1_SPACE, 300, 15);
    else sm_fskdem_init(d, V21_CH2_MARK, V21_CH2_SPACE, 300, 15);
}

#define MARK_WIN 160
#define MARK_WINDOWS 10
#define MARK_RATIO 3

enum { K_V21, K_B103, K_V23 };

typedef struct {
    sm_proto base;
    int kind;
    int answer;
    sm_fskmod mod;
    sm_fskdem dem;      /* V.21, Bell 103 */
    sm_cfskdem cdem;    /* V.23 */
    double rx_mark, rx_space, rx_other;  /* the mark tracker's tones */
    float win[MARK_WIN];
    i32 fill, run;
    int idle;
} fskp;

static void fp_byte(void *ctx, int byte)
{
    u8 b = (u8)byte;
    sm_proto_emit_data((sm_proto *)ctx, &b, 1);
}
static void fp_bit(void *ctx, int bit)
{
    sm_pevent e;
    memset(&e, 0, sizeof e);
    e.type = PEV_BIT; e.bit = bit;
    sm_proto_emit((sm_proto *)ctx, &e);
}

static double g_amp(const float *w, i32 n, double f)
{
    double c = 2 * cos(2 * SM_PI * f / 8000), s1 = 0, s2 = 0, nw;
    i32 j;
    for (j = 0; j < n; j++) { nw = w[j] + c * s1 - s2; s2 = s1; s1 = nw; }
    return sqrt(s1 * s1 + s2 * s2 - c * s1 * s2) / n;
}

static void track_mark(fskp *p, const float *xs, i32 n)
{
    i32 i;
    if (p->idle) return;
    if (p->kind == K_V23 && p->answer) return;
    for (i = 0; i < n; i++) {
        double m, other;
        p->win[p->fill++] = xs[i];
        if (p->fill < MARK_WIN) continue;
        p->fill = 0;
        m = g_amp(p->win, MARK_WIN, p->rx_mark);
        if (p->kind == K_V23) other = g_amp(p->win, MARK_WIN, p->rx_space);
        else other = g_amp(p->win, MARK_WIN, p->rx_space) + g_amp(p->win, MARK_WIN, p->rx_other);
        p->run = (m > 0.002 && m > MARK_RATIO * other) ? p->run + 1 : 0;
        if (p->run >= MARK_WINDOWS) { p->idle = 1; return; }
    }
}

static void fp_destroy(sm_proto *b)
{
    fskp *p = (fskp *)b;
    sm_fskmod_free(&p->mod);
    if (p->kind == K_V23) sm_cfskdem_free(&p->cdem);
    free(p);
}
static void fp_generate(sm_proto *b, float *out, i32 n) { sm_fskmod_generate(&((fskp *)b)->mod, out, n); }
static void fp_receive(sm_proto *b, const float *x, i32 n)
{
    fskp *p = (fskp *)b;
    if (p->kind == K_V23) sm_cfskdem_process(&p->cdem, x, n);
    else sm_fskdem_process(&p->dem, x, n);
    track_mark(p, x, n);
}
static void fp_write(sm_proto *b, const u8 *d, i32 n) { sm_fskmod_write(&((fskp *)b)->mod, d, n); }
static i32 fp_pending(sm_proto *b) { return sm_fskmod_pending(&((fskp *)b)->mod); }
static int fp_cd(sm_proto *b)
{
    fskp *p = (fskp *)b;
    return p->kind == K_V23 ? sm_cfskdem_cd(&p->cdem) : p->dem.cd;
}
static int fp_idle(sm_proto *b)
{
    fskp *p = (fskp *)b;
    if (p->kind == K_V23 && p->answer) return -1;
    return p->idle;
}
static int fp_describe(sm_proto *b, sm_desc *d)
{
    d->phase = 3; d->signal = "mark";
    (void)b;
    return 1;
}
static i32 fp_bps(sm_proto *b)
{
    fskp *p = (fskp *)b;
    return p->kind == K_V23 ? 1200 : 300;
}

static const sm_proto_ops fsk_ops = {
    fp_destroy, fp_generate, fp_receive, fp_write, fp_pending,
    fp_cd, fp_cd, fp_idle, 0, 0, fp_describe, 0, 0, 0, fp_bps, 0, 0, 0, 0
};
/* V.23 has no describe() */
static const sm_proto_ops v23_ops = {
    fp_destroy, fp_generate, fp_receive, fp_write, fp_pending,
    fp_cd, fp_cd, fp_idle, 0, 0, 0, 0, 0, 0, fp_bps, 0, 0, 0, 0
};

void sm_fskproto_write_bits(sm_proto *b, const u8 *bits, i32 n)
{
    sm_fskmod_write_bits(&((fskp *)b)->mod, bits, n);
}

static fskp *fp_new(int kind, sm_role role, const sm_config *cfg)
{
    fskp *p = SM_NEW(fskp);
    int ch2 = role == SM_ANSWER;
    p->kind = kind; p->answer = ch2;
    p->base.cfg = cfg;
    p->base.ops = kind == K_V23 ? &v23_ops : &fsk_ops;
    if (kind == K_V21) {
        p->base.id = SM_V21;
        sm_v21mod_init(&p->mod, ch2 ? 2 : 1);
        sm_v21dem_init(&p->dem, ch2 ? 2 : 1);
        p->rx_mark = ch2 ? V21_CH1_MARK : V21_CH2_MARK;
        p->rx_space = ch2 ? V21_CH1_SPACE : V21_CH2_SPACE;
        p->rx_other = 2100;
    } else if (kind == K_B103) {
        p->base.id = SM_BELL103;
        if (ch2) {
            sm_fskmod_init(&p->mod, 2225, 2025, 300, TONE_AMP);
            sm_fskdem_init(&p->dem, 1270, 1070, 300, 15);
            p->rx_mark = 1270; p->rx_space = 1070;
        } else {
            sm_fskmod_init(&p->mod, 1270, 1070, 300, TONE_AMP);
            sm_fskdem_init(&p->dem, 2225, 2025, 300, 15);
            p->rx_mark = 2225; p->rx_space = 2025;
        }
        p->rx_other = (p->rx_mark + p->rx_space) / 2;
    } else {
        p->base.id = SM_V23;
        if (ch2) {
            sm_fskmod_init(&p->mod, 1300, 2100, 1200, TONE_AMP);
            sm_cfskdem_init(&p->cdem, 390, 450, 75);
        } else {
            sm_fskmod_init(&p->mod, 390, 450, 75, TONE_AMP);
            sm_cfskdem_init(&p->cdem, 1300, 2100, 1200);
        }
        p->rx_mark = 1300; p->rx_space = 2100;
        p->cdem.on_byte = fp_byte; p->cdem.on_bit = fp_bit; p->cdem.ctx = p;
    }
    p->dem.on_byte = fp_byte; p->dem.on_bit = fp_bit; p->dem.ctx = p;
    return p;
}

sm_proto *sm_v21_new(sm_role role, const sm_config *cfg) { return &fp_new(K_V21, role, cfg)->base; }
sm_proto *sm_bell103_new(sm_role role, const sm_config *cfg) { return &fp_new(K_B103, role, cfg)->base; }
sm_proto *sm_v23_new(sm_role role, const sm_config *cfg) { return &fp_new(K_V23, role, cfg)->base; }
