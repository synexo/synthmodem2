/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2003-2009 Steve Underwood (original C, CoherentFskDemodulator)
 * Copyright (C) 2026 Joseph Quinn (JavaScript port and the rest)
 *
 * FSK: the UART-framed modulator, the incoherent demodulator (V.21, Bell 103)
 * and the coherent one after spandsp's fsk.c (V.23).  See NOTICE.
 */
#ifndef SM_FSK_H
#define SM_FSK_H
#include "smcore.h"

typedef struct { double b0, b1, b2, a1, a2, w1, w2; } sm_biquad;
void   sm_biquad_bandpass(sm_biquad *f, double fc, double q);
void   sm_biquad_lowpass(sm_biquad *f, double fc, double q);
void   sm_biquad_highpass(sm_biquad *f, double fc, double q);
double sm_biquad_run(sm_biquad *f, double x);
#define sm_biquad_reset(f) ((f)->w1 = (f)->w2 = 0)

typedef struct { double alpha, y; } sm_lpf1;
#define sm_lpf1_run(f, x) ((f)->y += (f)->alpha * ((x) - (f)->y))

typedef struct {
    double mark, space, baud, amp;
    double cur, phase;
    sm_bq  bits;
    double sps, symphase;
    i32    left;
} sm_fskmod;

void sm_fskmod_init(sm_fskmod *m, double mark, double space, double baud, double amp);
void sm_fskmod_free(sm_fskmod *m);
void sm_fskmod_write(sm_fskmod *m, const u8 *bytes, i32 n);
void sm_fskmod_write_bits(sm_fskmod *m, const u8 *bits, i32 n);
void sm_fskmod_generate(sm_fskmod *m, float *out, i32 n);
i32  sm_fskmod_pending(const sm_fskmod *m);
#define sm_fskmod_nbits(m) ((m)->bits.len)

typedef void (*sm_byte_fn)(void *ctx, int byte);
typedef void (*sm_bit_fn)(void *ctx, int bit);

typedef struct {
    double mark, space, baud;
    sm_biquad bpm, bps;
    sm_lpf1 em, es, sem, ses;
    double sps;
    double cd_on, cd_off;
    int cd;
    i32 hold, hold_max, warm, warm_max;
    int last_bit;
    i32 stable, stable_needed;
    i32 timer;
    double bphase;
    int state;            /* 0 IDLE, 1 DATA, 2 STOP */
    int data[8];
    int nbits;
    int votes, ones;
    sm_byte_fn on_byte; sm_bit_fn on_bit; void *ctx;
} sm_fskdem;

void sm_fskdem_init(sm_fskdem *d, double mark, double space, double baud, double q);
void sm_fskdem_process(sm_fskdem *d, const float *x, i32 n);
void sm_fskdem_reset(sm_fskdem *d);

typedef struct { double b0, b2, a1, a2, x1, x2, y1, y2; } sm_rbj;

typedef struct {
    double mark, space, baud;
    double ph_m, ph_s, inc_m, inc_s;
    i32 win;
    double *wre[2], *wim[2];
    double dre[2], dim[2];
    i32 wp;
    i32 baud_inc, vote_th, sps_th, seed;
    double lvl[2];
    sm_rbj bp[2];
    double on_pow, off_pow, palpha, pest;
    i32 present;
    i32 bphase;
    int fpos, finprog, vote;
    i32 preroll;
    sm_byte_fn on_byte; sm_bit_fn on_bit; void *ctx;
} sm_cfskdem;

void sm_cfskdem_init(sm_cfskdem *d, double mark, double space, double baud);
void sm_cfskdem_free(sm_cfskdem *d);
void sm_cfskdem_process(sm_cfskdem *d, const float *x, i32 n);
#define sm_cfskdem_cd(d) ((d)->present > 0)

/* V.21 frequencies by channel (1 calling, 2 answering) */
#define V21_CH1_MARK  980
#define V21_CH1_SPACE 1180
#define V21_CH2_MARK  1650
#define V21_CH2_SPACE 1850
void sm_v21mod_init(sm_fskmod *m, int channel);
void sm_v21dem_init(sm_fskdem *d, int txchannel);

/* V.21-family access for V.8 (the Handshake writes bits in training). */
void sm_fskproto_write_bits(sm_proto *p, const u8 *bits, i32 n);

#endif
