/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * V.90 internals: the C port of SynthLink's protocols/V90Mapper.js, V90Dil.js,
 * V90Phase2.js, V90Phase3.js, V90Phase4.js and V90.js.
 */
#ifndef V90INT_H
#define V90INT_H

#include "v34int.h"

#define V90_UCODES 128
#define V90_SYMS 6               /* data frame intervals per frame */
extern const i32 V90_MAG[128], V90_AMAG[128];   /* mu-law and A-law magnitudes, 14-bit scale */

/* ---- V90Mapper.js ---------------------------------------------------------------- */
typedef struct { int K, S, D, Sr; double rate; int drn; int frames, width, dpf; } v90_cfg;
int  v90_make_config(double rate, int Sr, v90_cfg *c);      /* Sr -1: the first legal; 0: not on the ladder */
int  v90_config_from_cp(int drn, int Sr, v90_cfg *c);
int  v90_training_config(int drn, int Sr, v90_cfg *c);
int  v90_legal_rates(double *out);                          /* ascending, 22 */
double v90_rate_for_d(int D);
#define V90_KT_MAX 24

typedef struct { u8 u, l; double mag; } v90_am;
typedef struct {
    int M;
    u8 members[V90_UCODES];        /* label -> Ucode, loudest first */
    short label[V90_UCODES];       /* Ucode -> label, -1 */
    v90_am asc[V90_UCODES];        /* by arrived magnitude, ascending */
    double dmin;
} v90_cons;
void v90_cons_build(v90_cons *c, const u8 *mask, const double *arrived);
void v90_mask_from(u8 *mask, const u8 *ucodes, int n);
void v90_mask_range(u8 *mask, int min);

typedef struct { double a1, b1, a2, b2; } v90_coefs;
double v90_quant_coef(double v);
typedef struct { double a1, b1, a2, b2, x, y, v; } v90_shaper;

#define V90_PEND 16
#define V90_DONE 8
typedef struct { i32 mags[6]; u8 signs[6]; int remaining; } v90_df;
typedef struct { i32 df; int slot, width; u8 init[6]; } v90_sf;
typedef struct {
    v90_cfg cfg; v90_cons C[6]; v90_coefs coefs; const i32 *mag; int lookahead;
    int txSign, rxSign, txState; v90_shaper f;
    v90_sf pend[V90_PEND]; int npend;
    v90_df df[V90_DONE]; i32 dfHead, dfTail;     /* absolute frame counters */
    int txOdd, haveTxT; u8 txT[6];
    int rxOdd, haveRxT; u8 rxT[6];
    double frameErr;
} v90_coder;
void v90_coder_init(v90_coder *c, const v90_cfg *cfg, const v90_cons *const *C6, const v90_coefs *co,
                    int lookahead, const i32 *mag);
void v90_coder_reset(v90_coder *c);
int  v90_encode(v90_coder *c, const u8 *bits, i32 *out6);   /* 1: a frame is out */
int  v90_flush(v90_coder *c, i32 *out, int max);           /* values written */
void v90_decode(v90_coder *c, const i32 *v6, u8 *bits);

/* ---- V90Dil.js --------------------------------------------------------------------- */
#define V90_DIL_H 5
#define V90_SPACING 10.0
typedef struct {
    int n; int lsp, ltp;
    u8 sp[128], tp[128];
    int h[8], ref[8];
    u8 ucodes[255];
} v90_dil;
void   v90_dil_design(int alaw, int uinfo, v90_dil *d);
i32    v90_linear(int alaw, int u);
typedef struct { double sum[6][128], sq[6][128]; u32 count[6][128]; } v90_analysis;
typedef struct { double levels[6][128]; double spread[128]; u32 readings[6][128]; } v90_route;
void   v90_analysis_feed(v90_analysis *a, int ucode, int positive, int interval, double value);
void   v90_analysis_route(const v90_analysis *a, v90_route *r);
typedef struct { int drn, K; int size[6]; u8 set[6][128]; } v90_choice_part;
typedef struct { v90_choice_part data, training; } v90_choice;
int    v90_dil_choose(const v90_route *r, int alaw, int maxPower, int (*enabled)(void *, int), void *ctx,
                      v90_choice *out);

/* ---- V90Phase2.js ------------------------------------------------------------------ */
enum { I0D_R2743, I0D_R2800, I0D_R3429, I0D_LOW3000, I0D_HIGH3000, I0D_LOW3200, I0D_HIGH3200,
       I0D_ALLOW3429, I0D_REDUCE, I0D_MAXDIFF, I0D_CME, I0D_1664, I0D_RES26, I0D_ACK,
       I0D_NOMPOWER, I0D_MAXPOWER, I0D_ATCODEC, I0D_ALAW, I0D_UP3429, I0D_RES41, I0D_N };
enum { I1V_RES12, I1V_MD, I1V_UINFO, I1V_RES32, I1V_UPRATE, I1V_MODE, I1V_OFFSET, I1V_N };
#define V90_MODE 6
#define V90_UINFO_MIN 67
#define V90_UINFO_MAX 127

/* ---- V90Phase3.js ------------------------------------------------------------------ */
#define V90_JD_BITS 72
#define V90_JD_RATES 22
typedef struct { int sync, crcOk; double rates[V90_JD_RATES]; int nrates; int cpConst, rrConst, lookahead; } v90_jd;
void v90_jd_build(const double *rates, int nrates, int lookahead, u8 *bits);
void v90_jd_parse(const u8 *bits, v90_jd *jd);
int  v90_dil_length(int lsp, int ltp, int n);
int  v90_dil_build(const v90_dil *d, u8 *bits);            /* -> length */
int  v90_dil_parse(const u8 *bits, v90_dil *d, int *sync, int *crcOk);
int  v90_dil_seg_len(const v90_dil *d, int s);
void v90_dil_sym(const v90_dil *d, int s, int i, int *ucode, int *sign);
i32  v90_dil_count(const v90_dil *d);

/* ---- V90Phase4.js ------------------------------------------------------------------ */
#define V90_CP_FIXED_END 136
#define V90_CP_CONST_BITS 136
#define V90_CP_MAX 12
#define V90_CP_MAXBITS (136 + 6 * 136 + 20)
typedef struct {
    int crcOk, sync, isCP, drn, silent, Sr, ack, aLaw;
    int upRates;                 /* bit i: UPSTREAM_RATES[i] */
    int ld; double trnRatio; v90_coefs coefs;
    int intervalIndex[6]; int differ;
    int ncons; u8 cons[6][16];
} v90_cp;
typedef struct {
    int cpt, drn, silent, Sr, ack, aLaw, upRates, ld; double trnRatio; v90_coefs coefs;
    int intervalIndex[6]; int differ; int ncons; const u8 (*cons)[16];
} v90_cp_opts;
int  v90_cp_length(int n);
int  v90_cp_count(const u8 *bits, i32 nbits, i32 at);     /* -1: not yet; 0: none */
u32  v90_cp_crc(const u8 *bits, int n, i32 at);
int  v90_cp_build(const v90_cp_opts *o, u8 *bits);         /* -> length */
void v90_cp_parse(const u8 *bits, int n, v90_cp *cp);
int  v90_mp_length(int D);
#define V90_MP_CRC_START 68
typedef struct { int crcOk, sync, type, drn, trellis, nonlinear, expandedShaping, ack, upRates; } v90_mp;
int  v90_mp_build(int D, int drn, int ack, int upRates, u8 *bits);   /* -> length */
u32  v90_mp_crc(const u8 *bits, i32 at);
void v90_mp_parse(const u8 *bits, v90_mp *mp);
int  v90_up_rates_bits(const i32 *rates, int n);
extern const u8 V90_R_SIGNS[6], V90_RBAR_SIGNS[6];
#define V90_R_PERIOD 6
#define V90_RBAR_SYMBOLS 24
#define V90_R_MIN_SYMBOLS 192
#define V90_TRN2D_SYMBOLS 2040
#define V90_ED_FRAMES 2
#define V90_B1D_FRAMES 48

/* findSequence: accept returns 1 found, 0 not this one, -1 not yet testable */
typedef int (*v90_accept)(void *ctx, const u8 *bits, i32 nbits, i32 at);
i32 v90_find(const u8 *bits, i32 nbits, i32 from, i32 len, int sync, v90_accept acc, void *ctx, i32 *scanned);

sm_proto *v90_create(sm_role role, const sm_config *cfg);

#endif
