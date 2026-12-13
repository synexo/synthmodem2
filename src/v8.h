/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * V.8 byte builders and parser (V8.js) and the negotiation sequencer
 * (V8Sequencer.js, after spandsp's v8.c; see NOTICE).
 */
#ifndef SM_V8_H
#define SM_V8_H
#include "smcore.h"
#include "fsk.h"

typedef struct {
    int v34, v34hd, pcm, v32bis, v22bis, v17, v29hd, v27ter;
    int v26ter, v26bis, v23, v23hd, v21;
    int lapm, pcm_analogue, pcm_digital, pstn_digital, v91;
    int call_cellular, answer_cellular;
    int call_fn;
} v8_modes;

enum { V8MSG_CI = 1, V8MSG_CMJM, V8MSG_CJ };
typedef struct {
    int type;
    int call_fn;
    v8_modes modes;
    u8 bytes[16];
    int nbytes;
} v8_msg;

typedef struct { sm_bq buf; } v8_parser;

i32  v8_build_cm(const v8_modes *m, u8 *out);       /* CM and JM alike */
/* Parse new bytes; calls fn for each message. */
void v8_parse(v8_parser *st, const u8 *bytes, i32 n,
              void (*fn)(void *ctx, const v8_msg *m), void *ctx);
sm_protocol v8_select(const v8_modes *remote, const sm_protocol *pref, int n);

/* ---- sequencer ----------------------------------------------------------- */
enum {
    V8_WAIT_1S, V8_CI_ON, V8_CI_OFF, V8_HEARD_ANSAM, V8_CM_ON, V8_CJ_ON, V8_SIGC,
    V8_CM_WAIT, V8_JM_ON, V8_SIGA, V8_PARKED
};

typedef struct {
    int lapm;
    sm_protocol protocol;
    v8_modes modes;
} v8_result;

enum { V8EV_RESULT = 1, V8EV_AGREED, V8EV_FAILED, V8EV_NONV8 };
typedef void (*v8_event_fn)(void *ctx, int ev, const v8_result *r, const char *reason);

typedef struct {
    double avg, cph, aph, cinc, ainc;
    int pr;
    i32 per, until;
} v8_ansam;

typedef struct {
    sm_role role;
    const sm_config *cfg;
    int nmods; sm_protocol mods[SM_MAXLIST];
    int call_fn, lapm;
    int state;
    i32 state_timer, neg_timer;
    int ci_count;
    sm_fskmod tx; int have_tx;
    sm_fskdem rx; int have_rx;
    v8_ansam ansam; int have_ansam;
    i32 ansam_left, ansam_post;
    int fsk_tx_on;
    u8 seen[16][16]; int seen_len[16]; int nseen;
    int got_cmjm;
    v8_modes peer;   /* "far" is a keyword to 16-bit compilers */
    v8_parser parser;
    v8_result result;
    v8_modes negotiated;
    u8 jm[16]; i32 njm;
    u8 cm[16]; i32 ncm;
    i32 since_rx;
    i32 ans_count;
    /* ANSam envelope through Te */
    int env_on; double env_acc; i32 env_k; sm_dq env_pts;
    v8_event_fn on_event; void *ev_ctx;
    int stopped;
} v8_seq;

void v8_seq_init(v8_seq *s, sm_role role, const sm_config *cfg,
                 const sm_protocol *mods, int nmods, int call_fn, int lapm);
void v8_seq_free(v8_seq *s);
void v8_seq_start(v8_seq *s);
void v8_seq_generate(v8_seq *s, float *out, i32 n);
void v8_seq_receive(v8_seq *s, const float *x, i32 n);
void v8_seq_stop(v8_seq *s);
int  v8_seq_describe(v8_seq *s, sm_desc *d);

#endif
