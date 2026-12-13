/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * C port of SynthLink's protocols/V22.js: the V.22 / V.22bis QAM modulator
 * and the two start-up procedures (V.22bis 6.3), with V.22bis's retrain (6.4).
 * The demodulator is in v22dem.c.
 */
#include "v22.h"

/* ============================ QAMModulator ================================ */
#define RRC_BETA 0.75
#define RRC_SPAN 6
#define RRC_TAPS 80                   /* Math.round(6 * SPS) */
#define PEAK_TARGET 0.32
#define GUARD_DB (-6.0)

enum { MODE_DATA, MODE_UNSCR_ONES, MODE_DIBIT00, MODE_DIBIT11, MODE_ALT, MODE_SCR_ONES };

typedef struct {
    int bps, guard_on;
    v22_scr scr;
    sm_uart q;                         /* start, eight data, two stop bits */
    int quadrant, bypass, forced; i32 altn;
    int si[16], sq[16]; double sstart[16]; int nsym;
    i32 counter; double next_at;
    double cphase, cinc, gphase, ginc, amp_data, amp_guard;
    const sm_bitlink *link;
} v22mod;

static double rrc_gain(void)
{
    /* the peak tap, as the Float32Array that held it rounded it */
    return fabs((double)(float)v22_rrc_impulse(0, RRC_BETA));
}

static void mod_init(v22mod *m, int carrier, int guard)
{
    double adj, raw_peak, data_rms;
    memset(m, 0, sizeof *m);
    m->bps = 2; m->guard_on = guard;
    sm_uart_init(&m->q, 11);
    m->cinc = TWO_PI * carrier / SR;
    m->ginc = TWO_PI * V22_GUARD_FREQ / SR;
    adj = guard ? sm_pow(10, -1.0 / 20) : 1;
    raw_peak = 3 * SQRT2 * rrc_gain();
    m->amp_data = (PEAK_TARGET * adj) / raw_peak;
    data_rms = PEAK_TARGET * adj * 0.45;
    m->amp_guard = data_rms * sm_pow(10, GUARD_DB / 20) * SQRT2;
}

static void mod_set_mode(v22mod *m, int mode)
{
    sm_uart_clear(&m->q);
    m->forced = mode;
    m->bypass = mode == MODE_UNSCR_ONES || mode == MODE_DIBIT00 || mode == MODE_DIBIT11 || mode == MODE_ALT;
    if (mode == MODE_ALT) m->altn = 0;
}

static void mod_set_bps(v22mod *m, int bps) { m->bps = bps; sm_uart_clear(&m->q); }

static int raw_bit(v22mod *m)
{
    int b;
    switch (m->forced) {
    case MODE_UNSCR_ONES: case MODE_DIBIT11: case MODE_SCR_ONES: return 1;
    case MODE_DIBIT00: return 0;
    case MODE_ALT: b = (int)((m->altn >> 1) & 1); m->altn++; return b;
    default: break;
    }
    if (m->link) return m->link->next_bit(m->link->ctx);      /* V.42's synchronous stream */
    b = sm_uart_next(&m->q);
    return b < 0 ? 1 : b;
}

static void next_symbol(v22mod *m, double start)
{
    static const int QI[4] = { 1, 3, 1, 3 }, QQ[4] = { 1, 1, 3, 3 };
    static const int DQ[4] = { 1, 0, 2, 3 };       /* Table 1: 00 +90, 01 0, 10 +180, 11 +270 */
    int bits[4] = { 0, 0, 0, 0 }, b, i, q, t, mi;
    for (b = 0; b < m->bps; b++) {
        int r = raw_bit(m);
        bits[b] = m->bypass ? r : v22_scramble(&m->scr, r);
    }
    m->quadrant = (m->quadrant + DQ[(bits[0] << 1) | bits[1]]) % 4;
    mi = m->bps == 2 ? 1 : (bits[2] << 1) | bits[3];
    i = QI[mi]; q = QQ[mi];
    switch (m->quadrant) {
    case 1: t = -q; q = i; i = t; break;
    case 2: i = -i; q = -q; break;
    case 3: t = q; q = -i; i = t; break;
    default: break;
    }
    if (m->nsym == 16) {                    /* cannot happen: the span holds seven */
        memmove(m->si, m->si + 1, sizeof(int) * 15); memmove(m->sq, m->sq + 1, sizeof(int) * 15);
        memmove(m->sstart, m->sstart + 1, sizeof(double) * 15); m->nsym--;
    }
    m->si[m->nsym] = i; m->sq[m->nsym] = q; m->sstart[m->nsym] = start; m->nsym++;
    while (m->nsym > 0 && m->sstart[0] < start - RRC_TAPS) {
        memmove(m->si, m->si + 1, sizeof(int) * (size_t)(m->nsym - 1));
        memmove(m->sq, m->sq + 1, sizeof(int) * (size_t)(m->nsym - 1));
        memmove(m->sstart, m->sstart + 1, sizeof(double) * (size_t)(m->nsym - 1));
        m->nsym--;
    }
}

static void mod_generate(v22mod *m, float *out, i32 n)
{
    i32 k;
    int s;
    for (k = 0; k < n; k++) {
        double abs_s = m->counter, bi = 0, bq = 0, sample;
        while (abs_s >= m->next_at) { next_symbol(m, m->next_at); m->next_at += V22_SPS; }
        for (s = 0; s < m->nsym; s++) {
            double t = (abs_s - (m->sstart[s] + (RRC_SPAN / 2) * V22_SPS)) / V22_SPS, h;
            if (fabs(t) > RRC_SPAN / 2) continue;
            h = v22_rrc_impulse(t, RRC_BETA);
            bi += m->si[s] * h;
            bq += m->sq[s] * h;
        }
        sample = m->amp_data * (bi * cos(m->cphase) - bq * sin(m->cphase));
        if (m->guard_on) {
            sample += m->amp_guard * cos(m->gphase);
            m->gphase += m->ginc;
            if (m->gphase > TWO_PI) m->gphase -= TWO_PI;
        }
        m->cphase += m->cinc;
        if (m->cphase > TWO_PI) m->cphase -= TWO_PI;
        out[k] = (float)sample;
        m->counter++;
    }
}

static i32 mod_pending(const v22mod *m) { return (sm_uart_bits(&m->q) + 10) / 11; }

/* ============================ shared detection ============================ */
#define MAG_AT_LINE 0.057
#define REMOTE_DETECT_SAMPLES 3200            /* 400 ms */
#define HANDSHAKE_TIMEOUT_MS 8000.0
#define USB1_RATIO 4.0
#define USB1_WINDOWS 8
#define SCR_WINDOWS 14
#define RX_HOLD_MAX 64
#define WIN 160

static double remote_mag_threshold(void) { return MAG_AT_LINE * sm_pow(10, (-46 + 10.9) / 20); }
static double at43(double x) { return x * sm_pow(10, -33.0 / 20); }
#define USB1_MIN (at43(0.0854))
#define S1_CARRIER_AT_43 (at43(0.0702))
#define V22_EPS (S1_CARRIER_AT_43 / 10)

static double goertzel_mag(const float *x, i32 n, double f)
{
    double c = 2 * cos(TWO_PI * f / SR), s1 = 0, s2 = 0, nw;
    i32 i;
    for (i = 0; i < n; i++) { nw = x[i] + c * s1 - s2; s2 = s1; s1 = nw; }
    return sqrt(s1 * s1 + s2 * s2 - c * s1 * s2) / n;
}

static double timeout_ms(const sm_config *cfg, int answer)
{
    return answer ? HANDSHAKE_TIMEOUT_MS : SM_MAX(HANDSHAKE_TIMEOUT_MS, cfg->listen_window_ms);
}

/* ============================ V22 and V22bis ============================== */
enum {
    PH_INIT, PH_CALL_SILENT, PH_CALL_PAUSE, PH_CALL_SB1, PH_USB1, PH_SB1,
    PH_INITIAL_TIMED_SILENCE, PH_CALL_S11, PH_U11, PH_U0011, PH_TIMED_S11, PH_S1111, PH_DATA
};

typedef struct {
    sm_proto base;
    int bis, answer;
    double rx_carrier;
    v22mod mod;
    v22dem dem;
    u8 held[RX_HOLD_MAX]; int nheld;
    int phase; i32 phase_samples, total_samples, above;
    int remote, listening_sent, v8_agreed;
    double carrier_e, ghost_e, fsk_e;
    float win[WIN]; int fill;
    int usb1_run, scr_run;
    int has_c109; i32 c109_at;              /* V22's circuit 109 (scrambled 1 heard) */
    /* V22bis */
    i32 neg_bps;
    int s1_run, s1_detected;
    int has_c112; i32 c112_at;
    int advancing, fresh;
    int rt_on, rt_tries; i32 rt_sent;
    int rt_failed; i32 data_samples, loss_samples;
    i32 retrains;
    const char *lost;
} v22p;

static void emit_remote(v22p *p, double rms)
{
    sm_pevent e;
    memset(&e, 0, sizeof e);
    e.type = PEV_REMOTE; e.rms = rms;
    sm_proto_emit(&p->base, &e);
}

static void emit_held(v22p *p)
{
    int k, n = p->nheld;
    u8 tmp[RX_HOLD_MAX];
    memcpy(tmp, p->held, (size_t)n);
    p->nheld = 0;
    for (k = 0; k < n; k++) sm_proto_emit_data(&p->base, tmp + k, 1);
}

static void on_byte(void *ctx, int b)
{
    v22p *p = (v22p *)ctx;
    u8 c = (u8)b;
    if (p->phase == PH_DATA) sm_proto_emit_data(&p->base, &c, 1);
    else if (p->nheld < RX_HOLD_MAX) p->held[p->nheld++] = c;
}

/* ---- V22 ------------------------------------------------------------------- */
static void v22_enter(v22p *p, int phase)
{
    p->phase = phase;
    p->phase_samples = 0;
    switch (phase) {
    case PH_CALL_SILENT: mod_set_mode(&p->mod, MODE_UNSCR_ONES); break;     /* sent as silence */
    case PH_CALL_PAUSE:
        mod_set_mode(&p->mod, MODE_UNSCR_ONES);
        v22dem_reset(&p->dem);
        p->nheld = 0;
        break;
    case PH_CALL_SB1: mod_set_mode(&p->mod, MODE_SCR_ONES); break;
    case PH_USB1:
        mod_set_mode(&p->mod, MODE_UNSCR_ONES);
        if (!p->listening_sent) { p->listening_sent = 1; sm_proto_emit_simple(&p->base, PEV_LISTENING); }
        break;
    case PH_SB1: mod_set_mode(&p->mod, MODE_SCR_ONES); break;
    case PH_DATA: {
        sm_pevent e;
        mod_set_mode(&p->mod, MODE_DATA);
        memset(&e, 0, sizeof e);
        e.type = PEV_READY; e.bps = 1200; e.remote = p->remote;
        sm_proto_emit(&p->base, &e);
        emit_held(p);
        break;
    }
    default: break;
    }
}

static void v22_advance(v22p *p, i32 n)
{
    if (p->phase == PH_INIT) { v22_enter(p, p->answer ? PH_USB1 : PH_CALL_SILENT); return; }
    if (p->phase == PH_DATA) return;
    p->phase_samples += n;
    p->total_samples += n;
    if (!p->remote && p->total_samples * 1000.0 / SR >= timeout_ms(p->base.cfg, p->answer)) {
        v22_enter(p, PH_DATA);
        return;
    }
    switch (p->phase) {
    case PH_CALL_PAUSE: if (p->phase_samples >= 456 * 8) v22_enter(p, PH_CALL_SB1); return;
    case PH_CALL_SB1:
        if (p->has_c109 && p->total_samples - p->c109_at >= 765 * 8) v22_enter(p, PH_DATA);
        return;
    case PH_USB1: if (p->remote) v22_enter(p, PH_SB1); return;
    case PH_SB1: if (p->phase_samples >= 765 * 8) v22_enter(p, PH_DATA); return;
    default: return;
    }
}

static void energies(v22p *p, const float *x, i32 n)
{
    p->carrier_e = p->carrier_e * 0.8 + goertzel_mag(x, n, p->rx_carrier) * 0.2;
    p->ghost_e = p->ghost_e * 0.8 + goertzel_mag(x, n, 1800) * 0.2;
    if (p->bis) p->fsk_e = p->fsk_e * 0.8 + goertzel_mag(x, n, 1270) * 0.2;
}

static void track_rx(v22p *p, const float *x, i32 n)
{
    double mag = p->dem.mag_l;
    int spectral, mag_ok, not_b103;
    energies(p, x, n);
    spectral = p->v8_agreed || p->base.cfg->v22_mag_only_detect ? 1 : p->carrier_e > 3 * (p->ghost_e + V22_EPS);
    mag_ok = mag > remote_mag_threshold();
    not_b103 = !p->bis || p->fsk_e <= 4 * p->carrier_e + 0.002;   /* Bell 103's mark is not V.22bis */
    if (mag_ok && spectral && not_b103) {
        p->above += n;
        if (!p->remote && p->above >= REMOTE_DETECT_SAMPLES) { p->remote = 1; emit_remote(p, mag); }
    } else p->above = 0;
}

/* one 20 ms window: unscrambled binary 1 (a tone at the carrier less 150 Hz)? */
static int usb1_window(v22p *p)
{
    double rx = p->rx_carrier;
    double line = goertzel_mag(p->win, WIN, rx - V22_BAUD / 4);
    double rest = goertzel_mag(p->win, WIN, rx) + goertzel_mag(p->win, WIN, 2100) + goertzel_mag(p->win, WIN, rx + V22_BAUD / 4);
    return line > USB1_MIN && line > USB1_RATIO * (rest + V22_EPS);
}

static void v22_call_detectors(v22p *p, const float *x, i32 n)
{
    i32 i;
    if (p->phase != PH_CALL_SILENT && !(p->phase == PH_CALL_SB1 && !p->has_c109)) return;
    for (i = 0; i < n; i++) {
        int usb1;
        p->win[p->fill++] = x[i];
        if (p->fill < WIN) continue;
        p->fill = 0;
        usb1 = usb1_window(p);
        if (p->phase == PH_CALL_SILENT) {
            p->usb1_run = usb1 ? p->usb1_run + 1 : 0;
            if (p->usb1_run >= USB1_WINDOWS) {
                if (!p->remote) { p->remote = 1; emit_remote(p, p->dem.mag_s); }
                v22_enter(p, PH_CALL_PAUSE);
                return;
            }
        } else {
            int present = p->dem.mag_l > remote_mag_threshold();
            p->scr_run = (present && !usb1) ? p->scr_run + 1 : 0;
            if (p->scr_run >= SCR_WINDOWS) { p->has_c109 = 1; p->c109_at = p->total_samples; return; }
        }
    }
}

/* ---- V22bis -------------------------------------------------------------- */
#define S1_RATIO 2.0
#define S1_RUN_LEN 4
#define RT_ANSWER_MS 1200
#define RT_SYNC_MS 2000
#define RT_MAX_TRIES 10
#define RT_LOSS_ERR 0.49
#define RT_LOSS_MS 1000
#define RT_HOLD_MS 2000
#define MS(t) ((i32)(t) * 8)

static void bis_enter(v22p *p, int phase);

static void rt_clear(v22p *p)
{
    p->rt_on = 0; p->rt_tries = 0; p->rt_sent = 0;
    p->dem.rt_armed = 0;
    p->rt_failed = 0;
    p->data_samples = 0; p->loss_samples = 0;
}

static void send_retrain(v22p *p, int lost)
{
    int tries = p->rt_on ? p->rt_tries : 0;
    if (tries >= RT_MAX_TRIES) { p->rt_failed = 1; p->lost = "retrain failed"; return; }
    if (!p->rt_on) p->nheld = 0;
    p->rt_on = 1; p->rt_tries = tries + 1; p->rt_sent = p->total_samples;
    p->dem.rt_armed = 1;
    p->has_c112 = 0;
    if (lost || p->dem.training != RXT_NORMAL) v22dem_retrain_rx(&p->dem);
    bis_enter(p, PH_U0011);
}

static void on_retrain_s1(v22p *p)
{
    int answered;
    if (p->neg_bps != 2400 || p->rt_failed) return;
    if (p->phase != PH_DATA && !p->rt_on) return;
    answered = p->rt_on && p->total_samples - p->rt_sent <= MS(100 + RT_ANSWER_MS);
    if (!p->rt_on) { p->nheld = 0; p->rt_on = 1; p->rt_tries = 0; p->rt_sent = 0; p->dem.rt_armed = 1; }
    if (!answered) { p->rt_sent = p->total_samples; bis_enter(p, PH_U0011); }
    p->has_c112 = 1; p->c112_at = p->total_samples;
}

static void watch_loss(v22p *p, i32 n)
{
    p->data_samples += n;
    if (p->neg_bps != 2400 || p->data_samples < MS(RT_HOLD_MS)) return;
    if (p->dem.signal_present && (p->dem.err_long > RT_LOSS_ERR || p->dem.training != RXT_NORMAL)) {
        if ((p->loss_samples += n) >= MS(RT_LOSS_MS)) send_retrain(p, 1);
    } else p->loss_samples = 0;
}

static void s1_heard_common(v22p *p)
{
    p->s1_detected = 1;
    p->neg_bps = 2400;
    p->dem.neg_rate = 2400;
    p->dem.repeats = 0;
    if (p->dem.training == RXT_SCR_ONES_1200_SUST) { p->dem.training = RXT_SCR_ONES_1200; p->dem.tcount = 0; }
    if (!p->remote) { p->remote = 1; emit_remote(p, p->dem.mag_s); }
}

static void on_s1_detected(v22p *p)
{
    if (p->s1_detected) return;
    if (!p->answer && (p->phase == PH_CALL_S11 || p->phase == PH_U0011)) {
        s1_heard_common(p);
        p->has_c112 = 1; p->c112_at = p->total_samples + 160;   /* 20 ms */
        return;
    }
    if (p->phase != PH_U11) return;
    s1_heard_common(p);
    bis_enter(p, PH_U0011);
}

static void bis_enter(v22p *p, int phase)
{
    sm_uart held;
    int keep = p->rt_on;                      /* a retrain keeps the DTE's data */
    p->phase = phase;
    p->phase_samples = 0;
    p->fresh = !p->advancing;
    if (keep) { held = p->mod.q; sm_uart_init(&p->mod.q, 11); }
    switch (phase) {
    case PH_CALL_SILENT: mod_set_bps(&p->mod, 2); mod_set_mode(&p->mod, MODE_UNSCR_ONES); break;
    case PH_CALL_PAUSE:
        mod_set_bps(&p->mod, 2); mod_set_mode(&p->mod, MODE_UNSCR_ONES);
        v22dem_reset(&p->dem);
        p->nheld = 0;
        break;
    case PH_CALL_S11: mod_set_bps(&p->mod, 2); mod_set_mode(&p->mod, MODE_SCR_ONES); break;
    case PH_INITIAL_TIMED_SILENCE: mod_set_bps(&p->mod, 2); mod_set_mode(&p->mod, MODE_UNSCR_ONES); break;
    case PH_U11:
        mod_set_bps(&p->mod, 2); mod_set_mode(&p->mod, MODE_UNSCR_ONES);
        if (!p->listening_sent) { p->listening_sent = 1; sm_proto_emit_simple(&p->base, PEV_LISTENING); }
        break;
    case PH_U0011: mod_set_bps(&p->mod, 2); mod_set_mode(&p->mod, MODE_ALT); break;
    case PH_TIMED_S11: mod_set_bps(&p->mod, 2); mod_set_mode(&p->mod, MODE_SCR_ONES); break;
    case PH_S1111: mod_set_bps(&p->mod, 4); mod_set_mode(&p->mod, MODE_SCR_ONES); break;
    case PH_DATA: {
        sm_pevent e;
        mod_set_bps(&p->mod, p->neg_bps == 2400 ? 4 : 2);
        mod_set_mode(&p->mod, MODE_DATA);
        if (keep) { sm_uart_free(&p->mod.q); p->mod.q = held; }
        memset(&e, 0, sizeof e);
        if (p->rt_on) {
            p->retrains++;
            rt_clear(p);
            e.type = PEV_RETRAINED; e.bps = p->neg_bps; e.remote = -1;
        } else {
            e.type = PEV_READY; e.bps = p->neg_bps; e.remote = p->remote;
        }
        sm_proto_emit(&p->base, &e);
        emit_held(p);
        return;
    }
    default: break;
    }
    if (keep) { sm_uart_free(&p->mod.q); p->mod.q = held; }
}

static void bis_advance(v22p *p, i32 n)
{
    if (p->phase == PH_INIT) { bis_enter(p, p->answer ? PH_INITIAL_TIMED_SILENCE : PH_CALL_SILENT); return; }
    if (p->phase == PH_DATA || p->rt_failed) return;
    if (p->fresh) p->fresh = 0; else p->phase_samples += n;
    p->total_samples += n;
    if (p->rt_on) {
        i32 since = p->total_samples - (p->has_c112 ? p->c112_at : p->rt_sent);
        if (since > MS(p->has_c112 ? RT_SYNC_MS : 100 + RT_ANSWER_MS)) { send_retrain(p, 0); return; }
    }
    if (!p->remote && p->total_samples * 1000.0 / SR >= SM_MAX(HANDSHAKE_TIMEOUT_MS, timeout_ms(p->base.cfg, p->answer))) {
        p->neg_bps = 1200;
        bis_enter(p, PH_DATA);
        return;
    }
    switch (p->phase) {
    case PH_INITIAL_TIMED_SILENCE: if (p->phase_samples >= MS(75)) bis_enter(p, PH_U11); return;
    case PH_CALL_PAUSE: if (p->phase_samples >= MS(456)) bis_enter(p, PH_U0011); return;
    case PH_CALL_S11:
        if (p->has_c112 && p->total_samples - p->c112_at >= MS(600)) bis_enter(p, PH_S1111);
        return;
    case PH_U0011:
        if (p->phase_samples >= MS(100)) bis_enter(p, p->answer && !p->rt_on ? PH_TIMED_S11 : PH_CALL_S11);
        return;
    case PH_TIMED_S11:
        if (p->phase_samples >= MS(p->neg_bps == 2400 ? 656 : 765))
            bis_enter(p, p->neg_bps == 2400 ? PH_S1111 : PH_DATA);
        return;
    case PH_S1111: {
        int rx_done = !p->rt_on || (p->dem.training == RXT_NORMAL && !p->dem.rt_hunt);
        if (p->phase_samples >= MS(200) && rx_done) bis_enter(p, PH_DATA);
        return;
    }
    default: return;
    }
}

static void bis_s1_detector(v22p *p, const float *x, i32 n)
{
    int caller_listening = !p->answer && (p->phase == PH_U0011 || p->phase == PH_CALL_S11);
    double min_carrier = S1_CARRIER_AT_43 * sm_pow(10, -3.0 / 20);
    i32 i;
    if (p->phase != PH_U11 && !caller_listening) return;
    if (p->s1_detected) return;
    for (i = 0; i < n; i++) {
        p->win[p->fill++] = x[i];
        if (p->fill >= WIN) {
            double rx = p->rx_carrier;
            double m900 = goertzel_mag(p->win, WIN, rx - 300), m1500 = goertzel_mag(p->win, WIN, rx + 300);
            double m1050 = goertzel_mag(p->win, WIN, rx - 150), m1350 = goertzel_mag(p->win, WIN, rx + 150);
            double mc = goertzel_mag(p->win, WIN, rx);
            double ratio = ((m900 + m1500) / 2) / ((m1050 + m1350) / 2 + V22_EPS);
            if (ratio > S1_RATIO && mc > min_carrier) {
                if (++p->s1_run >= S1_RUN_LEN) { p->fill = 0; on_s1_detected(p); return; }
            } else p->s1_run = 0;
            p->fill = 0;
        }
    }
}

static void bis_usb1_detector(v22p *p, const float *x, i32 n)
{
    i32 i;
    if (p->phase != PH_CALL_SILENT) return;
    for (i = 0; i < n; i++) {
        p->win[p->fill++] = x[i];
        if (p->fill < WIN) continue;
        p->fill = 0;
        if (usb1_window(p)) {
            if (++p->usb1_run >= USB1_WINDOWS) {
                if (!p->remote) { p->remote = 1; emit_remote(p, p->dem.mag_s); }
                bis_enter(p, PH_CALL_PAUSE);
                return;
            }
        } else p->usb1_run = 0;
    }
}

static void dem_event(void *ctx, int type, i32 val)
{
    v22p *p = (v22p *)ctx;
    if (!p->bis) return;
    switch (type) {
    case DEV_RATE:
        if (val == 2400 && (p->phase == PH_U11 || p->phase == PH_CALL_S11 || (!p->answer && p->phase == PH_U0011)))
            on_s1_detected(p);
        break;
    case DEV_TRAINED:
        if (val == 1200 && p->phase == PH_U11) { p->neg_bps = 1200; bis_enter(p, PH_TIMED_S11); }
        if (val == 1200 && p->phase == PH_CALL_S11 && !p->s1_detected) { p->neg_bps = 1200; bis_enter(p, PH_TIMED_S11); }
        break;
    case DEV_RETRAIN_S1: on_retrain_s1(p); break;
    default: break;
    }
}

/* ---- the protocol object ----------------------------------------------------- */
static void vp_destroy(sm_proto *b) { v22p *p = (v22p *)b; sm_uart_free(&p->mod.q); free(p); }

static void vp_generate(sm_proto *b, float *out, i32 n)
{
    v22p *p = (v22p *)b;
    int silent;
    if (p->bis) {
        p->advancing = 1; bis_advance(p, n); p->advancing = 0;
        silent = p->phase == PH_INITIAL_TIMED_SILENCE || p->phase == PH_CALL_SILENT || p->phase == PH_CALL_PAUSE;
    } else {
        v22_advance(p, n);
        silent = p->phase == PH_CALL_SILENT || p->phase == PH_CALL_PAUSE;
    }
    mod_generate(&p->mod, out, n);
    if (silent) memset(out, 0, sizeof(float) * (size_t)n);
}

static void vp_receive(sm_proto *b, const float *x, i32 n)
{
    v22p *p = (v22p *)b;
    v22dem_process(&p->dem, x, n);
    if (p->bis) {
        if (p->phase == PH_DATA && !p->rt_on) watch_loss(p, n);
        track_rx(p, x, n);
        bis_s1_detector(p, x, n);
        bis_usb1_detector(p, x, n);
    } else {
        track_rx(p, x, n);
        v22_call_detectors(p, x, n);
    }
}

static void vp_write(sm_proto *b, const u8 *d, i32 n) { sm_uart_write(&((v22p *)b)->mod.q, d, n); }
static i32 vp_pending(sm_proto *b) { return mod_pending(&((v22p *)b)->mod); }
static int vp_carrier_on(sm_proto *b) { return ((v22p *)b)->dem.signal_present; }
static int vp_carrying(sm_proto *b) { return ((v22p *)b)->phase == PH_DATA; }
static const char *vp_lost(sm_proto *b) { return ((v22p *)b)->lost; }

static int vp_describe(sm_proto *b, sm_desc *d)
{
    v22p *p = (v22p *)b;
    const char *s = 0;
    switch (p->phase) {
    case PH_CALL_SILENT: s = "v22-listen"; break;
    case PH_CALL_PAUSE: case PH_INITIAL_TIMED_SILENCE: s = "v22-pause"; break;
    case PH_USB1: case PH_U11: s = "v22-usb1"; break;
    case PH_U0011: s = "v22-s1"; break;
    case PH_CALL_SB1: case PH_SB1: case PH_CALL_S11: case PH_TIMED_S11: s = "v22-sb1"; break;
    case PH_S1111: s = "v22-sb1-2400"; break;
    default: return 0;
    }
    d->phase = 3; d->signal = s;
    return 1;
}

static void vp_link(sm_proto *b, const sm_bitlink *l)
{
    v22p *p = (v22p *)b;
    p->mod.link = l; p->dem.link = l;
}

static void vp_v8(sm_proto *b, int v) { ((v22p *)b)->v8_agreed = !!v; }
static i32 vp_bps(sm_proto *b) { v22p *p = (v22p *)b; return p->bis ? p->neg_bps : 1200; }

static int vp_retrain(sm_proto *b)
{
    v22p *p = (v22p *)b;
    if (p->phase == PH_DATA && p->neg_bps == 2400 && !p->rt_on) { send_retrain(p, 0); return 1; }
    return 0;
}

static const sm_proto_ops v22_ops = {
    vp_destroy, vp_generate, vp_receive, vp_write, vp_pending,
    0, vp_carrier_on, 0, 0, 0, vp_describe, vp_link, vp_v8, 0, vp_bps, 0, 0, 0, 0
};
static const sm_proto_ops v22bis_ops = {
    vp_destroy, vp_generate, vp_receive, vp_write, vp_pending,
    0, vp_carrier_on, 0, vp_carrying, vp_lost, vp_describe, vp_link, vp_v8, 0, vp_bps, 0, 0, vp_retrain, 0
};

static sm_proto *vp_new(int bis, sm_role role, const sm_config *cfg)
{
    v22p *p = SM_NEW(v22p);
    int answer = role == SM_ANSWER;
    p->bis = bis; p->answer = answer;
    p->base.cfg = cfg;
    p->base.id = bis ? SM_V22BIS : SM_V22;
    p->base.ops = bis ? &v22bis_ops : &v22_ops;
    p->rx_carrier = answer ? V22_CARRIER_LOW : V22_CARRIER_HIGH;
    mod_init(&p->mod, answer ? V22_CARRIER_HIGH : V22_CARRIER_LOW, answer);
    v22dem_init(&p->dem, answer ? V22_CARRIER_LOW : V22_CARRIER_HIGH, bis ? 2400 : 1200);
    p->dem.on_byte = on_byte; p->dem.ev = dem_event; p->dem.ctx = p;
    p->phase = PH_INIT;
    p->neg_bps = 1200;
    rt_clear(p);
    return &p->base;
}

sm_proto *sm_v22_new(sm_role role, const sm_config *cfg) { return vp_new(0, role, cfg); }
sm_proto *sm_v22bis_new(sm_role role, const sm_config *cfg) { return vp_new(1, role, cfg); }
