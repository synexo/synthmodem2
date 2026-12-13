/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * V.34 internals: the bit-sequence helpers (BitFrame.js), the mapper, coder
 * and Viterbi decoder (V34Mapper.js), the Phase 2 to 4 signals
 * (V34Phase2.js, V34Phase3.js, V34Phase4.js) and the pump itself (V34.js).
 * The pump's state is here, not private to v34.c, because V.90's upstream
 * is a V.34 transmitter and receiver that V.90 steers from outside.
 */
#ifndef SM_V34INT_H
#define SM_V34INT_H
#include "v32int.h"

/* ---- BitFrame.js -------------------------------------------------------------- */
#define BF_SYNC_BITS 17
void   bf_put(u8 *bits, int lo, int hi, u32 v);
u32    bf_get(const u8 *bits, int lo, int hi);
/* crcOf: the CRC over bits[at+from .. at+to-1], skipping the start bits */
u32    bf_crc(const u8 *bits, const int *skip, int nskip, int from, int to, int at);
void   bf_new_seq(u8 *bits, int len, const int *starts, int nstarts);

/* ---- V34Mapper.js ------------------------------------------------------------- */
#define V34_SYMS_PER_FRAME 8
typedef struct { int i, q; } v34_ip;

typedef struct {
    i32 sRate, bitRate; int frameBits, kShell, mRings; i32 swp;  /* swp 0xffff: none */
    int expanded;
} v34_framing;

typedef struct {
    i32 sRate, bitRate; int frameBits, kShell, mRings, qBits, ringSize, quarterPts;
    int expanded, small;
    v34_ip *quarter;
    /* labelOf: a grid over the quarter points, which are all 1 mod 4 */
    short *lab; int labR, labW;
    double *g2, *g4, *g8, *z8; int gn;
    i32 swp; int switching, groupBits, J, P, N, highFramesPerPeriod;
    int frameBitsHigh, frameBitsLow;
} v34_cfg;

int   v34_framing_for(i32 sRate, i32 bitRate, v34_framing *f);
int   v34_rate_configs(i32 sRate, i32 *rates);     /* the ladder at a symbol rate */
v34_cfg *v34_cfg_new(const v34_framing *f);
void  v34_cfg_free(v34_cfg *c);
int   v34_label_of(const v34_cfg *c, int i, int q);   /* -1: not a quarter point */
int   v34_i3_groups(const v34_cfg *c, int n);
int   v34_is_high(const v34_cfg *c, i32 idx);
int   v34_bits_for_frame(const v34_cfg *c, i32 idx);
void  v34_index_to_rings(const v34_cfg *c, double R0, int m[4][2]);
double v34_rings_to_index(const v34_cfg *c, int m[4][2]);
double v34_mean_energy(const v34_cfg *c);
void  v34_exact_energies(const v34_cfg *c, double theta, double *plain, double *bent);
void  v34_expanded_framing(const v34_framing *in, v34_framing *out);
double v34_slice_odd(double v);
v34_ip v34_rot_cw(v34_ip p, int rot);
int   v34_rot_of(int i, int q);
void  v34_inv_rot(int i, int q, v34_ip *rep, int *rot);
int   v34_quarter_points(int count, v34_ip *out);
i32   v34_superframe_v0(int J, int P, i32 m);

typedef struct {
    int code, nonlinear, precoding[3][2], expanded;
} v34_peer_tx;

typedef struct {
    const v34_cfg *cfg;
    int code, nonlinear, h[3][2], plain;
    double energy, powerScale;
    int zPrev, conv, rxZPrev, state; i32 m;
    double px[3][2];
} v34_coder;
void v34_coder_init(v34_coder *c, const v34_cfg *cfg, const v34_peer_tx *tx);
void v34_coder_reset(v34_coder *c);
void v34_coder_encode(v34_coder *c, const u8 *bits, int high, sm_pt *pts);
int  v34_coder_decode(v34_coder *c, const sm_pt *pts, int high, u8 *bits);

#define V34_VIT_DEPTH 40
typedef struct {
    signed char prev[16], pa[16], pb[16];
    double i0[8], q0[8], i1[8], q1[8];
} v34_vslot;
typedef struct {
    int J, P; i32 m;
    double metric[16], next[16];
    int have_pending; double pending[2];
    sm_pt out[4]; int nout;
    v34_vslot ring[V34_VIT_DEPTH + 1];
    int head, len;
} v34_vit;
void v34_vit_init(v34_vit *v, int J, int P);
void v34_vit_push(v34_vit *v, double xi, double xq);

/* ---- V34Phase2.js ------------------------------------------------------------- */
#define P2_TONE_A_HZ 2400
#define P2_TONE_B_HZ 1200
#define P2_GUARD_HZ 1800
#define P2_INFO_BIT_RATE 600
#define P2_L1_MS 160
#define P2_L2_MAX_MS 550
#define P2_PROBE_SPACING_HZ 150
#define P2_MAX_FIELDS 40
typedef struct { short lo, hi; char sgn; } v34_field;
typedef struct {
    const char *name;
    int length;
    int fill[2][2];
    int sync;
    int crc[2];
    int covers[2];
    int md_field, ack_field;          /* -1: none */
    int nfields;
    v34_field f[P2_MAX_FIELDS];
} v34_infospec;
extern const v34_infospec V34_INFO0, V34_INFO1C, V34_INFO1A;
/* field indices */
enum { I0_RATE2743, I0_RATE2800, I0_RATE3429, I0_LOW3000, I0_HIGH3000, I0_LOW3200, I0_HIGH3200,
       I0_ALLOW3429, I0_REDUCE, I0_MAXDIFF, I0_CME, I0_1664, I0_CLOCK, I0_ACK, I0_N };
enum { I1C_MINPR, I1C_ADDPR, I1C_MD, I1C_OFFSET, I1C_RATE0 };   /* then 3 per rate */
#define I1C_HIGH(k) (I1C_RATE0 + 3 * (k))
#define I1C_PRE(k)  (I1C_RATE0 + 3 * (k) + 1)
#define I1C_MAX(k)  (I1C_RATE0 + 3 * (k) + 2)
enum { I1A_MINPR, I1A_ADDPR, I1A_MD, I1A_HIGH, I1A_PRE, I1A_MAX, I1A_A2C, I1A_C2A, I1A_OFFSET, I1A_N };
extern const i32 P2_SYMBOL_RATES[6];
int  v34_info_build(const v34_infospec *s, const i32 *vals, u8 *bits);   /* -> length */
int  v34_info_parse(const v34_infospec *s, const u8 *bits, i32 *vals);   /* 0: no */
double v34_probe_sample(i32 index, double level);
double p2_db(double x);

/* ---- V34Phase3.js / V34Phase4.js ----------------------------------------------- */
#define P3_S_SYMBOLS 128
#define P3_SBAR_SYMBOLS 16
#define P3_PP_SYMBOLS 288
#define P3_TRN_MIN 512
#define P3_J_BITS 16
extern const v34_ip P3_P0_CW[4];
double v34_pp_phase(int i);
extern const char *const P3_J4, *const P3_J16, *const P3_JPRIME;

#define MP_BITS 88
#define MP1_BITS 188
#define MP_CRC_START 68
#define MP1_CRC_START 170
#define E_BITS 20
typedef struct {
    int sync, crcOk, type;
    i32 callToAnswer, answerToCall;
    int aux, trellis;        /* 0: none */
    double theta;
    int expandedShaping, ack, rates;   /* rates: bit k = (k+1)·2400 */
    int asymmetric;
    int precoding[3][2];
} v34_mp;
typedef struct {
    i32 callToAnswer, answerToCall; int asymmetric, rates;
    int aux, trellis, theta, expandedShaping, ack;
} v34_mp_opts;
void v34_mp_build(const v34_mp_opts *o, u8 *bits);    /* MP_BITS */
u32  v34_mp_crc(const u8 *bits, int at);
u32  v34_mp1_crc(const u8 *bits, int at);
void v34_mp_parse(const u8 *bits, int len, v34_mp *mp);
extern const v34_ip MP16_POINTS[4];

/* ---- the pump (V34.js) ---------------------------------------------------------- */
/* The front end for one rate: the JavaScript keeps it in module globals swapped
 * per instance; here each modem holds its own. */
typedef struct {
    i32 rateName_bps, rateName_s;   /* the RATE_CONFIGS key */
    v34_cfg *CFG;
    int a, c, d, e, high, span; double rolloff;
    double BAUD, FC, SPS, ROLLOFF, RRC_G; int SPAN;
    int SPS_P, SPS_Q, CAR_R, CAR_S;
    double *CAR_COS, *CAR_SIN;
    double *TX_W[10]; int TX_LEN[10], TX_KLO[10];
    double MEAN_E, TX_GAIN; i32 RATE_BPS;
    double P3_GAIN_S, P3_GAIN_PP, P4_GAIN_16;
} v34_fe;

typedef struct {
    i32 bitRate; v34_cfg *cfg; double meanE; int expanded; double p3GainS;
} v34_dcfg;

/* a Phase 2 step */
typedef struct {
    int kind;               /* the step's identity: P2S_* */
    int emit;               /* P2E_* */
    double dur; int has_dur;
    double bound_v; int has_bound;
    int recovery;
} v34_p2step;

#define P2_MAXSTEPS 24
#define P2_INFO_PHASES 16
#define P2_MOD_WINDOW 16
#define P2_INFO_HIST (109 + 8)
typedef struct {
    double acc[2], n, refI, refQ; int haveRef;
    u8 bits[P2_INFO_HIST + 8]; int nbits;
    int low, ones;
} v34_p2ph;

typedef struct { int have; i32 v[P2_MAX_FIELDS]; } v34_info;

typedef struct {
    int step; v34_p2step steps[P2_MAXSTEPS]; int nsteps; int built;
    double inStep, txPhase, guardPhase; i32 probeIdx;
    u8 infoPhases[512]; int ninfo; double infoPos; int infoHalf; int entered;
    int peerTone;
    int toneOn; double refI, refQ; int haveRef;
    int have_pend; double pend[2]; int pendN; i32 pendAt; int lowRuns;
    int have_prev; double prev[2]; int modRing[P2_MOD_WINDOW]; int modAt, modSum;
    int modulated;
    int peerRev; double revAt[16]; int nrev; double txRevAt[16]; int ntxrev;
    v34_info peerInfo0, peerInfo1; int info0Repeats, info1Repeats;
    int peerMarks, recoveries, forceTurnaround;
    double pacc[2], tacc[2], paccN;
    v34_p2ph info[P2_INFO_PHASES]; int wantRev;
    int probeOn, probeEnded; i32 probeSeen;
    double rtd; i32 chosenRate; i32 n; double tn;
    int ntimedOut;
    int settled; int myMdLength;
} v34_p2;

/* Phase 3's receive state (JS this.p3) */
#define P3_BIT_CAP 4096
typedef struct {
    i32 gen;
    int runKind, runLen, lastRot, runFirstRot, inS;
    i32 sCount, sbarCount;
    int reflect, parityKnown;
    int dec_prev;            /* -1 none */
    u32 des3;
    u8 *bits; i32 nbits; i32 trimmed;
    int have_anchor; i32 anchor_abs, anchor_sym;
    i32 sEnd; int have_sEnd; i32 sbarSeen;
    i32 lastSbarEnd; int have_lastSbarEnd;
    i32 ppAt; int have_ppAt; int ppSolved, ppWide, mdRehunt;
    double rawHist[3][2]; int nraw;
    int have_rawDip; i32 rawDip; double rawDipC; i32 rawSeen, rawUp, rawS, rawMid;
    u32 jWin; int jHave;
    i32 eScan; int have_eScan; i32 eRun;
} v34_p3rx;

/* Phase 3/4's transmit script (JS this._p3) */
#define V34_RK_S 1               /* p3.runKind of an S run (V.90 watches for it) */
/* the longest sequence Phase 3 or 4 sends: V.90's Ja (DIL) */
#define V34_P3BITS 2560
enum { RUN_NONE, RUN_S, RUN_SBAR, RUN_S_SBAR, RUN_P4TRN, RUN_SCR };
typedef struct {
    int on;
    int enc_z;               /* JEncoder state */
    int stage;
    u8 bitbuf[V34_P3BITS]; int nbits, bitPos;
    i32 reps, mpReps;
    int done, reneg, size16, z;
    int run; i32 count, runLen;
} v34_p3tx;

/* V.90's hooks into the upstream pump */
typedef struct {
    void *ctx;
    /* Phase 2 profile */
    int has_profile;
    int (*info0)(void *ctx, u8 *bits);
    int (*info1)(void *ctx, u8 *bits);
    const v34_infospec *peerInfo0, *peerInfo1;
    int (*settle)(void *ctx, v34_p2 *p2, const v34_info *info1);
    /* Phase 3 tail */
    int has_tail; int tail_first; int resumeAt; int dilRequested;
    int (*sbarD)(void *ctx); int (*jprimeD)(void *ctx); int (*dilDone)(void *ctx);
    int (*jdReceived)(void *ctx);
    const u8 *jaBits; int njaBits;
    /* Phase 4 */
    int has_p4;
    int (*rbarSeen)(void *ctx); int (*cptBits)(void *ctx, const u8 **bits);
    int (*mpSeen)(void *ctx); int (*cpBits)(void *ctx, int ack, const u8 **bits);
    int (*mpDone)(void *ctx); int (*ackSeen)(void *ctx);
    int (*onStartupTimeout)(void *ctx, const char *what);
} v34_hooks;

/* a tap set of the receive matched filter at one fractional base */
typedef struct {
    const v34_fe *fe; i32 key; int valid; i32 use;
    int stride, cap; int len[4]; i32 n0[4]; double *w;
} v34_bank;
#define V34_BANKS 16

/* transmit symbols: a ring over the JavaScript's txSyms array */
#define V34_TXR 128
typedef struct { double i, q; int cond; } v34_txsym;

typedef struct {
    double base; i32 idx; double nb;
    double a[2], b[2]; double eqB[2]; int have_eqB;
} v34_sref;

typedef struct {
    double th, dth, c, s, acc, drift, pow;
    int have_pz; double pz[2], pd[2];
} v34_trk;

#define EQ_L34 6
#define EQ_N34 (4 * EQ_L34 + 1)
typedef struct {
    double w[2 * EQ_N34], x[2 * EQ_N34];
    /* the per-symbol tap cache (c0/c1) */
    double base; int have_base;
    i32 ctag[2][16]; double cv[2][16][2];
    double y[2]; i32 trained; double epsSum; i32 epsN;
} v34_eq;

typedef struct v34p {
    sm_proto base;
    v34_fe *fe; v34_fe *fes[4]; int nfes;
    v34_dcfg *dcfgs[48]; int ndcfg;
    sm_echo ec; int ecOn; i32 ecTx, ecRx;
    i32 ecSpan_start, ecSpan_trnStart, ecSpan_searchFrom, ecSpan_trnEnd, ecSpan_end;
    int ecState; int ecTagged; i32 ecTrnSymbols;
    int call;                /* role === 'originate' */
    int ready;
    int txTap, rxTap;
    i32 rate;
    double g_s, g_pp, g_p16, g_tx, g_meanE;
    i32 configuredRate, symCeil;
    v34_dcfg *txD, *rxD;
    i32 mpCap; int have_mpCap; i32 mpTxCap;
    int have_eqMeasured; double eqm_sum; i32 eqm_n;
    sm_bq txq;
    u32 scr, scr3;
    v34_coder txCoder, rxCoder;
    int txState;             /* 0 idle 1 active */
    int txMode;              /* TXM_* */
    struct { int kind; i32 gap; int gate; } connectQ[6]; int nconn;
    i32 idleSamples;
    v34_p2 *p2; int p2Started, p2Retrain, p2PartA;
    i32 mdSymbols, peerMdSymbols;
    double rtdSamples;
    i32 negotiatedSymbolRate; int rateMismatch, phase2Incomplete;
    /* transmit burst */
    v34_txsym txr[V34_TXR]; i32 txSymBase, txLen;
    i32 txN; u8 txFrame[10]; int txFrameLen, txFramePos;
    i32 txWarmup; i32 txEndSample; int txContinuous;
    int p3Active; i32 txFrameIdx;
    /* the lazily built Phase 3 head (JS pushes it whole) */
    struct { int kind; i32 len; int tag; } headSeg[8]; int nseg, segi; i32 segk;
    i32 headK, headLen;
    i32 p3HeadRemaining;
    v34_p3tx p3t;
    /* receive level */
    double rxLevel; int rxOn; i32 rxLow; double rxPeak;
    float dropVal; int have_dropVal; i32 dropRun; i32 dropouts;
    i32 peerRate;
    v34_mp peerMP, peerMPPrime; int have_peerMP, have_peerMPPrime;
    i32 mpScan;
    int mpMismatch;
    int sGateTimedOut;
    int peerJ; int peerE;
    v34_p3rx p3; i32 p3gen;
    /* receive window */
    double *rx, *rxI, *rxQ; i32 rxCap, rxLen, rxBase;
    v34_bank banks[V34_BANKS]; i32 bankUse;
    v34_eq eq;
    i32 onsetPos; double onsetE; i32 onsetHit;
    i32 drops[32][2]; int ndrops;
    int acq; double bpos; i32 symIdx;
    u32 des;
    double gr, gi, g2;
    u8 *outbits; i32 noutbits, capoutbits;
    struct { i32 sym; int n; u8 bits[96]; } hold[64]; int nhold;
    sm_pt rxPts[8]; int nrxPts; i32 rxFrameIdx;
    int uState, uArmed, uMarks, uBit, uByte;
    int rxData; int rxPhase;  /* 0 phase3, 1 data */
    int have_sRef; v34_sref sRef; double sMag;
    int have_ppTaps; double ppTaps[2 * EQ_N34];
    int have_ppFit; double ppFit_mse; int ppFit_d; double ppFit_delay;
    int have_trk; v34_trk trk; double trkY[2];
    /* the PP solve in progress (a generator in the JavaScript) */
    struct v34_job *job;
    /* data mode */
    v34_vit *vit; sm_pt vitHard[64]; u8 vitLost[64]; int nvh;
    int frameLost;
    double rxErrFast, rxErrSlow; int clamp104; i32 unsat, marginal;
    int have_sw; double sw_h[2][2], sw_rep, sw_turn, sw_pow; i32 sw_held;
    i32 startupRetrains; i32 rateSetAt; i32 better;
    int have_forwardFrom; i32 forwardFrom; double forwardBackoff;
    int ownStepDown;
    i32 txBps, rxBps;
    int have_peerTx; v34_peer_tx peerTx;
    int have_mpOurs; v34_mp_opts mpOurs;
    u8 mpBitsTx[MP_BITS], mppBitsTx[MP_BITS]; int have_mpBitsTx, have_mppBitsTx;
    /* retrain / renegotiation */
    int retraining; int noRetrain; int v90Up;
    const char *pendingRetrain; char whyBuf[48];
    int have_reneg; int rn_initiating, rn_txStarted, rn_rxStarted; i32 rn_at;
    int renegInData;
    int p4Reached;
    int have_txEmph; struct { double taps[31], hist[31], gain; int n, index, armed; double red; } txEmph;
    int have_rtw; struct { double w; i32 n; double zr, zi, ms; i32 held; } rtw;
    int phase2Enabled, phase2Only, v90Lead;
    i32 leadSilence;
    i32 retrains, renegotiations; i32 strayPoints;
    double agcGain, agcMs, agcPeak; int have_agc;
    const sm_bitlink *link;
    v34_hooks hk;
    float *scratchX; i32 *scratchR; i32 scratchN;
    i32 symFallbacks;
} v34p;

v34p *v34_create(sm_role role, const sm_config *cfg, i32 rate_bps, i32 rate_s);
void  v34_fallback_to_call(v34p *p, const v34_info *info1);
int   v34_info0_bits(v34p *p, u8 *bits);
void  v34_use_symbol_rate(v34p *p, i32 S);
void  v34_set_tx_shaping(v34p *p, int pre, int red);
void  v34_send_reneg_v90(v34p *p);
i32   v34_rx_cap(v34p *p);
int   v34_rate_ladder(v34p *p, i32 *out);
extern const sm_proto_ops v34_ops;
void  v34_set_phase2_enabled(v34p *p, int on);
void  v34_set_phase2_only(v34p *p, int on);
void  v34_set_phase3_lead(v34p *p, int lead);
void  v34_set_echo_canceller(v34p *p, int on);
void  v34_set_scramblers(v34p *p, int txGpc, int rxGpc);
void  v34_set_phase2_profile(v34p *p, int partA);
void  v34_set_phase3_tail(v34p *p);
void  v34_set_reneg_in_data(v34p *p, int on);
void  v34_p3_drop(v34p *p, i32 n);
int   v34_phase2_complete(const v34p *p);
int   v34_phase2_active(const v34p *p);
extern const v34_infospec V90_INFO0D, V90_INFO1A;

#endif
