/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * C port of SynthLink's protocols/V90.js: V.90 between a digital modem (the
 * answerer, sending PCM codewords downstream) and an analogue one (the caller),
 * with V.34 carrying the upstream.  Phase 2 runs through the V.34 pump with
 * V.90's INFO frames; Phase 3 adds Sd, TRN1d, Jd and DIL; Phase 4 trades CP and
 * MP; then data runs at up to 56 000 bit/s down and 33 600 up.  A retrain
 * starts over on a fresh instance (the handshake builds it), and an analogue
 * modem that asks for V.34 in INFO1a gets the V.34 pump handed over.
 */
#include "v90int.h"

#define SR 8000
#define UPSTREAM_RATE 33600L
#define U_INFO 111
#define SD_NORMAL_REPS 64
#define SD_INVERTED_REPS 8
#define SD_ZERO_TOL 60
#define TRN1D_SYMBOLS 2040
#define JPRIME_BITS 12
#define S_REPLY_SYMBOLS 32
#define ANS_TONE_FREQ 2100
#define ANS_TONE_SAMPLES 8000L
#define CONNECT_GAP 640
#define RD_SYMBOLS 384
#define PCM_TO_LEVEL (4.0 / 32768)
#define RENEG_E_SAMPLES 43200L
#define P4_SEQ_MIN_REPS 2
#define P4_MP_MAX_REPS 24
#define P4_MP_MAX_S 8
#define EC_FAR_RISE 16
#define EC_TRAIN_MAX (4L * 8000)
#define EC_FAR_SETTLE 2400
#define EC_SEARCH_AFTER 2048
#define P34_DEADLINE (15L * SR)
#define DIL_MISSES 2
#define DIL_GAP_MAX 54
#define R_MATCH 5
#define START_RETRAINS 2
#define W_DEG 1333
#define W_COL 333
#define W_UP 6667
#define W_GRACE 6667
#define W_FORGET 80000L
#define W_SMOOTH 32
#define W_SETTLE 64
#define W_RETRAINS 3
#define WARMUP_BITS 48
#define UART_ARM_MARKS 8
#define RX_HI 0.02
#define RT_HELD 400
#define RT_BW 30
#define RT_SHARE 0.3
#define P3BITS_CAP 4096
#define P4BITS_CAP 8192

enum { TS_TONE, TS_PHASE2, TS_GAP, TS_SD, TS_TRN1D, TS_JD, TS_JPRIMED, TS_DIL, TS_P4, TS_DATA };
static const char *const TS_NAME[] = { "tone", "phase2", "gap", "sd", "trn1d", "jd", "jprimed", "dil", "p4", "data" };
enum { P3S_SD, P3S_TRN1D, P3S_JD, P3S_DIL, P3S_P4 };
enum { P4S_NONE, P4S_RI, P4S_RD, P4S_RBARD, P4S_RBARI, P4S_TRN2D, P4S_MP, P4S_MPP, P4S_ED, P4S_R };
enum { US_HUNT, US_DATA, US_STOP };

typedef struct { i32 p, groups; double *gs; int n, cap; } dil_cand;

typedef struct v90p {
    sm_proto base;
    v34p *up;
    int digital, fellBack;
    v90_cfg cfg; double rate, rateUp;
    int lookahead; v90_coefs coefs;
    u8 cset[6][16]; int ncset; int intervalIndex[6];
    v90_coder *coder; v90_cons *tmpC;   /* six constellations being built */
    double rdMagsNow[6]; int haveRdMags;
    int v8Done;
    sm_bq txq;
    /* the digital transmitter */
    int txStage; i32 txN, txGapN; int txSdRep;
    i32 txs[6]; int ntxs, txsPos;
    i32 txTrnN; int txJdRep; u8 jdBits[V90_JD_BITS]; int njd, jdPos;
    int lastP3Sign; i32 sAtJd;
    int haveDilSegs, dilSeg, segCur, segPos, segLen;     /* the DIL segment going out */
    u32 scr, scr3; i32 txWarmup; u8 txFrame[10]; int txFrameLen, txFramePos;
    int cpApplied, jaSeen; v90_dil dil; int haveDil;
    int sbarDSeen, jdReceived, jprimeDSeen; i32 dilSymsSeen, dilSyms;
    int uInfo, sdW, aLaw; const i32 *txMag;
    int peerUpRates;
    int txTap, rxTap;
    /* the analogue receiver */
    float *rx; i32 rxLen, rxCap, rxBase; double rxLevel; int rxOn;
    int sdLocked; i32 sdPhase, dataStart, sdGroups, framesDone, huntPos; int desSettle;
    u32 des;
    int p3Stage; int p3PrevSign; u32 p3Des; u8 p3Bits[P3BITS_CAP + 8]; int np3Bits;
    int uState, uArmed, uMarks, uBit, uByte;
    int upReady;
    /* Phase 4 */
    int p4Stage; i32 p4N; int p4Reps; i32 p4StageSyms;
    int cptSeen, cpPrimeSeen, mpSeen, mpPrimeSeen;
    u8 *p4Bits; i32 np4Bits, p4Scan; i32 cpScan; i32 cpP3gen;
    int rPolarity, rbarSeen, rbarGroups, rUnits;
    int haveCpt; v90_cp cpt; int haveCpData; v90_cp cpData;
    v90_cfg cfgT; v90_coder *coderT; u32 desT;
    int haveTrain; int trainDrn, trainN; u8 trainCons[6][16]; int trainIdx[6];
    v90_route *route;
    double riMags[6]; int haveRiMags; double rMags[6]; int haveRMags;
    i32 rdCodes[6];
    u8 txP4Bits[160]; int nP4Bits, p4BitPos;
    i32 txP4Syms[64]; int nP4Syms, p4SymPos;
    int p4TrainStarted, p4Flushed;
    /* renegotiation and retrain */
    int haveRenegCfg; v90_cfg renegCfg; int haveRenegSets, nRenegSets; u8 renegSets[6][16];
    int ready, retraining, resumed; int startupRetrains, watchRetrains; double bestRate;
    int haveReneg, rnInitiating, rnTxStarted, rnTxDone; i32 rnAt, rbardAt, sbarAt;
    int rxRn; i32 rxSamples, p34At;
    int haveRtw; double rtw_w, rtw_zr, rtw_zi, rtw_ms; i32 rtw_n, rtw_held;
    int haveEcFar; double ecFarFloor;
    int law, maxPower; i32 upRate;
    double peerDown[V90_JD_RATES]; int npeerDown;
    double configuredDown;
    /* DIL analysis, the analogue modem */
    u8 *dilSentU; signed char *dilSentS; i32 dilL;
    v90_analysis *dilAn; u8 *dilFed; i32 dilFedN;
    dil_cand *cand; int ncand, haveCand;
    i32 dilPos; double dilGain; int dilMiss, dilGap, dilOver, dilChosen;
    /* the line watch */
    int haveWatch, wAutoDown, wForLine; i32 wClock, wSinceAuto, wN, wDeg, wCol, wGood;
    double wD, wE, wP, wPRef;
    int renegotiations; int upCapLatched;
    /* links */
    const sm_bitlink *user; sm_bitlink upLink;
    u8 cpbuf[V90_CP_MAXBITS + 16]; u8 mpbuf[200]; u8 jabuf[V34_P3BITS];
    char whyBuf[48];
} v90p;

static double v90_nan(void) { volatile double z = 0; return z / z; }

static void emit(v90p *v, int type, const char *why)
{
    sm_pevent e;
    memset(&e, 0, sizeof e);
    e.type = type; e.why = why; e.remote = 1; e.bps = (i32)JSROUND(v->rate);
    sm_proto_emit(&v->base, &e);
}

static int signed_cw(int ucode, int sign, const i32 *mag) { return sign ? (int)mag[ucode] : -(int)mag[ucode]; }
static float to_float(i32 v) { return (float)(v * 4.0 / 32768); }
static i32 from_float(double f) { return (i32)JSROUND(f * 32768 / 4); }

static int scramble(u32 *r, int tap, int bit)
{
    int out = (bit ^ (int)(*r >> tap) ^ (int)(*r >> 22)) & 1;
    *r = ((*r << 1) | (u32)out) & 0x7fffffUL;
    return out;
}
static int descramble(u32 *r, int tap, int bit)
{
    int out = (bit ^ (int)(*r >> tap) ^ (int)(*r >> 22)) & 1;
    *r = ((*r << 1) | (u32)(bit & 1)) & 0x7fffffUL;
    return out;
}

/* retrainWatch: a far end's tone of the given pitch held for 50 ms */
static int retrain_watch(v90p *v, double hz, double x)
{
    const double A = exp(-2 * SM_PI * RT_BW / SR), FLOOR = sm_rms_at(-43) * sm_rms_at(-43);
    double ph;
    int tone;
    if (!v->haveRtw) {
        v->haveRtw = 1; v->rtw_w = 2 * SM_PI * hz / SR; v->rtw_n = 0;
        v->rtw_zr = v->rtw_zi = v->rtw_ms = 0; v->rtw_held = 0;
    }
    ph = v->rtw_w * (v->rtw_n++ % SR);
    v->rtw_zr = A * v->rtw_zr + (1 - A) * x * cos(ph);
    v->rtw_zi = A * v->rtw_zi - (1 - A) * x * sin(ph);
    v->rtw_ms = A * v->rtw_ms + (1 - A) * x * x;
    tone = v->rtw_ms > FLOOR && 2 * (v->rtw_zr * v->rtw_zr + v->rtw_zi * v->rtw_zi) > RT_SHARE * v->rtw_ms;
    v->rtw_held = tone ? v->rtw_held + 1 : 0;
    return v->rtw_held > RT_HELD;
}

static int legal_rates(double *out) { return v90_legal_rates(out); }

static int up_rate_bits(v90p *v)
{
    i32 r[20];
    int n = v34_rate_ladder(v->up, r);
    return v90_up_rates_bits(r, n);
}

/* ---- constellations and coders ---------------------------------------------------- */
static int arrived(v90p *v, int k, double *out)
{
    int u;
    if (!v->route || v->digital) return 0;
    for (u = 0; u < V90_UCODES; u++) out[u] = v->route->levels[k][u] / PCM_TO_LEVEL;
    return 1;
}

static void build_set(v90p *v, const u8 (*set)[16], int n, const int *idx, int useArrived)
{
    int k;
    double arr[V90_UCODES];
    for (k = 0; k < 6; k++) {
        const u8 *m = idx[k] < n ? set[idx[k]] : set[0];
        int have = useArrived && arrived(v, k, arr);
        v90_cons_build(&v->tmpC[k], m, have ? arr : 0);
    }
}

static void coder_from_tmp(v90p *v, v90_coder **c, const v90_cfg *cfg, const v90_coefs *co, int ld, const i32 *mag)
{
    const v90_cons *C6[6];
    int k;
    for (k = 0; k < 6; k++) C6[k] = &v->tmpC[k];
    if (!*c) *c = SM_NEW(v90_coder);
    v90_coder_init(*c, cfg, C6, co, ld, mag);
}

static void configure_downstream(v90p *v)
{
    int k;
    build_set(v, (const u8 (*)[16])v->cset, v->ncset, v->intervalIndex, 1);
    coder_from_tmp(v, &v->coder, &v->cfg, &v->coefs, v->lookahead, v->txMag);
    for (k = 0; k < 6; k++) v->rdMagsNow[k] = v->tmpC[k].M ? v->tmpC[k].asc[v->tmpC[k].M - 1].mag : 0;
    v->haveRdMags = 1;
}

static void configure_training(v90p *v, const v90_cp *cp)
{
    v90_cfg t;
    v->cpt = *cp; v->haveCpt = 1;
    build_set(v, (const u8 (*)[16])cp->cons, cp->ncons, cp->intervalIndex, 1);
    if (!v90_training_config(cp->drn, cp->Sr, &t)) {
        sm_log(SM_LOG_WARN, "V90", "CPt drn %d Sr %d is outside Table 17", cp->drn, cp->Sr);
        return;
    }
    v->cfgT = t;
    coder_from_tmp(v, &v->coderT, &v->cfgT, &cp->coefs, cp->ld, v->txMag);
    v->desT = 0;
    v->np4Bits = 0;
}

static void training_cfg(v90p *v, v90_cfg *t)
{
    int S = v->cfg.S, K = SM_MIN(V90_KT_MAX, v->cfg.K);
    v90_training_config(K + S - 8, 6 - S, t);
}

static int build_cp_bits(v90p *v, int cpt, int ack)
{
    v90_cp_opts o;
    const v90_cfg *cur = v->haveRenegCfg ? &v->renegCfg : &v->cfg;
    memset(&o, 0, sizeof o);
    o.cpt = cpt;
    if (cpt) {
        if (v->haveTrain) o.drn = v->trainDrn;
        else { v90_cfg t; training_cfg(v, &t); o.drn = t.drn; }
    } else o.drn = cur->drn;
    o.Sr = cur->Sr;
    o.ld = cpt ? 0 : v->lookahead;
    o.ack = ack || v->mpSeen;
    o.aLaw = !v->digital && v->law;
    o.upRates = up_rate_bits(v);
    o.coefs = v->coefs;
    o.trnRatio = 1;
    if (cpt && v->haveTrain) { o.cons = (const u8 (*)[16])v->trainCons; o.ncons = v->trainN; memcpy(o.intervalIndex, v->trainIdx, sizeof o.intervalIndex); }
    else {
        if (v->haveRenegSets) { o.cons = (const u8 (*)[16])v->renegSets; o.ncons = v->nRenegSets; }
        else { o.cons = (const u8 (*)[16])v->cset; o.ncons = v->ncset; }
        memcpy(o.intervalIndex, v->intervalIndex, sizeof o.intervalIndex);
    }
    return v90_cp_build(&o, v->cpbuf);
}

static int apply_cp(v90p *v, int n, const u8 *bits)
{
    v90_cp cp;
    v90_cfg c;
    v90_cp_parse(bits, n, &cp);
    if (!cp.sync || !cp.crcOk || !cp.isCP) {
        sm_log(SM_LOG_WARN, "V90", "CP rejected (sync %d crc %d cp %d)", cp.sync, cp.crcOk, cp.isCP);
        return 0;
    }
    if (!v90_config_from_cp(cp.drn, cp.Sr, &c)) {
        sm_log(SM_LOG_WARN, "V90", "CP drn %d Sr %d is not a legal pair", cp.drn, cp.Sr);
        return 0;
    }
    v->cpData = cp; v->haveCpData = 1;
    v->cfg = c; v->rate = c.rate;
    v->lookahead = cp.ld;
    v->coefs = cp.coefs;
    memcpy(v->cset, cp.cons, sizeof v->cset); v->ncset = cp.ncons;
    memcpy(v->intervalIndex, cp.intervalIndex, sizeof v->intervalIndex);
    v->peerUpRates = cp.upRates;
    configure_downstream(v);
    v->cpApplied = 1;
    return 1;
}

static int build_mp_bits(v90p *v, int ack, int D)
{
    if (v->digital && !v->upCapLatched) {      /* the upstream rate MP offers: what V.34 measured */
        v->upCapLatched = 1;
        v->rateUp = v34_rx_cap(v->up);
        v->up->mpCap = (i32)v->rateUp; v->up->have_mpCap = 1;
    }
    return v90_mp_build(D, (int)JSROUND(v->rateUp / 2400), ack && v->cpApplied, up_rate_bits(v), v->mpbuf);
}

static int apply_mp(v90p *v, const u8 *bits)
{
    v90_mp mp;
    v90_mp_parse(bits, &mp);
    if (!mp.sync || !mp.crcOk) return 0;
    v->rateUp = mp.drn * 2400.0;
    if (!v->digital) { v->up->mpCap = (i32)v->rateUp; v->up->have_mpCap = 1; }
    v->mpSeen = 1;
    return 1;
}

/* ---- the V.34 pump's hooks ------------------------------------------------------------ */
static i32 upstream_symbol_rate(v90p *v)
{
    v34_p2 *p2 = v->up->p2;
    if (p2 && p2->peerInfo0.have && p2->peerInfo0.v[I0D_UP3429]) return 3429;
    if (p2 && p2->peerInfo1.have && !(p2->peerInfo1.v[I1C_MAX(4)] > 0) && p2->peerInfo1.v[I1C_MAX(3)] > 0) return 3000;
    return 3200;
}

static int hk_info0d(void *ctx, u8 *bits)
{
    v90p *v = (v90p *)ctx;
    u8 b0[64];
    i32 in[P2_MAX_FIELDS], o[P2_MAX_FIELDS];
    memset(in, 0, sizeof in); memset(o, 0, sizeof o);
    v34_info0_bits(v->up, b0);
    if (!v34_info_parse(&V34_INFO0, b0, in)) memset(in, 0, sizeof in);
    o[I0D_R2743] = in[I0_RATE2743]; o[I0D_R2800] = in[I0_RATE2800]; o[I0D_R3429] = in[I0_RATE3429];
    o[I0D_LOW3000] = in[I0_LOW3000]; o[I0D_HIGH3000] = in[I0_HIGH3000];
    o[I0D_LOW3200] = in[I0_LOW3200]; o[I0D_HIGH3200] = in[I0_HIGH3200];
    o[I0D_ALLOW3429] = in[I0_ALLOW3429];
    o[I0D_1664] = in[I0_1664];
    o[I0D_ACK] = in[I0_ACK];
    o[I0D_ATCODEC] = 1;
    o[I0D_ALAW] = v->aLaw ? 1 : 0;
    o[I0D_UP3429] = 1;
    return v34_info_build(&V90_INFO0D, o, bits);
}

static int hk_info1a(void *ctx, u8 *bits)
{
    v90p *v = (v90p *)ctx;
    i32 o[P2_MAX_FIELDS];
    int k, idx = -1;
    memset(o, 0, sizeof o);
    v->upRate = upstream_symbol_rate(v);
    for (k = 0; k < 6; k++) if (P2_SYMBOL_RATES[k] == v->upRate) { idx = k; break; }
    o[I1V_UINFO] = v->uInfo;
    o[I1V_UPRATE] = idx;
    o[I1V_MODE] = V90_MODE;
    return v34_info_build(&V90_INFO1A, o, bits);
}

static int hk_settle_digital(void *ctx, v34_p2 *p2, const v34_info *info1)
{
    v90p *v = (v90p *)ctx;
    i32 S;
    (void)p2;
    if (info1->v[I1V_MODE] != V90_MODE) {
        u8 b[80];
        v34_info v34;
        sm_bq t;
        sm_pevent e;
        v34_info_build(&V90_INFO1A, info1->v, b);
        memset(&v34, 0, sizeof v34);
        v34.have = v34_info_parse(&V34_INFO1A, b, v34.v) ? 1 : 0;
        v34_fallback_to_call(v->up, &v34);
        t = v->up->txq; v->up->txq = v->txq; v->txq = t;
        v->fellBack = 1;
        memset(&e, 0, sizeof e);
        e.type = PEV_FALLBACK; e.instance = &v->up->base; e.to = SM_V34;
        sm_proto_emit(&v->base, &e);
        return 0;
    }
    if (info1->v[I1V_UINFO] >= V90_UINFO_MIN && info1->v[I1V_UINFO] <= V90_UINFO_MAX) {
        v->uInfo = (int)info1->v[I1V_UINFO];
        v->sdW = 16 + v->uInfo;
    }
    S = info1->v[I1V_UPRATE] >= 0 && info1->v[I1V_UPRATE] < 6 ? P2_SYMBOL_RATES[info1->v[I1V_UPRATE]] : 0;
    if (S == 3000 || S == 3200 || S == 3429) { v34_use_symbol_rate(v->up, S); v->up->negotiatedSymbolRate = S; }
    return 0;
}

static void install_phase3_tail(v90p *v);

static int hk_settle_analogue(void *ctx, v34_p2 *p2, const v34_info *info1)
{
    v90p *v = (v90p *)ctx;
    v34_p2 *q = v->up->p2;
    (void)p2; (void)info1;
    if (v->upRate) { v34_use_symbol_rate(v->up, v->upRate); v->up->negotiatedSymbolRate = v->upRate; }
    if (q && q->peerInfo1.have && v->upRate) {
        int k = v->upRate == 3000 ? 3 : v->upRate == 3200 ? 4 : 5;
        v34_set_tx_shaping(v->up, (int)q->peerInfo1.v[I1C_PRE(k)], (int)q->peerInfo1.v[I1C_MINPR]);
    }
    if (q && q->peerInfo0.have) { v->law = q->peerInfo0.v[I0D_ALAW] ? 1 : 0; v->maxPower = (int)q->peerInfo0.v[I0D_MAXPOWER]; }
    install_phase3_tail(v);
    return 0;
}

static int hk_sbarD(void *ctx) { return ((v90p *)ctx)->sbarDSeen; }
static int hk_jdReceived(void *ctx) { return ((v90p *)ctx)->jdReceived; }
static int hk_jprimeD(void *ctx) { return ((v90p *)ctx)->jprimeDSeen; }
static int hk_dilDone(void *ctx)
{
    v90p *v = (v90p *)ctx;
    return v->digital ? v->dilSymsSeen >= v->dilSyms : v->dilChosen;
}
static int hk_rbarSeen(void *ctx) { return ((v90p *)ctx)->rbarSeen; }
static int hk_mpSeen(void *ctx) { return ((v90p *)ctx)->mpSeen; }
static int hk_mpDone(void *ctx) { v90p *v = (v90p *)ctx; return v->mpPrimeSeen || v->p4Stage == P4S_ED; }
static int hk_cptBits(void *ctx, const u8 **bits) { v90p *v = (v90p *)ctx; int n = build_cp_bits(v, 1, 0); *bits = v->cpbuf; return n; }
static int hk_cpBits(void *ctx, int ack, const u8 **bits) { v90p *v = (v90p *)ctx; int n = build_cp_bits(v, 0, ack); *bits = v->cpbuf; return n; }
static int hk_ackSeen(void *ctx) { return ((v90p *)ctx)->cpPrimeSeen; }

static int startup_retrain(v90p *v, const char *what)
{
    if (v->retraining && !v->resumed) return 1;
    if (!(v->up->p2 && v->up->p2->peerInfo0.have) || v->startupRetrains >= START_RETRAINS) return 0;
    v->startupRetrains++;
    v->retraining = 1; v->resumed = 0;
    strcpy(v->whyBuf, "no ");
    strncat(v->whyBuf, what, sizeof v->whyBuf - 4);
    emit(v, PEV_RETRAIN, v->whyBuf);
    return 1;
}
static int hk_startup_timeout(void *ctx, const char *what) { return startup_retrain((v90p *)ctx, what); }

static void install_phase3_tail(v90p *v)
{
    v34_hooks *h = &v->up->hk;
    v90_dil_design(v->law, v->uInfo, &v->dil); v->haveDil = 1;
    h->njaBits = v90_dil_build(&v->dil, v->jabuf);
    h->jaBits = v->jabuf;
    v->dilSyms = v90_dil_count(&v->dil);
    h->dilRequested = v->dil.n > 0;
    h->sbarD = hk_sbarD; h->jdReceived = hk_jdReceived; h->jprimeD = hk_jprimeD; h->dilDone = hk_dilDone;
    v34_set_phase3_tail(v->up);
}

/* ---- the digital modem's transmitter -------------------------------------------------- */
static int tx_bit(v90p *v)
{
    int by;
    if (v->txWarmup > 0) { v->txWarmup--; return scramble(&v->scr, v->txTap, 1); }
    if (v->txFrameLen) {
        int b = v->txFrame[v->txFramePos++];
        if (v->txFramePos >= v->txFrameLen) v->txFrameLen = 0;
        return scramble(&v->scr, v->txTap, b);
    }
    if (v->user) return scramble(&v->scr, v->txTap, v->user->next_bit(v->user->ctx));
    by = sm_bq_shift(&v->txq);
    if (by >= 0) {
        int k;
        v->txFrame[0] = 0;
        for (k = 0; k < 8; k++) v->txFrame[1 + k] = (u8)((by >> k) & 1);
        v->txFrame[9] = 1;
        v->txFrameLen = 10; v->txFramePos = 1;
        return scramble(&v->scr, v->txTap, 0);
    }
    return scramble(&v->scr, v->txTap, 1);       /* idle mark */
}

static void load_dil_segment(v90p *v)
{
    v->segLen = 0; v->segPos = 0;
    if (!v->haveDil || !v->dil.n) return;
    if (!v->haveDilSegs) { v->haveDilSegs = 1; v->dilSeg = 0; }
    v->segCur = v->dilSeg;
    v->segLen = v90_dil_seg_len(&v->dil, v->segCur);
    v->dilSeg = (v->dilSeg + 1) % v->dil.n;
}

static int analogue_s_seen(v90p *v)
{
    v34_p3rx *p3 = &v->up->p3;
    return p3->sCount > v->sAtJd && p3->runKind == V34_RK_S && p3->runLen >= S_REPLY_SYMBOLS;
}

static int far_sbar_seen(v90p *v)
{
    v34p *u = v->up;
    return u->have_reneg && u->rn_rxStarted && u->p3.sbarCount > 0;
}

static void enter_phase4(v90p *v)
{
    v->txStage = TS_P4;
    v34_p3_drop(v->up, v->up->p3.nbits);
    v->p4Stage = P4S_RI;
    v->p4N = 0; v->p4Reps = 0; v->nP4Bits = v->p4BitPos = 0;
    v->nP4Syms = v->p4SymPos = 0; v->p4TrainStarted = 0; v->p4Flushed = 0;
}

static void reneg_done(v90p *v)
{
    if (!v->haveReneg || !v->rnTxDone || !v->upReady || !v->cpApplied) return;
    v->haveReneg = 0;
    sm_log(SM_LOG_INFO, "V90", "renegotiated: %.0f down, %.0f up", v->rate, v->rateUp);
}

static int enter_data(v90p *v)
{
    if (!v->cpApplied || !v->coder) return 0;
    v90_coder_reset(v->coder);
    v->scr = 0;
    v->txWarmup = V90_B1D_FRAMES * v->cfg.D;
    v->txStage = TS_DATA;
    v->ntxs = v->txsPos = 0;
    if (v->haveReneg) { v->rnTxDone = 1; reneg_done(v); }
    return 1;
}

static int p4_next_sequence(v90p *v)
{
    int D = v->cfgT.D;
    int capped = !v->haveReneg && v->p4Reps >= P4_MP_MAX_REPS && v->p4StageSyms >= P4_MP_MAX_S * 8000L;
    if (v->p4Stage == P4S_MP && v->p4Reps >= P4_SEQ_MIN_REPS && (v->cpApplied || capped)) {
        v->p4Stage = P4S_MPP; v->p4Reps = 0; v->p4StageSyms = 0;
    }
    if (v->p4Stage == P4S_MPP && v->p4Reps >= P4_SEQ_MIN_REPS && (v->cpPrimeSeen || capped)) {
        v->p4Stage = P4S_ED; v->p4Reps = 0; v->p4StageSyms = 0;
    }
    if (v->p4Stage == P4S_ED) {
        if (v->p4Reps >= 1) return 0;          /* §9.4.1.5: one Ed, then B1d */
        v->p4Reps++;
        v->nP4Bits = V90_ED_FRAMES * D; v->p4BitPos = 0;
        memset(v->txP4Bits, 0, (size_t)v->nP4Bits);
        return 1;
    }
    v->p4Reps++;
    v->nP4Bits = build_mp_bits(v, v->p4Stage == P4S_MPP, D);
    memcpy(v->txP4Bits, v->mpbuf, (size_t)v->nP4Bits); v->p4BitPos = 0;
    v->p4StageSyms += ((v->nP4Bits + D - 1) / D) * 6;
    return 1;
}

/* one training-constellation symbol; mp: the bits come from MP, MP' and Ed, else TRN2d's ones */
static i32 p4_frame(v90p *v, int mp)
{
    if (v->p4SymPos >= v->nP4Syms) {
        if (!v->p4TrainStarted) { v->p4TrainStarted = 1; v->scr3 = 0; v90_coder_reset(v->coderT); }
        for (;;) {
            u8 bits[48];
            int n = v->cfgT.D, i;
            for (i = 0; i < n; i++) {
                if (!mp) { bits[i] = (u8)scramble(&v->scr3, v->txTap, 1); continue; }
                if (v->p4BitPos >= v->nP4Bits && !p4_next_sequence(v)) {
                    v->nP4Bits = n; v->p4BitPos = 0; memset(v->txP4Bits, 1, (size_t)n);
                }
                bits[i] = (u8)scramble(&v->scr3, v->txTap, v->txP4Bits[v->p4BitPos++]);
            }
            if (v90_encode(v->coderT, bits, v->txP4Syms)) { v->nP4Syms = 6; v->p4SymPos = 0; break; }
        }
    }
    v->p4N++;
    return v->txP4Syms[v->p4SymPos++];
}

static int p4_symbol(v90p *v, i32 *s)
{
    int u = v->uInfo, k;
    for (;;) switch (v->p4Stage) {
    case P4S_RI:
        if (v->p4N >= V90_R_MIN_SYMBOLS && v->cptSeen && v->p4N % V90_R_PERIOD == 0) {
            v->p4Stage = P4S_RBARI; v->p4N = 0; continue;
        }
        *s = signed_cw(u, V90_R_SIGNS[v->p4N++ % V90_R_PERIOD], v->txMag); return 1;
    case P4S_RD:
        if (v->p4N >= RD_SYMBOLS) { v->p4Stage = P4S_RBARD; v->p4N = 0; continue; }
        k = (int)(v->p4N++ % V90_R_PERIOD);
        *s = signed_cw((int)v->rdCodes[k], V90_R_SIGNS[k], v->txMag); return 1;
    case P4S_RBARD:
        if (v->p4N >= V90_RBAR_SYMBOLS) {
            if (v->haveReneg) v->rbardAt = v->rxSamples;
            v->p4Stage = P4S_TRN2D; v->p4N = 0; continue;
        }
        k = (int)(v->p4N++ % V90_R_PERIOD);
        *s = signed_cw((int)v->rdCodes[k], V90_RBAR_SIGNS[k], v->txMag); return 1;
    case P4S_RBARI:
        if (v->p4N >= V90_RBAR_SYMBOLS) { v->p4Stage = P4S_TRN2D; v->p4N = 0; continue; }
        *s = signed_cw(u, V90_RBAR_SIGNS[v->p4N++ % V90_R_PERIOD], v->txMag); return 1;
    case P4S_TRN2D:
        if (v->p4N >= V90_TRN2D_SYMBOLS) {
            v->p4Stage = P4S_MP; v->p4N = 0; v->p4Reps = 0; v->p4StageSyms = 0; v->nP4Bits = v->p4BitPos = 0;
            continue;
        }
        *s = p4_frame(v, 0); return 1;
    case P4S_MP: case P4S_MPP: case P4S_ED: {
        int spent = v->p4SymPos >= v->nP4Syms && v->p4BitPos >= v->nP4Bits;
        if (spent && !p4_next_sequence(v)) {
            if (!v->p4Flushed) {
                int n;
                v->p4Flushed = 1;
                n = v90_flush(v->coderT, v->txP4Syms, 64);
                if (n) { v->nP4Syms = n; v->p4SymPos = 0; continue; }
            }
            return 0;
        }
        *s = p4_frame(v, 1); return 1;
    }
    default:
        return 0;
    }
}

static void reneg_tx_digital(v90p *v)
{
    int k;
    v90_cfg t;
    v->rnTxStarted = 1;
    for (k = 0; k < 6; k++) {
        int i = v->cpt.intervalIndex[k];
        v90_cons_build(&v->tmpC[k], i < v->cpt.ncons ? v->cpt.cons[i] : v->cpt.cons[0], 0);
    }
    if (v90_training_config(v->cpt.drn, v->cpData.Sr, &t)) {
        v->cfgT = t;
        coder_from_tmp(v, &v->coderT, &v->cfgT, &v->cpData.coefs, v->cpData.ld, v->txMag);
    }
    for (k = 0; k < 6; k++) v->rdCodes[k] = v->coder->C[k].members[0];
    v->txStage = TS_P4; v->p4Stage = P4S_RD;
    v->p4N = 0; v->p4Reps = 0; v->nP4Bits = v->p4BitPos = 0;
    v->nP4Syms = v->p4SymPos = 0; v->p4TrainStarted = 0; v->p4Flushed = 0;
}

static void jd_rates(v90p *v, double *out, int *n)
{
    double all[V90_JD_RATES + 2];
    int m = legal_rates(all), k;
    *n = 0;
    for (k = 0; k < m; k++) if (all[k] <= v->rate + 1) out[(*n)++] = all[k];
}

static void generate_digital(v90p *v, float *out, i32 count)
{
    i32 c;
    if (v->txStage == TS_PHASE2) {
        if (!v34_phase2_complete(v->up)) { v->up->base.ops->generate(&v->up->base, out, count); return; }
        v->txStage = TS_GAP; v->txGapN = 0;
    }
    memset(out, 0, sizeof(float) * (size_t)count);
    for (c = 0; c < count; c++) {
        switch (v->txStage) {
        case TS_TONE: {
            i32 n;
            if (v->v8Done) { v->txStage = TS_PHASE2; generate_digital(v, out, count); return; }
            n = v->txN++;
            if (n >= ANS_TONE_SAMPLES) { v->txStage = TS_PHASE2; generate_digital(v, out, count); return; }
            out[c] = (float)(sin(2 * SM_PI * ANS_TONE_FREQ * n / SR) * TONE_AMP);
            break;
        }
        case TS_GAP:
            v->txGapN++;
            if (v->txGapN >= CONNECT_GAP && v->jaSeen) {
                v->txStage = TS_SD; v->txSdRep = 0; v->ntxs = v->txsPos = 0;
                v->scr = 0; v->txWarmup = WARMUP_BITS;
            }
            break;
        case TS_SD: {
            if (v->txsPos >= v->ntxs) {
                i32 W;
                int inv;
                if (v->txSdRep >= SD_NORMAL_REPS + SD_INVERTED_REPS) {
                    v->txStage = TS_TRN1D; v->txTrnN = 0; v->scr3 = 0;   /* §8.4.5 */
                    c--; continue;
                }
                inv = v->txSdRep >= SD_NORMAL_REPS;
                W = v->txMag[v->sdW];
                v->txs[0] = W; v->txs[1] = 0; v->txs[2] = W; v->txs[3] = -W; v->txs[4] = 0; v->txs[5] = -W;
                if (inv) { int k; for (k = 0; k < 6; k++) v->txs[k] = -v->txs[k]; }
                v->ntxs = 6; v->txsPos = 0;
                v->txSdRep++;
            }
            out[c] = to_float(v->txs[v->txsPos++]);
            break;
        }
        case TS_TRN1D: {
            int sign;
            if (v->txTrnN >= TRN1D_SYMBOLS) {
                v->txStage = TS_JD; v->txJdRep = 0; v->njd = v->jdPos = 0;
                v->sAtJd = v->up->p3.sCount;
                c--; continue;
            }
            sign = scramble(&v->scr3, v->txTap, 1);
            v->lastP3Sign = sign;
            v->txTrnN++;
            out[c] = to_float(signed_cw(v->uInfo, sign, v->txMag));
            break;
        }
        case TS_JD: case TS_JPRIMED: {
            int bit, sign;
            if (v->jdPos >= v->njd) {
                if (v->txStage == TS_JD) {
                    if (analogue_s_seen(v)) {
                        v->txStage = TS_JPRIMED;
                        memset(v->jdBits, 0, JPRIME_BITS); v->njd = JPRIME_BITS; v->jdPos = 0;
                    } else {
                        double r[V90_JD_RATES + 2];
                        int nr;
                        v->txJdRep++;
                        jd_rates(v, r, &nr);
                        v90_jd_build(r, nr, v->lookahead ? v->lookahead : 1, v->jdBits);
                        v->njd = V90_JD_BITS; v->jdPos = 0;
                    }
                } else {
                    load_dil_segment(v);
                    if (v->segLen) { v->txStage = TS_DIL; c--; continue; }
                    enter_phase4(v);
                    c--; continue;
                }
            }
            bit = scramble(&v->scr3, v->txTap, v->jdBits[v->jdPos++]);
            sign = v->lastP3Sign ^ bit;           /* differential */
            v->lastP3Sign = sign;
            out[c] = to_float(signed_cw(v->uInfo, sign, v->txMag));
            break;
        }
        case TS_DIL: {
            int u, sg;
            if (v->segPos >= v->segLen) {
                if (v->up->p3.sbarCount >= 3) { enter_phase4(v); c--; continue; }
                load_dil_segment(v);
                if (!v->segLen) { enter_phase4(v); c--; continue; }
            }
            v90_dil_sym(&v->dil, v->segCur, v->segPos++, &u, &sg);
            out[c] = to_float(signed_cw(u, sg > 0, v->txMag));
            break;
        }
        case TS_P4: {
            i32 s;
            if (!p4_symbol(v, &s)) {
                if (!enter_data(v)) v->p4Reps = 0;
                c--; continue;
            }
            out[c] = to_float(s);
            break;
        }
        case TS_DATA: {
            if (v->txsPos >= v->ntxs && v->haveReneg && !v->rnTxStarted && (v->rnInitiating || far_sbar_seen(v))) {
                reneg_tx_digital(v);
                c--; continue;
            }
            while (v->txsPos >= v->ntxs) {
                u8 bits[48];
                int i;
                for (i = 0; i < v->cfg.D; i++) bits[i] = (u8)tx_bit(v);
                if (v90_encode(v->coder, bits, v->txs)) { v->ntxs = 6; v->txsPos = 0; }
            }
            out[c] = to_float(v->txs[v->txsPos++]);
            break;
        }
        default:
            break;
        }
    }
}

static int begin_reneg_digital(v90p *v, int initiating)
{
    if (!v->digital || !v->ready || v->retraining || v->haveReneg) return 0;
    v->renegotiations++;
    v->haveReneg = 1; v->rnInitiating = initiating; v->rnTxStarted = 0; v->rnTxDone = 0;
    v->rnAt = v->rxSamples; v->rbardAt = -1; v->sbarAt = -1;
    v->cpApplied = 0; v->cpPrimeSeen = 0;
    v34_p3_drop(v->up, v->up->p3.nbits);
    v->cpScan = v->up->p3.trimmed;
    v->upReady = 0;
    v->up->mpCap = (i32)v->rateUp; v->up->have_mpCap = 1;     /* the upstream rate stays MP's */
    sm_log(SM_LOG_INFO, "V90", "renegotiate (%s)", initiating ? "asked" : "far end");
    return 1;
}

/* ---- ready, retrain, the line watch ------------------------------------------------- */
static void maybe_ready(v90p *v)
{
    if (v->ready) return;
    if (v->digital) { if (!v->cpApplied || !v->upReady) return; }
    else if (v->dataStart < 0) return;
    v->ready = 1;
    v->retraining = 0;
    emit(v, PEV_READY, 0);
}

static int v90_retrain_op(sm_proto *b)
{
    v90p *v = (v90p *)b;
    if (!v->ready || v->retraining) return 0;
    v->retraining = 1;
    emit(v, PEV_RETRAIN, "asked");
    return 1;
}

static void watch_data(v90p *v, i32 sinceAuto)
{
    int k;
    if (!v->haveWatch) { v->haveWatch = 1; v->wAutoDown = 0; v->wClock = 0; }
    v->wD = 0;
    for (k = 0; k < 6; k++) { double q = v->coder->C[k].dmin / V90_SPACING; v->wD += q * q; }
    v->wE = v->wP = v->wPRef = 0; v->wN = v->wDeg = v->wCol = v->wGood = 0;
    v->wSinceAuto = sinceAuto; v->wForLine = 0;
    if (!(v->bestRate >= v->rate)) v->bestRate = v->rate;
}

typedef struct { const double *rates; int n; } en_ctx;
static int rate_enabled(void *ctx, int drn)
{
    const en_ctx *e = (const en_ctx *)ctx;
    int k;
    for (k = 0; k < e->n; k++) if (fabs(e->rates[k] - (drn + 20) * 8000.0 / 6) < 1) return 1;
    return 0;
}

static void start_reneg_analogue(v90p *v, int initiating)
{
    v->renegotiations++;
    v->haveReneg = 1; v->rnInitiating = initiating; v->rnTxStarted = 0; v->rnTxDone = 0;
    v->rnAt = v->rxSamples; v->rbardAt = -1; v->sbarAt = -1;
    v->mpSeen = 0; v->mpPrimeSeen = 0;
    sm_log(SM_LOG_INFO, "V90", "renegotiate (%s)", initiating ? "asked" : "far end");
}

static int reneg_analogue(v90p *v, double maxBps, double noise)
{
    double legal[V90_JD_RATES + 2], rates[V90_JD_RATES + 2];
    const double *offered;
    int nl = legal_rates(legal), no, n = 0, k, j, have = 0;
    v90_cfg c;
    if (!v->ready || v->retraining || v->haveReneg) return 0;
    offered = v->npeerDown ? v->peerDown : legal;
    no = v->npeerDown ? v->npeerDown : nl;
    for (k = 0; k < nl; k++) {
        int ok = 0;
        if (legal[k] > (maxBps ? maxBps : v->rate) + 1) continue;
        for (j = 0; j < no; j++) if (fabs(offered[j] - legal[k]) < 1) ok = 1;
        if (ok) rates[n++] = legal[k];
    }
    if (v->route) {
        v90_route *r = SM_NEW(v90_route);
        v90_choice *ch = SM_NEW(v90_choice);
        en_ctx e;
        *r = *v->route;
        if (noise) for (k = 0; k < V90_UCODES; k++) r->spread[k] = SM_MAX(r->spread[k], noise);
        e.rates = rates; e.n = n;
        if (v90_dil_choose(r, v->law, v->maxPower, rate_enabled, &e, ch) && v90_config_from_cp(ch->data.drn, 0, &c)) {
            have = 1;
            for (k = 0; k < 6; k++) v90_mask_from(v->renegSets[k], ch->data.set[k], ch->data.size[k]);
            v->nRenegSets = 6; v->haveRenegSets = 1;
        }
        free(ch); free(r);
    }
    for (k = n - 1; k >= 0 && !have; k--)
        have = v90_make_config(rates[k], v->cfg.Sr, &c) || v90_make_config(rates[k], -1, &c);
    if (!have) return 0;
    v->renegCfg = c; v->haveRenegCfg = 1;
    start_reneg_analogue(v, 1);
    v->rnTxStarted = 1; v->sbarAt = v->rxSamples;
    v34_send_reneg_v90(v->up);
    return 1;
}

/* the analogue modem's watch on its downstream: retrain on a collapse, step the rate down or back up */
static int line_watch(v90p *v, const i32 *x)
{
    double p = 0;
    int k;
    i32 n;
    if (v->digital || !v->ready || v->retraining || v->haveReneg) return 0;
    if (!v->haveWatch) watch_data(v, W_GRACE);
    if (++v->wClock >= W_FORGET) { v->wClock = 0; if (v->watchRetrains > 0) v->watchRetrains--; }
    if (v->wSinceAuto < W_GRACE) v->wSinceAuto++;
    for (k = 0; k < V90_SYMS; k++) p += (double)x[k] * x[k];
    n = SM_MIN(++v->wN, W_SMOOTH);
    v->wE += (v->coder->frameErr - v->wE) / n; v->wP += (p - v->wP) / n;
    if (v->wN == W_SETTLE) v->wPRef = v->wP;
    if (v->wN < W_SMOOTH || !v->wD) return 0;
    v->wDeg = v->wE > 2 * v->wD ? v->wDeg + 1 : 0;
    v->wGood = 4 * v->wE < v->wD ? v->wGood + 1 : 0;
    v->wCol = v->wE > 16 * v->wD ? v->wCol + 1 : 0;
    if (v->wDeg >= W_DEG || v->wCol >= W_COL) {
        int moved = v->wPRef > 0 && (v->wP > 2 * v->wPRef || 2 * v->wP < v->wPRef);
        const char *why = v->wCol >= W_COL ? "line collapsed" : moved ? "line level moved" : v->wSinceAuto < W_GRACE ? "line still degraded" : 0;
        double legal[V90_JD_RATES + 2], lower = 0;
        int nl = legal_rates(legal);
        v->wDeg = 0; v->wAutoDown = 1;
        if (why && v->watchRetrains < W_RETRAINS) {
            v->watchRetrains++;
            v->retraining = 1;
            emit(v, PEV_RETRAIN, why);
            return 1;
        }
        for (k = 0; k < nl; k++) if (legal[k] < v->rate - 1) lower = legal[k];
        if (lower && reneg_analogue(v, lower, sqrt(v->wE / V90_SYMS) * PCM_TO_LEVEL)) v->wForLine = 1;
    } else if (v->wGood >= W_UP && v->wAutoDown && v->wSinceAuto >= W_GRACE && v->rate < v->bestRate) {
        v->wGood = 0;
        if (reneg_analogue(v, v->bestRate, 0)) { v->wAutoDown = 0; v->wForLine = 1; }
    }
    return 0;
}

/* ---- the digital modem's receiver: V.34 upstream, with Ja and CP read off Phase 3 ----- */
static void hunt_ja(v90p *v)
{
    v34_p3rx *q = &v->up->p3;
    const u8 *b = q->bits;
    i32 i;
    if (v->jaSeen || !b || q->nbits < 64) return;
    for (i = 0; i + 64 <= q->nbits; i++) {
        int k, sync = 1, n, lsp, ltp, len, s, ok;
        v90_dil d;
        for (k = 0; k < 17 && sync; k++) if (b[i + k] != 1) sync = 0;
        if (!sync) continue;
        n = (int)bf_get(b + i, 18, 25); lsp = (int)bf_get(b + i, 35, 41) + 1; ltp = (int)bf_get(b + i, 43, 49) + 1;
        len = v90_dil_length(lsp, ltp, n);
        if (i + len > q->nbits) continue;
        v90_dil_parse(b + i, &d, &s, &ok);
        if (!s || !ok || d.n != n) continue;
        v->dil = d; v->haveDil = 1; v->haveDilSegs = 0;
        v->jaSeen = 1;
        v34_p3_drop(v->up, i + 1);
        return;
    }
}

static int cp_accept(void *ctx, const u8 *b, i32 nbits, i32 at)
{
    int *nHit = (int *)ctx, n = v90_cp_count(b, nbits, at), crcStart;
    if (n < 0) return -1;              /* the fixed fields are still arriving */
    if (!n) return 0;
    if (at + v90_cp_length(n) > nbits) return -1;
    crcStart = V90_CP_FIXED_END + n * V90_CP_CONST_BITS;
    if (v90_cp_crc(b, n, at) != bf_get(b, (int)at + crcStart + 1, (int)at + crcStart + 16)) return 0;
    *nHit = n;
    return 1;
}

static void hunt_cp(v90p *v)
{
    v34_p3rx *q = &v->up->p3;
    int nHit = 0;
    i32 at, scanned, len;
    v90_cp cp;
    if (v->cpPrimeSeen || (v->txStage != TS_P4 && v->txStage != TS_DATA)) return;
    if (!q->bits) return;
    if (v->cpP3gen != q->gen) { v->cpP3gen = q->gen; v->cpScan = q->trimmed; }
    at = v90_find(q->bits, q->nbits, v->cpScan - q->trimmed, v90_cp_length(1), BF_SYNC_BITS, cp_accept, &nHit, &scanned);
    v->cpScan = scanned + q->trimmed;
    if (at < 0) return;
    len = v90_cp_length(nHit);
    v90_cp_parse(q->bits + at, nHit, &cp);
    if (!cp.isCP) {
        if (!v->cptSeen) { v->cptSeen = 1; configure_training(v, &cp); }
    } else {
        if (cp.ack) v->cpPrimeSeen = 1;
        if (!v->cpApplied) apply_cp(v, nHit, q->bits + at);
    }
    v34_p3_drop(v->up, at + len);
    v->cpScan = q->trimmed;
}

static void ec_watch_far(v90p *v, const float *x, i32 n)
{
    v34p *u = v->up;
    double p = 0;
    i32 i;
    if (u->ecSpan_trnStart < 0 || u->ecSpan_trnEnd >= 0 ||
        u->ecRx < u->ecSpan_trnStart + SM_MAX((double)EC_FAR_SETTLE, u->rtdSamples + 400)) return;
    for (i = 0; i < n; i++) p += (double)x[i] * x[i];
    p /= n ? n : 1;
    if (!v->haveEcFar) { v->haveEcFar = 1; v->ecFarFloor = p; }
    v->ecFarFloor = p < v->ecFarFloor ? p : v->ecFarFloor + 0.02 * (p - v->ecFarFloor);
    if (p > EC_FAR_RISE * v->ecFarFloor || u->ecRx - u->ecSpan_trnStart > EC_TRAIN_MAX) u->ecSpan_trnEnd = u->ecRx;
}

/* ---- the analogue modem's receiver: PCM codewords off the line ------------------------- */
static int sd_matches(const i32 *x, double W, int inverted)
{
    int sgn = inverted ? -1 : 1;
    double w = sgn * (double)x[0], tol;
    if (!(w > W * 0.2 && w < W * 1.26)) return 0;
    tol = SM_MAX(w * 0.15, 32.0);
#define NEAR(a, b) (fabs((double)(a) - (b)) <= tol)
    return labs(x[1]) <= SD_ZERO_TOL && NEAR(x[2], sgn * w) && NEAR(x[3], -sgn * w) &&
           labs(x[4]) <= SD_ZERO_TOL && NEAR(x[5], -sgn * w);
#undef NEAR
}

static int is_sd_group(const i32 *x) { return labs(x[1]) <= SD_ZERO_TOL && labs(x[4]) <= SD_ZERO_TOL; }

static int r_polarity(const i32 *x, const double *mags)
{
    int ok = 0, inv = 0, k;
    for (k = 0; k < V90_SYMS; k++) {
        double mag = mags[k], want = V90_R_SIGNS[k] ? mag : -mag, tol = SM_MAX(mag * 0.15, 32.0);
        if (fabs(x[k] - want) <= tol) ok++;
        if (fabs(x[k] + want) <= tol) inv++;
    }
    return ok >= R_MATCH ? 1 : inv >= R_MATCH ? 0 : -1;
}

static void rx_drop(v90p *v, i32 n)
{
    memmove(v->rx, v->rx + n, sizeof(float) * (size_t)(v->rxLen - n));
    v->rxLen -= n; v->rxBase += n;
}

static void hunt_sd(v90p *v)
{
    const double W = V90_MAG[v->sdW];
    i32 endAbs = v->rxBase + v->rxLen - 3 * V90_SYMS, x[6];
    if (v->huntPos < v->rxBase) v->huntPos = v->rxBase;
    for (; v->huntPos <= endAbs; v->huntPos++) {
        i32 p = v->huntPos - v->rxBase;
        int r, k, good = 1;
        for (r = 0; r < 3 && good; r++) {
            for (k = 0; k < V90_SYMS; k++) x[k] = from_float(v->rx[p + r * V90_SYMS + k]);
            if (!sd_matches(x, W, 0)) good = 0;
        }
        if (good) { v->sdLocked = 1; v->sdPhase = v->huntPos; return; }
    }
}

static void resync(v90p *v)
{
    v->sdLocked = 0; v->dataStart = -1; v->sdGroups = 0; v->framesDone = 0;
    v->p3Stage = P3S_SD;
    v->sbarDSeen = 0; v->jdReceived = 0; v->jprimeDSeen = 0;
    v->p4Stage = P4S_NONE; v->rPolarity = -1; v->rbarSeen = 0; v->rUnits = 0;
    v->mpPrimeSeen = 0; v->desSettle = 0; v->cpPrimeSeen = 0;
    v->np4Bits = 0; v->p4Scan = 0;
    v->dilSymsSeen = 0; v->dilPos = 0; v->np3Bits = 0;
    v->p3PrevSign = -1;
    v->p3Des = 0;
}

static void hunt_jd(v90p *v)
{
    u8 *b = v->p3Bits;
    int i, k;
    for (i = 0; i + V90_JD_BITS <= v->np3Bits; i++) {
        int sync = 1;
        v90_jd jd;
        for (k = 0; k < 17 && sync; k++) if (b[i + k] != 1) sync = 0;
        if (!sync) continue;
        v90_jd_parse(b + i, &jd);
        if (!jd.sync || !jd.crcOk) continue;
        v->jdReceived = 1;
        v->sbarDSeen = 1;
        memcpy(v->peerDown, jd.rates, sizeof v->peerDown); v->npeerDown = jd.nrates;
        v->p3Stage = P3S_JD;
        memmove(b, b + i + V90_JD_BITS, (size_t)(v->np3Bits - i - V90_JD_BITS));
        v->np3Bits -= i + V90_JD_BITS;
        return;
    }
}

static void free_cands(v90p *v)
{
    int k;
    for (k = 0; k < v->ncand; k++) SM_FREE(v->cand[k].gs);
    SM_FREE(v->cand); v->ncand = 0; v->haveCand = 0;
}

static void hunt_jprime_d(v90p *v)
{
    u8 *b = v->p3Bits;
    for (;;) {
        int k, zeros = v->np3Bits >= JPRIME_BITS;
        for (k = 0; k < JPRIME_BITS && zeros; k++) if (b[k]) zeros = 0;
        if (zeros) {
            i32 L = 0, s, i;
            v->jprimeDSeen = 1;
            v->p3Stage = P3S_DIL;
            L = v->haveDil ? v90_dil_count(&v->dil) : 0;
            SM_FREE(v->dilSentU); SM_FREE(v->dilSentS); SM_FREE(v->dilFed);
            v->dilL = L;
            if (L) {
                v->dilSentU = SM_NEWN(u8, L); v->dilSentS = SM_NEWN(signed char, L); v->dilFed = SM_NEWN(u8, L);
                for (s = 0, L = 0; s < v->dil.n; s++) {
                    i32 n = v90_dil_seg_len(&v->dil, s);
                    for (i = 0; i < n; i++, L++) {
                        int u, sg;
                        v90_dil_sym(&v->dil, (int)s, (int)i, &u, &sg);
                        v->dilSentU[L] = (u8)u; v->dilSentS[L] = (signed char)sg;
                    }
                }
            }
            if (!v->dilAn) v->dilAn = SM_NEW(v90_analysis);
            memset(v->dilAn, 0, sizeof *v->dilAn);
            v->dilFedN = 0;
            free_cands(v);
            v->dilChosen = 0; v->dilMiss = 0; v->dilGap = 0; v->dilOver = 0;
            v->dilPos = -1;
            v->np3Bits = 0;
            return;
        }
        if (v->np3Bits < V90_JD_BITS) return;
        memmove(b, b + V90_JD_BITS, (size_t)(v->np3Bits - V90_JD_BITS));   /* another whole Jd */
        v->np3Bits -= V90_JD_BITS;
    }
}

static void p3_downstream(v90p *v, const i32 *x)
{
    int k;
    for (k = 0; k < V90_SYMS; k++) {
        int sign = x[k] > 0 ? 1 : 0, bit;
        if (v->p3PrevSign < 0) { v->p3PrevSign = sign; continue; }
        bit = sign ^ v->p3PrevSign;
        v->p3PrevSign = sign;
        v->p3Bits[v->np3Bits++] = (u8)descramble(&v->p3Des, v->rxTap, bit);
    }
    if (v->np3Bits > P3BITS_CAP) {
        memmove(v->p3Bits, v->p3Bits + (v->np3Bits - P3BITS_CAP), P3BITS_CAP);
        v->np3Bits = P3BITS_CAP;
    }
    if (!v->jdReceived) hunt_jd(v);
    else if (!v->jprimeDSeen) hunt_jprime_d(v);
}

static void apply_dil(v90p *v)
{
    double legal[V90_JD_RATES + 2], rates[V90_JD_RATES + 2], top;
    const double *offered;
    int nl = legal_rates(legal), no, n = 0, k, j;
    v90_route *route;
    v90_choice *ch;
    en_ctx e;
    v90_cp cp;
    v->dilChosen = 1;
    route = SM_NEW(v90_route);
    v90_analysis_route(v->dilAn, route);
    offered = v->npeerDown ? v->peerDown : legal;
    no = v->npeerDown ? v->npeerDown : nl;
    if (!v->configuredDown) v->configuredDown = v->cfg.rate;
    top = v->configuredDown;
    for (k = 0; k < nl; k++) {
        int ok = 0;
        if (legal[k] > top + 1) continue;
        for (j = 0; j < no; j++) if (fabs(offered[j] - legal[k]) < 1) ok = 1;
        if (ok) rates[n++] = legal[k];
    }
    e.rates = rates; e.n = n;
    ch = SM_NEW(v90_choice);
    if (!v90_dil_choose(route, v->law, v->maxPower, rate_enabled, &e, ch)) { free(ch); free(route); return; }
    SM_FREE(v->route);
    v->route = route;
    v90_config_from_cp(ch->data.drn, 0, &v->cfg);
    v->rate = v->cfg.rate;
    for (k = 0; k < 6; k++) v90_mask_from(v->cset[k], ch->data.set[k], ch->data.size[k]);
    v->ncset = 6;
    for (k = 0; k < 6; k++) v->intervalIndex[k] = k;
    v->haveTrain = 1; v->trainDrn = ch->training.drn; v->trainN = 6;
    for (k = 0; k < 6; k++) { v90_mask_from(v->trainCons[k], ch->training.set[k], ch->training.size[k]); v->trainIdx[k] = k; }
    for (k = 0; k < 6; k++) v->riMags[k] = route->levels[k][v->uInfo] / PCM_TO_LEVEL;
    v->haveRiMags = 1;
    free(ch);
    configure_downstream(v);
    build_cp_bits(v, 1, 0);
    v90_cp_parse(v->cpbuf, v->trainN, &cp);
    configure_training(v, &cp);
}

static int dil_fit(v90p *v, i32 p, double ceiling, const i32 *x, double *g, int *n)
{
    double lr = 0;
    int k;
    *n = 0;
    for (k = 0; k < V90_SYMS; k++) {
        i32 at = (p + k) % v->dilL;
        double em = v90_linear(v->law, v->dilSentU[at]) / 4.0, ax = fabs((double)x[k]);
        if (ax > ceiling * SM_MAX(em, 48.0) + 32) return 0;
        if (em < 48) continue;                 /* too quiet for its sign or a ratio */
        if ((x[k] > 0 ? 1 : -1) != v->dilSentS[at]) return 0;
        lr += log(SM_MAX(1.0, ax) / em); (*n)++;
    }
    *g = *n ? lr / *n : 0;
    return 1;
}

static double mean_of(const double *x, int n)
{
    double t = 0; int k;
    for (k = 0; k < n; k++) t += x[k];
    return n ? t / n : 0;
}

/* read one DIL group: find where in the sequence the far end is, then feed the analysis */
static int dil_read(v90p *v, const i32 *x)
{
    i32 L = v->dilL, p;
    double g;
    int n, k;
    if (!L) return 0;
    if (v->dilPos < 0) {
        int w = 0, best = -1;
        double bestScore = HUGE_VAL;
        i32 groups;
        if (!v->haveCand) {
            v->ncand = (int)((L + V90_SYMS - 1) / V90_SYMS);
            v->cand = (dil_cand *)sm_alloc(sizeof(dil_cand) * (size_t)v->ncand);
            for (k = 0; k < v->ncand; k++) { v->cand[k].p = (i32)k * V90_SYMS; v->cand[k].groups = 0; v->cand[k].gs = 0; v->cand[k].n = v->cand[k].cap = 0; }
            v->haveCand = 1;
        }
        for (k = 0; k < v->ncand; k++) {
            dil_cand c = v->cand[k];
            double m;
            int bad = 0, j;
            if (!dil_fit(v, c.p, 2.6, x, &g, &n)) { SM_FREE(c.gs); continue; }
            if (n) {
                if (c.n == c.cap) {
                    double *ng = SM_NEWN(double, c.cap ? 2 * c.cap : 8);
                    if (c.n) memcpy(ng, c.gs, sizeof(double) * (size_t)c.n);
                    SM_FREE(c.gs); c.gs = ng; c.cap = c.cap ? 2 * c.cap : 8;
                }
                c.gs[c.n++] = g;
            }
            m = mean_of(c.gs, c.n);
            for (j = 0; j < c.n; j++) if (fabs(c.gs[j] - m) > 0.25) bad = 1;
            if (bad) { SM_FREE(c.gs); continue; }
            c.p = (c.p + V90_SYMS) % L; c.groups++;
            v->cand[w++] = c;
        }
        v->ncand = w;
        if (!w) { free_cands(v); return 0; }
        groups = v->cand[0].groups;
        if (w > 1 && groups < 2 * (V90_DIL_H + 1)) return 1;
        for (k = 0; k < w; k++) {
            const dil_cand *c = &v->cand[k];
            double m, score = 0;
            int j;
            if (c->n < 4 && w > 1) continue;
            m = mean_of(c->gs, c->n);
            for (j = 0; j < c->n; j++) score += (c->gs[j] - m) * (c->gs[j] - m);
            score /= c->n ? c->n : 1;
            if (score < bestScore) { bestScore = score; best = k; }
        }
        if (best < 0) return 1;                /* nothing readable yet: listen on */
        v->dilGain = mean_of(v->cand[best].gs, v->cand[best].n);
        v->dilPos = v->cand[best].p;
        free_cands(v);
        return 1;
    }
    if (v->dilOver) return 0;
    p = v->dilPos;
    if (!dil_fit(v, p, 2 * exp(v->dilGain), x, &g, &n) || (n && fabs(g - v->dilGain) > 0.3)) {
        int silent = 1;
        for (k = 0; k < V90_SYMS && silent; k++) if (labs(x[k]) > 2) silent = 0;
        if (silent ? ++v->dilGap <= DIL_GAP_MAX : ++v->dilMiss < DIL_MISSES) {
            v->dilPos = (p + V90_SYMS) % L;
            return 1;
        }
        v->dilOver = 1;
        return 0;
    }
    v->dilMiss = 0; v->dilGap = 0;
    for (k = 0; k < V90_SYMS; k++) {
        i32 at = (p + k) % L;
        v90_analysis_feed(v->dilAn, v->dilSentU[at], v->dilSentS[at] > 0, k, x[k] * PCM_TO_LEVEL);
        if (!v->dilFed[at]) { v->dilFed[at] = 1; v->dilFedN++; }
    }
    v->dilPos = (p + V90_SYMS) % L;
    if (!v->dilChosen && v->dilFedN >= L) apply_dil(v);
    return 1;
}

static int mp_accept(void *ctx, const u8 *b, i32 nbits, i32 at)
{
    (void)ctx; (void)nbits;
    return v90_mp_crc(b, at) == bf_get(b, (int)at + V90_MP_CRC_START + 1, (int)at + V90_MP_CRC_START + 16);
}

static void p4_drop(v90p *v, i32 n)
{
    memmove(v->p4Bits, v->p4Bits + n, (size_t)(v->np4Bits - n));
    v->np4Bits -= n;
}

static void hunt_mp(v90p *v)
{
    i32 N = v90_mp_length(v->cfgT.D), scanned, at;
    v90_mp mp;
    at = v90_find(v->p4Bits, v->np4Bits, v->p4Scan, N, BF_SYNC_BITS, mp_accept, 0, &scanned);
    v->p4Scan = scanned;
    if (at < 0) return;
    v90_mp_parse(v->p4Bits + at, &mp);
    apply_mp(v, v->p4Bits + at);
    if (mp.ack) v->mpPrimeSeen = 1;
    p4_drop(v, at + N);
    v->p4Scan = 0;
}

static int is_ed(v90p *v, i32 E)
{
    i32 k;
    if (v->np4Bits < E) return 0;
    for (k = 0; k < E; k++) if (v->p4Bits[k]) return 0;
    return 1;
}

static int p4_downstream(v90p *v, const i32 *x)
{
    u8 bits[48];
    int k;
    i32 N, E;
    if (v->p4Stage == P4S_R) {
        double mags[6];
        int pol;
        if (v->haveRMags) memcpy(mags, v->rMags, sizeof mags);
        else if (v->haveRiMags) memcpy(mags, v->riMags, sizeof mags);
        else for (k = 0; k < 6; k++) mags[k] = V90_MAG[v->uInfo];
        pol = r_polarity(x, mags);
        if (v->rbarSeen) {
            if (++v->rbarGroups <= V90_RBAR_SYMBOLS / V90_SYMS) return 0;
        } else if (pol >= 0) {
            if (v->rPolarity < 0 || pol == v->rPolarity || v->rUnits < 2) {
                v->rUnits = pol == v->rPolarity ? v->rUnits + 1 : 1; v->rPolarity = pol;
            } else {
                v->rPolarity = pol; v->rbarSeen = 1; v->rbarGroups = 1;
                if (v->haveReneg && !v->rnTxStarted) { v->rnTxStarted = 1; v->sbarAt = v->rxSamples; v34_send_reneg_v90(v->up); }
            }
            return 0;
        }
        if (!v->rbarSeen) return 0;
        v->p4Stage = P4S_MP; v->p4StageSyms = 0;
        v->np4Bits = 0; v->p4Scan = 0;
        v90_coder_reset(v->coderT);
        v->desT = 0;
    }
    v90_decode(v->coderT, x, bits);
    for (k = 0; k < v->cfgT.D; k++) v->p4Bits[v->np4Bits++] = (u8)descramble(&v->desT, v->rxTap, bits[k]);
    if (v->np4Bits > P4BITS_CAP) {
        i32 drop = v->np4Bits - P4BITS_CAP;
        p4_drop(v, drop);
        v->p4Scan = SM_MAX(0, v->p4Scan - drop);
    }
    if (!v->mpPrimeSeen) { hunt_mp(v); return 0; }
    N = v90_mp_length(v->cfgT.D); E = V90_ED_FRAMES * v->cfgT.D;
    for (;;) {                                   /* further MP' repetitions */
        v90_mp mp;
        if (v->np4Bits < N) break;
        v90_mp_parse(v->p4Bits, &mp);
        if (!mp.sync || !mp.crcOk) break;
        p4_drop(v, N);
    }
    if (v->p4Stage != P4S_ED) {
        if (is_ed(v, E)) { v->p4Stage = P4S_ED; p4_drop(v, E); }
        return 0;
    }
    while (is_ed(v, E)) p4_drop(v, E);
    return v->np4Bits > 0;
}

static void begin_reneg_rx(v90p *v, int pol)
{
    const v90_cfg *cfg;
    v90_cfg t;
    if (!v->haveReneg) start_reneg_analogue(v, 0);
    cfg = v->haveRenegCfg ? &v->renegCfg : &v->cfg;
    build_set(v, (const u8 (*)[16])v->cpt.cons, v->cpt.ncons, v->cpt.intervalIndex, 1);
    if (v90_training_config(v->cpt.drn, cfg->Sr, &t)) {
        v->cfgT = t;
        coder_from_tmp(v, &v->coderT, &v->cfgT, &v->coefs, v->lookahead, 0);
    }
    v->desT = 0;
    v->np4Bits = 0; v->p4Scan = 0;
    memcpy(v->rMags, v->rdMagsNow, sizeof v->rMags); v->haveRMags = v->haveRdMags;
    v->p4Stage = P4S_R; v->rPolarity = pol; v->rbarSeen = 0; v->rUnits = 1;
    v->rxRn = 1;
}

static void reneg_enter_data(v90p *v, i32 startAbs)
{
    v->rxRn = 0; v->haveRMags = 0;
    if (v->haveRenegCfg) {
        v->cfg = v->renegCfg; v->haveRenegCfg = 0; v->rate = v->cfg.rate;
        if (v->haveRenegSets) { memcpy(v->cset, v->renegSets, sizeof v->cset); v->ncset = v->nRenegSets; v->haveRenegSets = 0; }
        configure_downstream(v);
    }
    v->dataStart = startAbs;
    v->framesDone = 0;
    v->desSettle = 24;
    v->des = 0;
    v90_coder_reset(v->coder);
    v->uState = US_HUNT; v->uArmed = 0; v->uMarks = 0;
    v->haveReneg = 0;
    if (v->haveWatch) watch_data(v, v->wForLine ? 0 : W_GRACE);
    sm_log(SM_LOG_INFO, "V90", "renegotiated: %.0f down, %.0f up", v->rate, v->rateUp);
}

static void uart_bit(v90p *v, int bit)
{
    if (v->user) { v->user->feed_bit(v->user->ctx, bit); return; }
    if (v->uState == US_HUNT) {
        if (bit == 1) { if (!v->uArmed && v->uMarks < 255 && ++v->uMarks >= UART_ARM_MARKS) v->uArmed = 1; }
        else if (v->uArmed) { v->uState = US_DATA; v->uBit = 0; v->uByte = 0; }
    } else if (v->uState == US_DATA) {
        v->uByte |= bit << v->uBit; v->uBit++;
        if (v->uBit == 8) v->uState = US_STOP;
    } else {
        if (bit == 1) { u8 by = (u8)(v->uByte & 0xff); v->uState = US_HUNT; sm_proto_emit_data(&v->base, &by, 1); }
        else { v->uState = US_HUNT; v->uArmed = 0; v->uMarks = 0; }
    }
}

static void consume_frames(v90p *v)
{
    for (;;) {
        i32 startAbs = v->dataStart >= 0 ? v->dataStart + v->framesDone * V90_SYMS : v->sdPhase + v->sdGroups * V90_SYMS;
        i32 off = startAbs - v->rxBase, x[6];
        u8 bits[48];
        int k;
        if (off < 0) { resync(v); return; }
        if (off + V90_SYMS > v->rxLen) return;
        for (k = 0; k < V90_SYMS; k++) x[k] = from_float(v->rx[off + k]);
        if (v->dataStart < 0) {
            if (v->p3Stage == P3S_SD) {
                if (is_sd_group(x)) {
                    if (!v->sbarDSeen && sd_matches(x, V90_MAG[v->sdW], 1)) v->sbarDSeen = 1;
                    v->sdGroups++; continue;
                }
                v->p3Stage = P3S_TRN1D;
                if (v->sdGroups > 0) v->sbarDSeen = 1;
            }
            if (v->p3Stage != P3S_DIL && v->p3Stage != P3S_P4) { p3_downstream(v, x); v->sdGroups++; continue; }
            if (dil_read(v, x)) { v->dilSymsSeen += V90_SYMS; v->sdGroups++; continue; }
            if (v->p3Stage != P3S_P4) { v->p3Stage = P3S_P4; v->p4Stage = P4S_R; }
            if (!p4_downstream(v, x)) { v->sdGroups++; continue; }
            v->dataStart = startAbs;
            v->framesDone = 0;
            v->desSettle = 24;
            v->des = 0;
            v90_coder_reset(v->coder);
            v->uState = US_HUNT; v->uArmed = 0; v->uMarks = 0;
            maybe_ready(v);
            continue;
        }
        if (v->ready) {
            if (!v->rxRn && v->haveRdMags) {
                int pol = r_polarity(x, v->rdMagsNow);
                if (pol >= 0) begin_reneg_rx(v, pol);
            }
            if (v->rxRn) {
                if (!p4_downstream(v, x)) { v->framesDone++; continue; }
                reneg_enter_data(v, startAbs);
                continue;
            }
        }
        v90_decode(v->coder, x, bits);
        v->framesDone++;
        if (line_watch(v, x)) return;
        for (k = 0; k < v->cfg.D; k++) {
            int ob = descramble(&v->des, v->rxTap, bits[k]);
            if (v->desSettle > 0) v->desSettle--;
            else uart_bit(v, ob);
        }
    }
}

static void process(v90p *v)
{
    if (!v->sdLocked) {
        hunt_sd(v);
        if (!v->sdLocked) {
            i32 drop = v->huntPos - v->rxBase;
            if (drop > 4096) rx_drop(v, drop);
            return;
        }
    }
    consume_frames(v);
    {
        i32 anchor = v->dataStart >= 0 ? v->dataStart + v->framesDone * V90_SYMS : v->sdPhase + v->sdGroups * V90_SYMS;
        i32 drop = SM_MIN(anchor - v->rxBase - 4 * V90_SYMS, v->rxLen);
        if (drop > 1024) rx_drop(v, drop);
    }
}

static void v90_receive(sm_proto *b, const float *in, i32 count)
{
    v90p *v = (v90p *)b;
    int p3on = v->up->p2Started && v34_phase2_complete(v->up);
    i32 i;
    if ((v->ready || p3on) && (!v->retraining || v->resumed)) {
        for (i = 0; i < count; i++)
            if (retrain_watch(v, v->digital ? P2_TONE_A_HZ : P2_TONE_B_HZ, in[i])) {
                v->retraining = 1; v->resumed = 0;
                emit(v, PEV_RETRAIN, "far end");
                return;
            }
    }
    if (v->digital) {
        v->rxSamples += count;
        if (v->haveReneg && v->rbardAt >= 0 && v->rxSamples - v->rbardAt > RENEG_E_SAMPLES) {
            v->haveReneg = 0; v90_retrain_op(b);
            return;
        }
        ec_watch_far(v, in, count);
        v->up->base.ops->receive(&v->up->base, in, count);
        hunt_ja(v);          /* §9.3.1.3: Ja arrives as Phase 3 signal, not as data */
        hunt_cp(v);          /* §9.4.2: and CP as a Phase 4 one */
        return;
    }
    if (v34_phase2_active(v->up)) { v->up->base.ops->receive(&v->up->base, in, count); return; }
    v->rxSamples += count;
    if (v->p34At < 0) v->p34At = v->rxSamples;
    if (!v->ready && (!v->retraining || v->resumed) &&
        v->rxSamples - v->p34At > P34_DEADLINE + 5 * v->up->rtdSamples) {
        v->p34At = v->rxSamples;
        if (startup_retrain(v, "data mode")) return;
    }
    if (v->haveReneg && v->sbarAt >= 0 && v->rxSamples - v->sbarAt > RENEG_E_SAMPLES) {
        v->haveReneg = 0; v->rxRn = 0; v->haveRenegCfg = 0; v->haveRenegSets = 0;
        v90_retrain_op(b);
        return;
    }
    for (i = 0; i < count; i++) {
        double s = in[i];
        v->rxLevel += 0.02 * (fabs(s) - v->rxLevel);
        if (v->rxLevel > RX_HI) v->rxOn = 1;
        if (v->rxOn) {
            if (v->rxLen == v->rxCap) {
                i32 cap = v->rxCap ? 2 * v->rxCap : 8192;
                float *n = SM_NEWN(float, cap);
                if (v->rxLen) memcpy(n, v->rx, sizeof(float) * (size_t)v->rxLen);
                SM_FREE(v->rx); v->rx = n; v->rxCap = cap;
            }
            v->rx[v->rxLen++] = in[i];
        }
    }
    if (v->rxOn) process(v);
}

static void v90_generate(sm_proto *b, float *out, i32 count)
{
    v90p *v = (v90p *)b;
    v34p *u = v->up;
    i32 before = u->ecTx, k;
    int trn;
    if (!v->digital) { u->base.ops->generate(&u->base, out, count); return; }   /* analogue: V.34 upstream */
    generate_digital(v, out, count);
    if (u->ecTx == before) {
        if (u->ecOn) for (k = 0; k < count; k++) sm_echo_sent(&u->ec, before + k, out[k]);
        u->ecTx = before + count;
    }
    trn = v->txStage == TS_TRN1D || v->txStage == TS_JD;
    if (u->ecSpan_trnStart < 0 && trn) {
        u->ecSpan_trnStart = before;
        u->ecSpan_searchFrom = before + SM_MAX(EC_SEARCH_AFTER, u->ec.max_lag);
        v->haveEcFar = 0;
    } else if (u->ecSpan_trnStart >= 0 && u->ecSpan_trnEnd < 0 && !trn) u->ecSpan_trnEnd = u->ecTx;
}

/* the digital modem hears V.34's events: its data, its readiness, its renegotiation */
static void up_event(void *ctx, sm_proto *src, const sm_pevent *e)
{
    v90p *v = (v90p *)ctx;
    (void)src;
    switch (e->type) {
    case PEV_DATA: sm_proto_emit_data(&v->base, e->buf, e->len); break;
    case PEV_READY: v->upReady = 1; maybe_ready(v); break;
    case PEV_RETRAIN: if (e->why && !strcmp(e->why, "far end renegotiates")) begin_reneg_digital(v, 0); break;
    case PEV_RETRAINED: v->upReady = 1; reneg_done(v); break;
    default: break;
    }
}

static void v90_destroy(sm_proto *b)
{
    v90p *v = (v90p *)b;
    if (!v->fellBack && v->up) sm_proto_destroy(&v->up->base);
    sm_bq_free(&v->txq);
    SM_FREE(v->coder); SM_FREE(v->coderT); SM_FREE(v->tmpC);
    SM_FREE(v->rx); SM_FREE(v->p4Bits); SM_FREE(v->route);
    SM_FREE(v->dilSentU); SM_FREE(v->dilSentS); SM_FREE(v->dilFed); SM_FREE(v->dilAn);
    free_cands(v);
    free(v);
}

static void v90_write(sm_proto *b, const u8 *d, i32 n)
{
    v90p *v = (v90p *)b;
    if (v->digital) sm_bq_pushn(&v->txq, d, n);
    else v->up->base.ops->write(&v->up->base, d, n);
}
static i32 v90_pending(sm_proto *b)
{
    v90p *v = (v90p *)b;
    return v->digital ? v->txq.len : v->up->base.ops->tx_pending(&v->up->base);
}
static int v90_cd(sm_proto *b)
{
    v90p *v = (v90p *)b;
    return v->digital ? v->up->base.ops->carrier_detected(&v->up->base) : (v->rxOn || v->sdLocked);
}
static int v90_carrying(sm_proto *b) { v90p *v = (v90p *)b; return v->ready && !v->retraining && !v->haveReneg; }
static i32 v90_bps(sm_proto *b) { return (i32)JSROUND(((v90p *)b)->rate); }

static int one_bit(void *ctx) { (void)ctx; return 1; }
static void no_bit(void *ctx, int b) { (void)ctx; (void)b; }
static int up_next(void *ctx) { v90p *v = (v90p *)ctx; return v->user ? v->user->next_bit(v->user->ctx) : 1; }
static void up_feed(void *ctx, int b) { v90p *v = (v90p *)ctx; if (v->user) v->user->feed_bit(v->user->ctx, b); }

/* setBitLink: the digital modem sends on its own and hears through V.34; the analogue, the reverse */
static void v90_set_link(sm_proto *b, const sm_bitlink *l)
{
    v90p *v = (v90p *)b;
    v->user = l;
    if (!l) { v->up->base.ops->set_bit_link(&v->up->base, 0); return; }
    v->upLink.ctx = v;
    if (v->digital) { v->upLink.next_bit = one_bit; v->upLink.feed_bit = up_feed; }
    else { v->upLink.next_bit = up_next; v->upLink.feed_bit = no_bit; }
    v->up->base.ops->set_bit_link(&v->up->base, &v->upLink);
}

static void v90_v8(sm_proto *b, int done)
{
    v90p *v = (v90p *)b;
    v->v8Done = !!done;
    if (done && v->txStage == TS_TONE) v->txStage = TS_PHASE2;
}

static int v90_describe(sm_proto *b, sm_desc *d)
{
    v90p *v = (v90p *)b;
    static const int PHASE[] = { 1, 2, 0, 3, 3, 3, 3, 3, 4, 5 };
    if (!v->digital || v->txStage == TS_PHASE2) {
        if (v->up->base.ops->describe(&v->up->base, d)) return 1;
        if (v->digital) { d->phase = 2; d->signal = 0; return 1; }
        return 0;
    }
    if (!PHASE[v->txStage]) return 0;
    d->phase = PHASE[v->txStage]; d->signal = TS_NAME[v->txStage];
    return 1;
}

static int v90_reneg_op(sm_proto *b, i32 maxUpBps)
{
    v90p *v = (v90p *)b;
    if (!v->digital) return reneg_analogue(v, (double)maxUpBps, 0);
    if (!begin_reneg_digital(v, 1)) return 0;
    if (maxUpBps) {
        i32 r[20], best = 0;
        int n = v34_rate_ladder(v->up, r), k;
        for (k = 0; k < n; k++) if (r[k] <= maxUpBps) best = r[k];
        if (best) { v->rateUp = best; v->up->mpCap = best; v->up->have_mpCap = 1; }
    }
    return 1;
}

/* resumeFrom: a retrain's fresh instance carries on the call the old one had */
static void v90_resume(sm_proto *b, sm_proto *old)
{
    v90p *v = (v90p *)b, *o = (v90p *)old;
    sm_bq t;
    v->up->p2Retrain = 1;
    if (o->up && o->up->p2) v->up->p2->peerInfo0 = o->up->p2->peerInfo0;
    v->retraining = 1; v->resumed = 1;
    v->startupRetrains = o->startupRetrains;
    v->watchRetrains = o->watchRetrains;
    v->bestRate = o->bestRate;
    if (v->digital) { t = v->txq; v->txq = o->txq; o->txq = t; }
    else { t = v->up->txq; v->up->txq = o->up->txq; o->up->txq = t; }
}

static const sm_proto_ops v90_ops = {
    v90_destroy, v90_generate, v90_receive, v90_write, v90_pending,
    v90_cd, 0, 0, v90_carrying, 0, v90_describe, v90_set_link, v90_v8, 0,
    v90_bps, 0, v90_resume, v90_retrain_op, v90_reneg_op
};

sm_proto *v90_create(sm_role role, const sm_config *cfg)
{
    v90p *v = SM_NEW(v90p);
    v34_hooks *h;
    double rate = cfg && cfg->v90_rate ? (double)cfg->v90_rate : 56000;
    int Sr = cfg && cfg->v90_sr > 0 ? SM_MIN(3, cfg->v90_sr - 1) : -1, umin;
    v->base.cfg = cfg; v->base.id = SM_V90; v->base.ops = &v90_ops;
    v->digital = role != SM_ORIGINATE;           /* the answerer is the digital modem */
    if (!v90_make_config(rate, Sr, &v->cfg) && !v90_make_config(rate, -1, &v->cfg)) v90_make_config(56000, -1, &v->cfg);
    v->rate = v->cfg.rate;
    v->rateUp = UPSTREAM_RATE;
    v->tmpC = SM_NEWN(v90_cons, 6);
    v->up = v34_create(role, cfg, UPSTREAM_RATE, 3429);
    v->up->base.on_event = up_event; v->up->base.ev_ctx = v;
    v34_set_scramblers(v->up, v->digital, !v->digital);
    h = &v->up->hk;
    h->ctx = v;
    h->has_profile = 1;
    if (v->digital) {
        h->info0 = hk_info0d; h->peerInfo0 = &V34_INFO0; h->peerInfo1 = &V90_INFO1A; h->settle = hk_settle_digital;
        v34_set_phase2_profile(v->up, 0);
        h->onStartupTimeout = hk_startup_timeout;
        v34_set_phase2_only(v->up, 1);
        v->up->base.ops->set_v8_complete(&v->up->base, 1);
    } else {
        h->info1 = hk_info1a; h->peerInfo0 = &V90_INFO0D; h->peerInfo1 = &V34_INFO1C; h->settle = hk_settle_analogue;
        v34_set_phase2_profile(v->up, 1);
        v34_set_phase3_lead(v->up, 1);
    }
    v->lookahead = cfg && cfg->v90_lookahead > 0 ? SM_MIN(3, cfg->v90_lookahead - 1) : 1;
    v->coefs.a1 = 0; v->coefs.b1 = -1; v->coefs.a2 = 0; v->coefs.b2 = 0;
    umin = cfg && cfg->v90_ucode_min > 0 ? cfg->v90_ucode_min : 37;
    v90_mask_range(v->cset[0], umin); v->ncset = 1;
    memset(v->intervalIndex, 0, sizeof v->intervalIndex);
    v->uInfo = U_INFO; v->sdW = 16 + U_INFO;
    v->aLaw = v->digital && cfg && cfg->v90_alaw;
    v->txMag = v->aLaw ? V90_AMAG : V90_MAG;
    v->txTap = v->digital ? 17 : 4;
    v->rxTap = v->digital ? 4 : 17;
    if (!v->digital) configure_downstream(v);
    sm_bq_init(&v->txq);
    v->txStage = TS_TONE;
    v->txWarmup = WARMUP_BITS;
    v->p3Stage = P3S_SD; v->p3PrevSign = -1;
    v->dataStart = -1; v->dilPos = -1; v->dilGain = v90_nan();
    v->p4Stage = P4S_NONE; v->rPolarity = -1;
    v->p4Bits = SM_NEWN(u8, P4BITS_CAP + 64);
    v->rbardAt = v->sbarAt = -1; v->p34At = -1;
    v->uState = US_HUNT;
    v->cpP3gen = -1;
    if (v->digital) {
        h->has_p4 = 1; h->ackSeen = hk_ackSeen;
        v34_set_reneg_in_data(v->up, 1);
    } else {
        v90_cp cp;
        install_phase3_tail(v);
        h->has_p4 = 1;
        h->rbarSeen = hk_rbarSeen; h->mpSeen = hk_mpSeen; h->mpDone = hk_mpDone;
        h->cptBits = hk_cptBits; h->cpBits = hk_cpBits;
        build_cp_bits(v, 1, 0);
        v90_cp_parse(v->cpbuf, v->ncset, &cp);
        configure_training(v, &cp);
    }
    return &v->base;
}

sm_proto *sm_v90_new(sm_role role, const sm_config *cfg) { return v90_create(role, cfg); }
