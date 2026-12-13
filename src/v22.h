/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * V.22 / V.22bis internals (V22Common.js, V22RxRRC.js, V22Demodulator.js,
 * V22.js).  The demodulator and its filter tables derive from spandsp
 * (LGPL-2.1, carried under GPL-3.0-or-later): see v22dem.c and v22tab.c.
 */
#ifndef SM_V22_H
#define SM_V22_H
#include "smcore.h"

#define V22_BAUD 600
#define V22_SPS (8000.0 / 600.0)
#define V22_CARRIER_LOW 1200
#define V22_CARRIER_HIGH 2400
#define V22_GUARD_FREQ 1800
#define V22_RRC_SETS 12
#define V22_RRC_STEPS 27
#define V22_EQ_LEN 17

extern const double V22_RRC_1200_RE[V22_RRC_SETS][V22_RRC_STEPS];
extern const double V22_RRC_1200_IM[V22_RRC_SETS][V22_RRC_STEPS];
extern const double V22_RRC_2400_RE[V22_RRC_SETS][V22_RRC_STEPS];
extern const double V22_RRC_2400_IM[V22_RRC_SETS][V22_RRC_STEPS];

typedef struct { u8 reg[17]; int ones, invert; } v22_scr;
void v22_scr_reset(v22_scr *s);
int  v22_scramble(v22_scr *s, int bit);
int  v22_descramble(v22_scr *s, int bit);
double v22_rrc_impulse(double t, double beta);

enum { RXT_NORMAL, RXT_SYMBOL_ACQ, RXT_LOG_PHASE, RXT_UNSCR_ONES, RXT_UNSCR_ONES_SUST,
       RXT_SCR_ONES_1200, RXT_SCR_ONES_1200_SUST, RXT_WAIT_SCR_ONES_2400, RXT_PARKED };
enum { DEV_RETRAIN_S1, DEV_RATE, DEV_SIXTEEN, DEV_TRAINED, DEV_CARRIER_UP, DEV_CARRIER_DOWN };

typedef struct {
    int calling, bit_rate, gate;
    const double (*rrc_re)[V22_RRC_STEPS];
    const double (*rrc_im)[V22_RRC_STEPS];
    v22_scr ds;
    int signal_present; i32 low_run, gated;
    float rrc[V22_RRC_STEPS]; int rrc_step;
    double pm;
    float eqcr[V22_EQ_LEN], eqci[V22_EQ_LEN], eqbr[V22_EQ_LEN], eqbi[V22_EQ_LEN];
    int eq_step; i32 eq_put_step; double eq_delta;
    double cphase, cbase, crate, ctrack_p, ctrack_i, agc;
    i32 gint, gstep, total_corr; int baud_phase;
    int training; i32 tcount, repeats; int last_raw, cstate, sixteen; i32 neg_rate;
    int rt_hunt, rt_armed; i32 s1_repeats; double prev_re, prev_im, err_long;
    int ustate, ubyte, ucount;
    u8 held[256]; int nheld;
    i32 total, symbols_seen;
    double mag_s, mag_l;
    const sm_bitlink *link;
    void (*ev)(void *ctx, int type, i32 val);
    void (*on_byte)(void *ctx, int b);
    void *ctx;
} v22dem;

void v22dem_init(v22dem *d, int carrier, int bit_rate);
void v22dem_reset(v22dem *d);
void v22dem_retrain_rx(v22dem *d);
void v22dem_process(v22dem *d, const float *x, i32 n);

#endif
