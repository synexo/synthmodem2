/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2026 Joseph Quinn
 *
 * Internal interface of the V.42 / V.42bis / V.44 stack: a C port of SynthLink's
 * vendor/src/ec, itself ported from BinModem <https://github.com/CasualArclamp/BinModem>
 * crates/ec at commit 623f935e28fe6de3a8a4f41492feb46e1bb86c3a of
 * <https://github.com/synexo/BinModem>. Copyright the BinModem authors;
 * GPL-3.0-or-later. See NOTICE.
 */
#ifndef SM_EC_INT_H
#define SM_EC_INT_H
#include "smcore.h"

#define EC_INF 0x7fffffffL           /* JS Infinity in a counter */

/* ---- packed bits, low-order first (Detect's heard bits, unclaimed bits) ---- */
typedef struct { u8 *d; i32 n, cap; } ec_bits;
void ec_bits_init(ec_bits *b);
void ec_bits_free(ec_bits *b);
void ec_bits_push(ec_bits *b, int bit);
#define ec_bits_get(b, i) (((b)->d[(i) >> 3] >> ((i) & 7)) & 1)
void ec_bits_clear(ec_bits *b);

/* ---- Bits.js --------------------------------------------------------------- */
typedef struct { u32 acc; int bits; } ec_bw;
void ec_bw_init(ec_bw *w);
void ec_bw_write(ec_bw *w, u32 value, int count, sm_bq *out);
void ec_bw_align(ec_bw *w, sm_bq *out);

/* A peek copies the struct and reads from the copy; the queue is shared and
 * compacted only on push, so a copy's head stays valid. */
typedef struct { sm_bq q; i32 head; u32 acc; int bits; } ec_br;
void ec_br_init(ec_br *r);
void ec_br_free(ec_br *r);
void ec_br_push(ec_br *r, int octet);
i32  ec_br_read(ec_br *r, int count);          /* -1: not enough */
i32  ec_br_available(const ec_br *r);
void ec_br_align(ec_br *r);
void ec_br_assign(ec_br *r, const ec_br *peek);

/* ---- Frame.js -------------------------------------------------------------- */
#define EC_MODULUS   128
#define EC_DLCI_DATA 0
#define EC_ORIGINATOR 0
#define EC_ANSWERER   1
#define EC_COMMAND    0
#define EC_RESPONSE   1
enum { FT_I, FT_RR, FT_RNR, FT_REJ, FT_SREJ, FT_SABME, FT_DISC, FT_UA, FT_DM,
       FT_FRMR, FT_UI, FT_XID, FT_TEST };
typedef struct {
    int type, ns, nr;
    int pf;                 /* poll, final or P/F, as the type names it */
    const u8 *info; i32 ninfo;
} ec_frame;
i32 ec_encode_frame(const ec_frame *f, int dlci, int sender, int kind, u8 *out);
int ec_decode_frame(const u8 *body, i32 n, int receiver, ec_frame *f, int *kind);

/* ---- Hdlc.js --------------------------------------------------------------- */
#define EC_FCS16 16
#define EC_FCS32 32
#define EC_MAX_OCTETS 2048
typedef struct { sm_bq bits; int fcs; } ec_henc;
void ec_henc_init(ec_henc *e, int fcs);
void ec_henc_free(ec_henc *e);
void ec_henc_frame_with(ec_henc *e, const u8 *p, i32 n, int fcs);
#define ec_henc_frame(e, p, n) ec_henc_frame_with((e), (p), (n), (e)->fcs)
void ec_henc_idle(ec_henc *e, int n);
int  ec_henc_next_bit(ec_henc *e);             /* -1: empty */
#define ec_henc_empty(e) ((e)->bits.len == 0)

typedef struct {
    int fcs, either, matched;
    int state, history, ones, overlong;
    i32 nbits;
    u8 bits[EC_MAX_OCTETS + 1];                /* packed, low-order first */
    u8 frame[EC_MAX_OCTETS + 1]; i32 nframe;   /* the last good frame's body */
} ec_hdec;
void ec_hdec_init(ec_hdec *d, int fcs);
int  ec_hdec_feed(ec_hdec *d, int bit);        /* 0 nothing, 1 frame, -1 damaged */
void ec_hdec_set_fcs(ec_hdec *d, int fcs);

/* ---- Detect.js ------------------------------------------------------------- */
enum { ANS_EC, ANS_NONE, ANS_EXTENDED, ANS_RESERVED };
typedef struct { int kind, ch; } ec_answer;
enum { OUT_PENDING, OUT_ORIG_DETECTED, OUT_PROTOCOL_STARTED, OUT_TIMED_OUT, OUT_TEXT, OUT_ANSWERED };

typedef struct { int collecting, value, count; i32 idle; } ec_scanner;

typedef struct {
    sm_bq out; ec_scanner sc;
    int seen_v[8]; i32 seen_g[8]; int nseen;
    int nadps; ec_answer last_adp;
    int text; ec_bits heard; double elapsed, t400;
    int outcome; ec_answer answer;
} ec_dorig;

typedef struct {
    sm_bq out; ec_scanner sc;
    int dc1_run, last_parity;
    double elapsed, t400;
    int outcome; ec_answer answer;
    int repeats, history; i32 since_flag; int flag_run;
    int flags, text; ec_bits heard;
    int detecting, expired, wide;
} ec_dans;

void ec_dorig_init(ec_dorig *o, double t400);
void ec_dorig_free(ec_dorig *o);
int  ec_dorig_transmit(ec_dorig *o);
int  ec_dorig_receive(ec_dorig *o, int bit);
int  ec_dorig_tick(ec_dorig *o, double dt);
void ec_dans_init(ec_dans *a, double t400, int declining);
void ec_dans_free(ec_dans *a);
int  ec_dans_transmit(ec_dans *a);
int  ec_dans_receive(ec_dans *a, int bit);
int  ec_dans_tick(ec_dans *a, double dt);
int  ec_dans_finished_sending(ec_dans *a);
int  ec_answer_error_controlled(const ec_answer *a);

/* ---- V42bisDictionary.js / V42bis.js --------------------------------------- */
#define V42B_DEFAULT_N2 512
#define V42B_OFFERED_N2 2048
#define V42B_DEFAULT_N7 6
#define V42B_OFFERED_N7 250
typedef struct { i32 n2; int n7; } v42b_params;
const char *v42b_params_validate(const v42b_params *p);

typedef struct {
    v42b_params p;
    short *parent; u8 *ch; u16 *children; u8 *depth; u8 *used;
    short *hnext; short *bucket; int nbmask;
    i32 c1;
} v42b_dict;

typedef struct {
    v42b_dict dict; int max_bits;
    int compressed; int c2; i32 c3; int escape;
} v42b_common;

typedef struct {
    v42b_common in; ec_bw w;
    i32 matched, owed, last_added;
    i32 chars_in, codewords_out, bits_out;
} v42b_enc;

typedef struct {
    v42b_common in; ec_br r;
    i32 previous, last_added; int awaiting;
    i32 matched, owed;
} v42b_dec;

void v42b_enc_init(v42b_enc *e, const v42b_params *p);
void v42b_enc_free(v42b_enc *e);
void v42b_enc_encode(v42b_enc *e, const u8 *in, i32 n, sm_bq *out);
void v42b_enc_flush(v42b_enc *e, sm_bq *out);
void v42b_dec_init(v42b_dec *d, const v42b_params *p);
void v42b_dec_free(v42b_dec *d);
int  v42b_dec_decode(v42b_dec *d, const u8 *in, i32 n, sm_bq *out);   /* -1: error */

/* ---- V44.js / V44Encoder.js / V44Decoder.js -------------------------------- */
#define V44_DEFAULT_N2 1024
#define V44_DEFAULT_N7 255
#define V44_OFFERED_N2 2048
#define V44_OFFERED_N7 255
typedef struct { i32 n2, n7, n8; } v44_params;
void v44_params_of(v44_params *p, i32 n2, i32 n7);
int  v44_params_valid(const v44_params *p);
void v44_params_resolve(v44_params *out, const v44_params *a, const v44_params *b);

typedef struct {
    v44_params p; int max_bits;
    int compressed;
    sm_bq hist; i32 at;
    short root[256];
    i32 *n_at; short *n_len, *n_total, *n_down, *n_side; i32 nnodes;
    ec_bw w;
    int c2, c5; i32 c3;
    int after_codeword, owed_kind; i32 owed_arg;
    int escape;
    i32 chars_in, bits_out;
} v44_enc;

typedef struct {
    v44_params p; int max_bits;
    int compressed;
    sm_bq hist;
    i32 *s_end; short *s_len; i32 nstrings;
    ec_br r;
    int c2, c5;
    int prev; i32 prev_v;
    int after_codeword, stepping_up, escape, awaiting;
} v44_dec;

void v44_enc_init(v44_enc *e, const v44_params *p);
void v44_enc_free(v44_enc *e);
void v44_enc_encode(v44_enc *e, const u8 *in, i32 n, sm_bq *out);
void v44_enc_flush(v44_enc *e, sm_bq *out);
void v44_dec_init(v44_dec *d, const v44_params *p);
void v44_dec_free(v44_dec *d);
int  v44_dec_decode(v44_dec *d, const u8 *in, i32 n, sm_bq *out);     /* -1: error */

/* ---- Xid.js ---------------------------------------------------------------- */
enum { COMP_NEITHER = 0, COMP_I_TO_R = 1, COMP_R_TO_I = 2, COMP_BOTH = 3 };
typedef struct { int compression; v44_params tx, rx; } v44_offer;
typedef struct {
    i32 n401_tx, n401_rx, win_tx, win_rx;      /* -1: not mentioned */
    int fcs32, srej_single, test_frame, srej_multiple;
    int compression;                           /* -1: not mentioned */
    i32 codewords, max_string;                 /* -1: not mentioned */
    int has_v44; v44_offer v44;
} ec_xid;
void ec_xid_proposal(ec_xid *x, int compression);
i32  ec_xid_encode(const ec_xid *x, int kind, u8 *out);      /* out: 128 octets */
int  ec_xid_decode(ec_xid *x, const u8 *body, i32 n);        /* -1: undecodable */
void ec_xid_resolve(ec_xid *out, const ec_xid *mine, const ec_xid *theirs);
void ec_xid_answering(ec_xid *out, const ec_xid *mine, const ec_xid *settled);
int  ec_xid_v42bis_params(const ec_xid *x, v42b_params *p);

/* ---- Lapm.js --------------------------------------------------------------- */
#define LAPM_DEFAULT_N401 128
#define LAPM_DEFAULT_K 15
#define LAPM_PROPAGATION_MS 1000
#define LAPM_UNCONFIRMED_N400 3
enum { LS_DISCONNECTED, LS_AWAITING_ESTABLISHMENT, LS_AWAITING_RELEASE, LS_CONNECTED };
enum { LC_LOCAL, LC_PEER, LC_NO_RESPONSE, LC_REFUSED };
enum { LE_DATA, LE_CONNECTED, LE_RESET, LE_RELEASED };

typedef struct {
    int role;
    i32 n401, k, n400; double t401;
    int state;
    int vs, va, vr;
    sm_bq pending;
    u8 *unacked[EC_MODULUS]; i32 unacked_len[EC_MODULUS];   /* by N(S), V(A)..V(S)-1 */
    u8 *held[EC_MODULUS]; i32 held_len[EC_MODULUS]; u8 has_held[EC_MODULUS];
    sm_bq out;               /* encoded frame bodies: u16 length, then octets */
    sm_bq events;            /* type, cause, u16 length, data */
    int peer_busy, reject_sent, srej, ack_pending, timer_recovery;
    int timer_on; double timer;
    int retries;
    int awaiting_on; double awaiting;
    int suspended;
} ec_lapm;

void ec_lapm_init(ec_lapm *l, int role, double t401);
void ec_lapm_free(ec_lapm *l);
void ec_lapm_connect(ec_lapm *l);
void ec_lapm_disconnect(ec_lapm *l);
i32  ec_lapm_queued(const ec_lapm *l);
void ec_lapm_send(ec_lapm *l, const u8 *d, i32 n);
void ec_lapm_tick(ec_lapm *l, double dt);
void ec_lapm_receive(ec_lapm *l, const ec_frame *f, int kind);
i32  ec_lapm_poll_transmit(ec_lapm *l, u8 *body);           /* 0: none */
int  ec_lapm_poll_event(ec_lapm *l, int *cause, sm_bq *data); /* -1: none */

#endif
