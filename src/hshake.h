/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * Handshake engine (Handshake.js), ClockPair, TwoWire and AutomodeListen.
 */
#ifndef SM_HANDSHAKE_H
#define SM_HANDSHAKE_H
#include "smcore.h"
#include "v8.h"
#include "ec.h"

/* ---- ClockPair / TwoWire ---------------------------------------------------- */
#if SM_SEG64
#define CP_RING 8192            /* 1 s: one segment */
#else
#define CP_RING 16384           /* 2 s of transmit history */
#endif

typedef struct {
    double g_near, g_far, g_line;
    i32 d_near, d_far;
} sm_twowire;

typedef struct {
    const sm_twowire *line;
    float *ring;
    i32 T, R, origin;
    sm_fq held;
    int rebase;
    sm_fq out;                  /* released samples, valid until the next call */
} sm_clockpair;

void sm_clockpair_init(sm_clockpair *c, const sm_twowire *line);
void sm_clockpair_free(sm_clockpair *c);
void sm_clockpair_rebase(sm_clockpair *c);
/* Each returns the samples that may be heard now (pointer into c->out). */
const float *sm_clockpair_sent(sm_clockpair *c, const float *x, i32 n, i32 *nout);
const float *sm_clockpair_received(sm_clockpair *c, const float *x, i32 n, i32 *nout);
void sm_twowire_init(sm_twowire *w, double near_db, double near_ms, double far_db,
                     double far_ms, double line_db);

/* ---- AutomodeListen ---------------------------------------------------------- */
typedef struct {
    int noffered; sm_protocol offered[SM_MAXLIST];
    int answer;
    float buf[800];
    i32 n;
    int last, run;
    i32 heard;
} sm_automode;

void sm_automode_init(sm_automode *a, const sm_protocol *offered, int n, int answer);
sm_protocol sm_automode_process(sm_automode *a, const float *x, i32 n);
double sm_automode_ms(const sm_automode *a);
i32 sm_automode_pending(const sm_automode *a);

/* ---- the handshake -------------------------------------------------------------- */
enum { HS_IDLE, HS_ANS_SEND, HS_V8_NEGOTIATE, HS_TRAINING, HS_AUTOMODE, HS_DATA, HS_FAILED };

typedef struct {
    void (*connected)(void *ctx, sm_protocol p, i32 bps, const char *ec, const char *comp);
    void (*data)(void *ctx, const u8 *buf, i32 n);
    void (*failed)(void *ctx, const char *reason);
    void *ctx;
} sm_hs_events;

typedef struct sm_hs sm_hs;

sm_hs *sm_hs_new(sm_role role, const sm_config *cfg, const sm_hs_events *ev);
void   sm_hs_free(sm_hs *h);
void   sm_hs_start(sm_hs *h, int skip_v8, int skip_ansam);
void   sm_hs_stop(sm_hs *h);
void   sm_hs_generate(sm_hs *h, float *out, i32 n);
void   sm_hs_receive(sm_hs *h, const float *x, i32 n);
void   sm_hs_write(sm_hs *h, const u8 *d, i32 n);
i32    sm_hs_tx_pending(sm_hs *h);
int    sm_hs_describe(sm_hs *h, sm_phase_info *d);
int    sm_hs_state(const sm_hs *h);
sm_protocol sm_hs_protocol(const sm_hs *h);
sm_proto *sm_hs_pump(sm_hs *h);

#endif
