/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * V.34's private definitions, shared by v34.c (front end, Phase 2, the
 * transmitter) and v34rx.c (the receiver, retrains, the protocol's operations).
 * One file was too much for a 16-bit compiler's per-file data segment.
 */
#ifndef SM_V34LOC_H
#define SM_V34LOC_H
#include "v34int.h"


#define SYMS_PER_FRAME 8
#define UART_ARM_MARKS 8
#define RX_A 0.02
#define RX_HI 0.015
#define RX_LO 0.006
#define RX_HANG 48
#define RX_LO_REL 0.15
#define DROP_LEVEL 0.002
#define DROP_MIN 12
#define DROP_MAX 320
#define AGC_FLOOR 0.00196
#define AGC_A (1.0 / 80)
#define AGC_MAX 100.0
#define AGC_HOLD 0.25
#define ANS_TONE_FREQ 2100
#define ANS_TONE_SAMPLES 8000L
#define ANS_PHASE3_SILENCE 560L
#define P2_SILENCE 600L
#define P2_TURNAROUND 320.0
#define P2_AFTER_REVERSAL 80.0
#define P2_TONE_MIN 400.0
#define P2_L1 1280.0
#define P2_L2 800.0
#define P2_L2_MAX 4400.0
#define P2_RX_PROBE (1280.0 + 1600.0)
#define P2_BIT (8000.0 / 600)
#define P2_TONE_ON 0.35
#define P2_TONE_OFF 0.15
#define P2_INFO_OFF 0.04
#define P2_INFO_GAP 3
#define P2_BOUND_REV2 16000.0
#define P2_BOUND_REV3 7200.0
#define P2_BOUND_INFO1A 5600.0
#define P2_BOUND_INFO1C 16000.0
#define P2_BACKSTOP 80000.0
#define P2_BOUND_L2_CALL 5200.0
#define P2_BOUND_L2_ANS 4800.0
#define P2_INFO0_LEN 667.0
#define P2_MARKS_RUN 48
#define P2_MAX_RECOVERIES 8
#define P2_SPIN_CAP 64
#define P2_PROBE_BIN 1050
#define P2_PROBE_CONFIRM 20
#define P2_PROBE_WIN (8000.0 / 150)
#define P2_PROBE_ON 0.03
#define P2_PROBE_OFF 0.015
#define P2_REV_CONFIRM 3
#define P2_TONE_DROP 3
#define P2_MOD_FLIPS 3
#define TRN_SYMBOLS 512
#define TRN_S 2.0
#define J_DEADLINE_S 0.600
#define P4_DEADLINE_S 2.500
#define S_GATE_TIMEOUT 22400L
#define START_RETRAINS 2
#define MD_SYMBOLS 0
#define RETRAIN_SILENCE 560.0
#define RT_HELD 400
#define RT_BW 30
#define RT_SHARE 0.3
#define RX_CLAMP_N 16
#define RX_CLAMP_ON 0.5
#define RX_CLAMP_OFF 0.3
#define RX_UNSAT_N 512
#define RX_UNSAT 0.29
#define RX_FALLBACK 0.16
#define RX_DOWN_MARGIN 0.5
#define RX_FORWARD_S 5
#define RX_CHANGE_GAP_S 10
#define RX_FORWARD_EVERY 64
#define RX_FORWARD_MARGIN 0.7
#define RN_S_N 16
#define RN_S_HELD 24
#define RN_S_REP 0.05
#define RN_S_TURN 1.0
#define RN_REWIND (RN_S_N + RN_S_HELD + 16)
#define RN_TIMEOUT 48000L
#define RN_S_ANSWER 2400L
#define P3_RUN_CONFIRM 12
#define SBAR_TOL_WIN 14
#define SBAR_TOL_MIN 11
#define MD_REHUNT_EARLY 48
#define PP_SKIPPED 48
#define PP_SOLVED 200
#define PP_SEARCH 4
#define PP_ENOUGH 0.01
#define PP_TIE 2
#define PP_NOISY 0.03
#define P3_CATCHUP 192
#define PP_WIDE 40
#define PP_WIDE_TRIES 3
#define RAW_S_RUN 32
#define RAW_SBAR_RUN 4
#define RAW_SBAR_OF 6
#define P4_TRN_SYMBOLS 512
#define P4_MP_MAX_REPS 48
#define P4_SEQ_MIN_REPS 2
#define RX_GAIN_MU 0.01
#define EQ_L EQ_L34
#define EQ_N EQ_N34
#define EQ_MU_TRAIN 0.05
#define EQ_MU_DATA 0.005
#define EQ_GATE 0.1
#define EQ_COARSE 1000
#define EQ_SETTLE 300
#define EQ_MU_FINE 0.005
#define EQ_MIN_MEASURED 200
#define TRK_PHASE 0.02
#define TRK_FREQ 2e-4
#define TRK_TIMING 0.02
#define TRK_TFREQ 4e-5
#define TRK_SETTLE 500
#define TRK_QUANTUM (1.0 / 256)
#define TRK_GATE 0.5
#define EC_GUARD 160
#define RATE_SIGMA2_MAX 0.25
#define TX_LOPSIDED 0.75
#define EMPHASIS_TAPS 31

enum { TXM_QAM, TXM_TONE, TXM_PHASE2 };
enum { CK_TONE, CK_PHASE2, CK_PHASE3, CK_PHASE3_RESUME, CK_PHASE4 };
enum { G_NONE, G_J, G_JD };
enum { EC_BEFORE, EC_TRAINING, EC_HELD };
enum { RK_NONE, RK_S = V34_RK_S, RK_SBAR };


/* Phase 3/4 transmit stages */
enum { ST_JANS, ST_J, ST_JPRIME, ST_P4TRN, ST_P4MP, ST_P4MPP, ST_P4E, ST_B1, ST_P4CPT, ST_P4CP,
       ST_P4CPP, ST_JA, ST_JASIL, ST_SHOLD, ST_SBARJP, ST_SCR, ST_STERM, ST_SBARTERM, ST_END };

#define LINE_RMS_V LINE_RMS
#define RRC(f, t) (v34i_rrc_at(f, t) * (f)->RRC_G)

extern const char *const v34i_st_name[];
extern const char *const v34i_p2_names[];

/* a Phase 2 jump: where the step machine goes next */
typedef struct { int has, to, resetRev, fullTurnaround, stay; } p2jump;


const u8 *v34i_mp_bits(v34p *p, int ack);
double v34i_bound(v34p *p, int k);
int v34i_car_idx(const v34_fe *f, i32 n);
int v34i_descramble(u32 *r, int tap, int bit);
int v34i_has_tone(v34p *p);
int v34i_ladder(v34p *p, i32 *out);
int v34i_pp_sbar(v34p *p);
int v34i_startup_timeout(v34p *p, const char *what);
v34_dcfg *v34i_data_cfg(v34p *p, i32 bitRate, int expanded);
v34_fe *v34i_front_end(v34p *p, i32 bps, i32 s);
void v34i_begin_retrain(v34p *p, const char *why);
void v34i_build_connect_script(v34p *p);
void v34i_drop_kind(v34p *p, int kind);
void v34i_emit_ev(v34p *p, int type, i32 bps, const char *why);
void v34i_fe_free(v34_fe *f);
void v34i_generate(sm_proto *b, float *out, i32 count);
void v34i_go(p2jump *j, int to);
void v34i_new_p2(v34p *p);
void v34i_new_p3(v34p *p);
void v34i_p2_receive(v34p *p, const float *x0, i32 count);
double v34i_rrc_at(const v34_fe *f, double t);
void v34i_reset_rx(v34p *p);
void v34i_reset_tx_burst(v34p *p);
void v34i_resolve_p3_parity(v34_p3rx *r);
void v34i_resolve_rate(const sm_config *cfg, i32 *bps, i32 *s);
void v34i_set_gains(v34p *p);
void v34i_step(v34_p2step *s, int kind, int emit, double dur, int recovery);
void v34i_tail_script(v34p *p, int stage, int run, i32 runLen, int enc_z);
void v34i_unsend_partial(v34p *p);
void v34i_use_rate(v34p *p, int which);

#endif
