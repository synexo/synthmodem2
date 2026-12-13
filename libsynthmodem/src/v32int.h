/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * V.32 / V.32bis internals: the echo canceller (EchoCanceller.js), the
 * fractionally spaced equaliser (SymbolEqualizer.js), the data-mode resync
 * (Resync.js), the start-up preface (V32Preface.js) and the start-up
 * signals (V32Startup.js).  The echo canceller and resync are adapted from
 * BinModem (GPL-3.0-or-later): see NOTICE.
 */
#ifndef SM_V32INT_H
#define SM_V32INT_H
#include "smcore.h"

/* ---- EchoCanceller.js ------------------------------------------------------ */
#define ECH_NEAR_TAPS   64
#define ECH_FAR_TAPS    64
#define ECH_MAX_LAG     2048
#define ECH_FIND        800
#define ECH_SETTLE      400
/* A 16-bit build keeps a ring and replay store that fit one segment each;
 * the reach shrinks with them (a DOS line rarely needs 0.5 s of echo). */
#if SM_SEG64
#define ECH_RING        8192
#define ECH_KEEP_MAX    1024
#define ECH_REACH_MAX   4000
typedef float ech_samp;
#else
#define ECH_RING        32768
#define ECH_KEEP_MAX    4096
#define ECH_REACH_MAX   8000
typedef double ech_samp;
#endif

typedef struct { i32 lag; double w[ECH_NEAR_TAPS]; } ech_run;

typedef struct {
    double mu;
    int find;
    ech_samp *ring;
    i32 mask, tx_count;
    ech_run runs[2];
    int nruns;
    int adapting;
    double heard, left, post_heard, post_left;
    i32 settled;
    double trained_db; int have_db;
    int kept;
    i32 max_lag, far_lag;            /* far_lag -1: none */
    double far_score;
    /* the search's samples (_found), then the job that places the far run */
    int found_on;
    const i32 *found_from;           /* NULL: from -Infinity; *p < 0: not yet */
    double *frx, *fe; i32 *fn; int nfound;
    /* the training store (_kept), then the job that replays it */
    int kp_on;
    i32 *kp_n; double *kp_x; i32 kp_len;
    /* the job in progress: 0 none, 1 place the far run, 2 end training */
    int job, pc;
    i32 jl, jbest, jpass, jj, jN;
    double jbs, jrxe, jh, jl2;
} sm_echo;

void sm_echo_init(sm_echo *e);
void sm_echo_free(sm_echo *e);
void sm_echo_reset(sm_echo *e);
void sm_echo_set_reach(sm_echo *e, double samples);
void sm_echo_sent(sm_echo *e, i32 n, double x);
double sm_echo_process(sm_echo *e, i32 n, double x);
void sm_echo_begin_training(sm_echo *e, const i32 *search_from);
void sm_echo_end_training(sm_echo *e);

/* ---- SymbolEqualizer.js (L = 8) -------------------------------------------- */
#define SEQ_L 8
#define SEQ_N (4 * SEQ_L + 1)
typedef void (*seq_get_fn)(void *ctx, int m, int half, double *out);
typedef struct { double w[2 * SEQ_N], x[2 * SEQ_N], y[2]; } sm_symeq;
void sm_symeq_init(sm_symeq *q);
const double *sm_symeq_run(sm_symeq *q, seq_get_fn get, void *ctx);
void sm_symeq_update(sm_symeq *q, double ti, double tq, double mu);

/* ---- Resync.js -------------------------------------------------------------- */
#define RS_WINDOW 64
#define RS_STEPS  16
#define RS_FINE   8
#define RS_NOUT   (2 * (RS_WINDOW + 2 * SEQ_L) + 1)
#define RS_GRID   (RS_NOUT * RS_STEPS + 2 * RS_STEPS + 1)

typedef struct { double i, q; } sm_pt;

/* Nearest: a grid of candidate lists, built cell by cell as asked.  The
 * JavaScript keeps one per constellation for the process; here one per modem
 * (a modem uses a handful), which keeps the library free of shared state. */
typedef struct {
    const sm_pt *pts; int npts;
    double cell, r; int n;
    u8 **grid; u8 *glen;
    i32 built;
    int p;                          /* the last find's point */
} rs_near;

typedef void (*rs_sym_fn)(void *ctx, double pos, double *out);

typedef struct { double dt, cr, ci, at, rms; } rs_result;

typedef struct {
    double sps; int L;
    double settled, shortv; int have_settled, have_short; i32 seen;
    i32 lost_at;                    /* -1: not lost */
    int have_saved; double sv_dphi, sv_tdrift, sv_w[2 * SEQ_N];
    int has_result; rs_result result;
    i32 resyncs, failures; double credit;
    /* the search job */
    int busy, stage, sub, subpc;
    rs_sym_fn sym; void *ctx;
    double w[2 * SEQ_N], base, spacing, meanp;
    i32 (*now)(void *ctx);
    rs_near *nr;
    i32 k0, k1; int j; double dt;
    double ys[2 * RS_WINDOW], xs[2 * RS_NOUT];
    double grid[2 * RS_GRID]; u8 have[RS_GRID];
    /* _outputs */
    int oh, oreads, ogrid, oj; i32 ok0; double odt;
    /* _scan */
    double phases[32]; int nph, si, spending, sextra; double smag;
    double *sbest_err, *sbest_cr, *sbest_ci;
    /* best and late */
    double b_err, b_cr, b_ci, b_dt, b_ys[2 * RS_WINDOW]; int b_has;
    double l_err, l_cr, l_ci;
    double cr, ci, rms, fine_at, fine_ph, late_mag;
    /* the Nearest grids this modem has met */
    rs_near nears[8]; int nnears;
} sm_resync;

void sm_resync_init(sm_resync *r, double sps, int L);
void sm_resync_free(sm_resync *r);
void sm_resync_reset(sm_resync *r);
int  sm_resync_watch(sm_resync *r, double d, double spacing, i32 sym_idx);
double sm_resync_due(const sm_resync *r);
void sm_resync_begin(sm_resync *r, rs_sym_fn sym, i32 (*now)(void *), void *ctx,
                     const double *w, double base, const sm_pt *pts, int npts, double spacing);
const rs_result *sm_resync_step(sm_resync *r, double budget);
void sm_resync_end(sm_resync *r, int taken);

/* ---- V32Startup.js ---------------------------------------------------------- */
enum { ROT_A = 0, ROT_B, ROT_C, ROT_D };
extern const int V32_ROT_I[4], V32_ROT_Q[4];
extern const int V32_Y_OF_ROT[4], V32_PHASE_CHANGE[4], V32_CHANGE_TO_DIBIT[4];
#define V32_S_SYMBOLS 256
#define V32_SBAR_SYMBOLS 16
#define V32_TRN_ABS 256
#define V32_TRN_MIN 1280
#define V32_TRN_MAX 8192
#define V32_STATE_MEAN_E 10.0
int v32_trn_rotation(i32 index, int b1, int b2);
int v32_trn_axis(const double (*s)[2], int n, double *out);

/* Rates are bit sets over this table, so a list stays sorted as the
 * JavaScript's always are. */
#define V32R_2400  0x01
#define V32R_4800  0x02
#define V32R_7200  0x04
#define V32R_9600  0x08
#define V32R_12000 0x10
#define V32R_14400 0x20
i32 v32_rate_bps(int bit);
int v32_rate_bit(i32 bps);
int v32_rate_top(int set);           /* the highest bit, 0 if none */

typedef struct {
    const signed char *tmpl;         /* -1 = null cell */
    int rates;                       /* the codec's rate set */
    signed char pos[6];              /* rate bit position by table index, -1 none */
} v32_codec;
extern const v32_codec V32_RATES, V32BIS_RATES;
void v32_codec_build(const v32_codec *c, int set, int e_seq, u8 *bits);
int  v32_codec_kind(const v32_codec *c, const u8 *bits);   /* 0 none, 1 rate, 2 e */
int  v32_codec_decode(const v32_codec *c, const u8 *bits); /* the advertised set */

typedef struct {
    const v32_codec *codec;
    u8 hist[32]; int nhist;
    int locked; u8 group[16]; int ngroup;
    u8 last[16]; int have_last;
    i32 misses;
} v32_framer;
typedef struct { int kind; u8 bits[16]; int advertised; i32 best; } v32_hit;
void v32_framer_init(v32_framer *f, const v32_codec *c);
int  v32_framer_push(v32_framer *f, int bit, v32_hit *hit);

typedef struct { int prev; } v32_ddec;   /* -1: none yet */
int v32_ddec_bits(v32_ddec *d, int rot, int *b);   /* 0 on the first */

/* ---- V32Preface.js ---------------------------------------------------------- */
#define PF_MA_LEN 20
#define PF_LAG 24
typedef struct {
    double w;
    double br[PF_MA_LEN], bi[PF_MA_LEN], sr, si; int at;
    double hr[PF_LAG + 1], hi[PF_LAG + 1];
    double zr, zi; i32 n; int filled;
} pf_tone;

enum { PF_SILENT, PF_AA, PF_CC, PF_CA, PF_AC };
enum { PC_LISTEN, PC_AA, PC_AA_CC, PC_CC, PC_CEASE, PC_WAIT, PC_DONE };
enum { PA_AC, PA_CA, PA_CA_AC, PA_AC2, PA_CEASE, PA_DONE };

typedef struct {
    int call;
    double sps, level;
    i32 n;
    double s0; int have_s0;
    i32 last_k, late;
    int hunt_armed, signal, wants_tx, state;
    double refractory, arm_at;
    pf_tone low, high, carrier, answer;
    /* call */
    i32 answer_held, answer_gap, tone_held, tone_gone;
    int tones_heard;
    double r1; i32 cc_at; i32 nt;
    /* answer */
    i32 min_ac, held; double peak; i32 ca_at; i32 ac_at; i32 drop_held; i32 mt;
} v32_preface;
void v32_preface_init(v32_preface *p, int call, double sps, i32 min_ac);
void v32_preface_skip_listen(v32_preface *p);
void v32_preface_begin(v32_preface *p, i32 s0);
void v32_preface_rx(v32_preface *p, double x, i32 n);
int  v32_preface_rot(v32_preface *p, i32 k);     /* -1: null */
#define PF_MIN_AC 128
#define PF_RETRAIN_AC 256
#define PF_RETRAIN_HELD 128

typedef struct {
    int call; double sps, level;
    pf_tone low, high, carrier;
    i32 held, ended;
} v32_rtwatch;
void v32_rtwatch_init(v32_rtwatch *w, int call, double sps);
int  v32_rtwatch_push(v32_rtwatch *w, double x, i32 n);

#endif
