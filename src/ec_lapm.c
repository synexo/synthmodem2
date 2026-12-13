/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2026 Joseph Quinn
 *
 * C port of SynthLink's ec/Lapm.js and Xid.js, ported from BinModem
 * <https://github.com/CasualArclamp/BinModem> crates/ec (lapm.rs, xid.rs) at
 * commit 623f935e28fe6de3a8a4f41492feb46e1bb86c3a of <https://github.com/synexo/BinModem>.
 * Copyright the BinModem authors; GPL-3.0-or-later. See NOTICE.
 */
#include "ec_int.h"

/* ============================ Lapm.js ===================================== */
#define DEFAULT_N400 16
#define MAX_T401_MS 6000.0

#define MOD(x) ((((x) % EC_MODULUS) + EC_MODULUS) % EC_MODULUS)
static int in_window(int low, int n, int high) { return MOD(n - low) <= MOD(high - low); }

void ec_lapm_init(ec_lapm *l, int role, double t401)
{
    memset(l, 0, sizeof *l);
    l->role = role;
    l->n401 = LAPM_DEFAULT_N401; l->k = LAPM_DEFAULT_K; l->n400 = DEFAULT_N400; l->t401 = t401;
    l->state = LS_DISCONNECTED;
    sm_bq_init(&l->pending); sm_bq_init(&l->out); sm_bq_init(&l->events);
}

static void drop_unacked(ec_lapm *l)
{
    int i;
    for (i = 0; i < EC_MODULUS; i++) { SM_FREE(l->unacked[i]); l->unacked_len[i] = 0; }
}

static void drop_held(ec_lapm *l)
{
    int i;
    for (i = 0; i < EC_MODULUS; i++) { SM_FREE(l->held[i]); l->held_len[i] = 0; l->has_held[i] = 0; }
}

void ec_lapm_free(ec_lapm *l)
{
    drop_unacked(l); drop_held(l);
    sm_bq_free(&l->pending); sm_bq_free(&l->out); sm_bq_free(&l->events);
}

static u8 *dup(const u8 *p, i32 n)
{
    u8 *d = (u8 *)sm_alloc((size_t)(n ? n : 1));
    if (n) memcpy(d, p, (size_t)n);
    return d;
}

static void send_frame(ec_lapm *l, const ec_frame *f, int kind)
{
    static u8 body[EC_MAX_OCTETS + 8];
    i32 n = ec_encode_frame(f, EC_DLCI_DATA, l->role, kind, body);
    sm_bq_push(&l->out, (u8)(n & 0xff)); sm_bq_push(&l->out, (u8)(n >> 8));
    sm_bq_pushn(&l->out, body, n);
}

static void send_simple(ec_lapm *l, int type, int nr, int pf, int kind)
{
    ec_frame f;
    memset(&f, 0, sizeof f);
    f.type = type; f.nr = nr; f.pf = pf;
    send_frame(l, &f, kind);
}

static void send_i(ec_lapm *l, int ns, const u8 *info, i32 n)
{
    ec_frame f;
    memset(&f, 0, sizeof f);
    f.type = FT_I; f.ns = ns; f.nr = l->vr; f.pf = 0; f.info = info; f.ninfo = n;
    send_frame(l, &f, EC_COMMAND);   /* N(R) rides along */
}

static void push_event(ec_lapm *l, int type, int cause, const u8 *d, i32 n)
{
    sm_bq_push(&l->events, (u8)type); sm_bq_push(&l->events, (u8)cause);
    sm_bq_push(&l->events, (u8)(n & 0xff)); sm_bq_push(&l->events, (u8)(n >> 8));
    sm_bq_pushn(&l->events, d, n);
}

int ec_lapm_poll_event(ec_lapm *l, int *cause, sm_bq *data)
{
    int type;
    i32 n;
    if (!l->events.len) return -1;
    type = sm_bq_shift(&l->events);
    *cause = sm_bq_shift(&l->events);
    n = sm_bq_shift(&l->events); n |= (i32)sm_bq_shift(&l->events) << 8;
    if (n) {
        sm_bq_pushn(data, &sm_bq_at(&l->events, 0), n);
        sm_bq_drop(&l->events, n);
    }
    return type;
}

static void start_timer(ec_lapm *l)
{
    l->timer_on = 1; l->timer = l->t401;
    if (!l->awaiting_on) { l->awaiting_on = 1; l->awaiting = 0; }   /* a retransmission is still the same wait */
}

static void stop_timer(ec_lapm *l)
{
    int had = l->awaiting_on;
    double waited = l->awaiting;
    l->timer_on = 0;
    l->awaiting_on = 0;
    if (had && l->retries == 0)
        l->t401 = SM_MAX(l->t401, SM_MIN(MAX_T401_MS, waited + floor(waited / 2)));
}

static void reset_variables(ec_lapm *l)
{
    l->vs = l->va = l->vr = 0;
    drop_held(l); drop_unacked(l);
    l->peer_busy = 0; l->reject_sent = 0; l->ack_pending = 0; l->timer_recovery = 0;
}

static void enter_disconnected(ec_lapm *l, int cause)
{
    l->state = LS_DISCONNECTED;
    stop_timer(l);
    sm_bq_clear(&l->pending); drop_unacked(l);
    push_event(l, LE_RELEASED, cause, 0, 0);
}

void ec_lapm_connect(ec_lapm *l)
{
    if (l->state == LS_AWAITING_ESTABLISHMENT) return;
    reset_variables(l);
    l->state = LS_AWAITING_ESTABLISHMENT;
    l->retries = 0;
    send_simple(l, FT_SABME, 0, 1, EC_COMMAND);   /* P set so the UA can be matched */
    start_timer(l);
}

void ec_lapm_disconnect(ec_lapm *l)
{
    if (l->state == LS_DISCONNECTED) return;
    sm_bq_clear(&l->pending); drop_unacked(l);
    l->state = LS_AWAITING_RELEASE;
    l->retries = 0;
    send_simple(l, FT_DISC, 0, 1, EC_COMMAND);
    start_timer(l);
}

i32 ec_lapm_queued(const ec_lapm *l) { return l->pending.len; }
void ec_lapm_send(ec_lapm *l, const u8 *d, i32 n) { if (n > 0) sm_bq_pushn(&l->pending, d, n); }

void ec_lapm_tick(ec_lapm *l, double dt)
{
    if (l->suspended) return;               /* 7.10.2: time not given is time frozen */
    if (l->awaiting_on) l->awaiting += dt;
    if (!l->timer_on) return;
    if (l->timer > dt) { l->timer -= dt; return; }
    l->timer_on = 0;
    l->t401 = SM_MIN(MAX_T401_MS, floor(l->t401 * 3 / 2));
    l->retries++;
    if (l->retries >= l->n400) { enter_disconnected(l, LC_NO_RESPONSE); return; }
    switch (l->state) {
    case LS_AWAITING_ESTABLISHMENT: send_simple(l, FT_SABME, 0, 1, EC_COMMAND); start_timer(l); break;
    case LS_AWAITING_RELEASE: send_simple(l, FT_DISC, 0, 1, EC_COMMAND); start_timer(l); break;
    case LS_CONNECTED:
        l->timer_recovery = 1;
        send_simple(l, FT_RR, l->vr, 1, EC_COMMAND);
        l->ack_pending = 0;
        start_timer(l);
        break;
    default: break;
    }
}

static void establish(ec_lapm *l)
{
    stop_timer(l);
    l->vs = l->va = l->vr = 0;
    l->state = LS_CONNECTED;
    push_event(l, LE_CONNECTED, 0, 0, 0);
}

static void acknowledge(ec_lapm *l, int nr)
{
    int was = l->va;
    if (!in_window(l->va, nr, l->vs)) return;
    while (l->va != nr) { SM_FREE(l->unacked[l->va]); l->unacked_len[l->va] = 0; l->va = MOD(l->va + 1); }
    if (l->va == l->vs) { stop_timer(l); l->retries = 0; }
    else if (l->va != was) { l->awaiting_on = 0; start_timer(l); }
}

static void retransmit_from(ec_lapm *l, int nr)
{
    int ns;
    if (!in_window(l->va, nr, l->vs)) return;
    for (ns = l->va; ns != l->vs; ns = MOD(ns + 1))
        if (in_window(nr, ns, l->vs)) send_i(l, ns, l->unacked[ns], l->unacked_len[ns]);
    l->ack_pending = 0;
    start_timer(l);
}

static void answer_poll(ec_lapm *l, int pf, int kind)
{
    if (pf && kind == EC_COMMAND) { send_simple(l, FT_RR, l->vr, 1, EC_RESPONSE); l->ack_pending = 0; }
}

static void resolve_timer_recovery(ec_lapm *l, int pf, int kind)
{
    if (!l->timer_recovery || !pf || kind != EC_RESPONSE) return;
    l->timer_recovery = 0;
    l->retries = 0;
    if (l->va != l->vs) retransmit_from(l, l->va);
}

static void deliver(ec_lapm *l, const u8 *info, i32 n)
{
    l->vr = MOD(l->vr + 1);
    l->reject_sent = 0;
    l->ack_pending = 1;
    if (n) push_event(l, LE_DATA, 0, info, n);
    while (l->has_held[l->vr]) {
        int at = l->vr;
        l->vr = MOD(l->vr + 1);
        if (l->held_len[at]) push_event(l, LE_DATA, 0, l->held[at], l->held_len[at]);
        SM_FREE(l->held[at]); l->held_len[at] = 0; l->has_held[at] = 0;
    }
}

static void on_i(ec_lapm *l, const ec_frame *f)
{
    acknowledge(l, f->nr);
    if (f->ns == l->vr) deliver(l, f->info, f->ninfo);
    else if (l->srej) {
        int top = MOD(l->vr + SM_MIN(l->k, EC_MODULUS - 1));
        if (in_window(l->vr, f->ns, top)) {
            SM_FREE(l->held[f->ns]);
            l->held[f->ns] = dup(f->info, f->ninfo); l->held_len[f->ns] = f->ninfo; l->has_held[f->ns] = 1;
        }
        if (!l->reject_sent) { l->reject_sent = 1; send_simple(l, FT_SREJ, l->vr, 0, EC_COMMAND); }
    } else if (!l->reject_sent) {
        l->reject_sent = 1;               /* 8.4.4: everything from V(R) again */
        send_simple(l, FT_REJ, l->vr, 0, EC_COMMAND);
    }
    if (f->pf) { send_simple(l, FT_RR, l->vr, 1, EC_RESPONSE); l->ack_pending = 0; }   /* 8.4.2.1 */
}

static void on_srej(ec_lapm *l, int nr)
{
    l->peer_busy = 0;
    if (MOD(nr - l->va) >= MOD(l->vs - l->va)) return;   /* not outstanding */
    send_i(l, nr, l->unacked[nr], l->unacked_len[nr]);
    l->ack_pending = 0;
    start_timer(l);
}

void ec_lapm_receive(ec_lapm *l, const ec_frame *f, int kind)
{
    if (l->state == LS_AWAITING_ESTABLISHMENT &&
        (f->type == FT_I || f->type == FT_RR || f->type == FT_RNR || f->type == FT_REJ || f->type == FT_SREJ))
        establish(l);
    switch (f->type) {
    case FT_SABME: {                                 /* in every state (8.8, 8.9) */
        int was = l->state == LS_CONNECTED;
        reset_variables(l);                          /* 8.2.4.3: unacknowledged I frames discarded */
        send_simple(l, FT_UA, 0, f->pf, EC_RESPONSE);
        l->state = LS_CONNECTED;
        stop_timer(l);
        push_event(l, was ? LE_RESET : LE_CONNECTED, 0, 0, 0);
        return;
    }
    case FT_DISC:
        if (l->state == LS_DISCONNECTED) { send_simple(l, FT_DM, 0, f->pf, EC_RESPONSE); return; }   /* 8.8 */
        send_simple(l, FT_UA, 0, f->pf, EC_RESPONSE);
        enter_disconnected(l, LC_PEER);
        return;
    case FT_UA:
        if (l->state == LS_AWAITING_ESTABLISHMENT && f->pf) establish(l);
        else if (l->state == LS_AWAITING_RELEASE && f->pf) enter_disconnected(l, LC_LOCAL);
        return;
    case FT_DM:
        if (l->state == LS_AWAITING_ESTABLISHMENT && f->pf) enter_disconnected(l, LC_REFUSED);
        else if (l->state == LS_AWAITING_RELEASE && f->pf) enter_disconnected(l, LC_LOCAL);
        else if (l->state == LS_CONNECTED) enter_disconnected(l, LC_REFUSED);
        return;
    default: break;
    }
    if (l->state != LS_CONNECTED) return;            /* 8.8: discarded */
    switch (f->type) {
    case FT_I: on_i(l, f); break;
    case FT_RR:
        l->peer_busy = 0; acknowledge(l, f->nr);
        resolve_timer_recovery(l, f->pf, kind); answer_poll(l, f->pf, kind);
        break;
    case FT_RNR:
        acknowledge(l, f->nr); l->peer_busy = 1;
        resolve_timer_recovery(l, f->pf, kind); answer_poll(l, f->pf, kind);
        break;
    case FT_REJ:
        l->peer_busy = 0; acknowledge(l, f->nr); retransmit_from(l, f->nr); answer_poll(l, f->pf, kind);
        break;
    case FT_SREJ: on_srej(l, f->nr); break;
    default: break;          /* UI, XID, TEST, FRMR: the peer's timers recover */
    }
}

static void pump(ec_lapm *l)
{
    if (l->state != LS_CONNECTED) return;
    while (!l->peer_busy && l->pending.len && MOD(l->vs - l->va) < l->k) {
        i32 n = SM_MIN(l->pending.len, l->n401);
        int ns = l->vs;
        SM_FREE(l->unacked[ns]);
        l->unacked[ns] = dup(&sm_bq_at(&l->pending, 0), n); l->unacked_len[ns] = n;
        sm_bq_drop(&l->pending, n);
        l->vs = MOD(l->vs + 1);
        send_i(l, ns, l->unacked[ns], n);
        l->ack_pending = 0;
        start_timer(l);
    }
    if (l->ack_pending) { l->ack_pending = 0; send_simple(l, FT_RR, l->vr, 0, EC_RESPONSE); }
}

i32 ec_lapm_poll_transmit(ec_lapm *l, u8 *body)
{
    i32 n;
    pump(l);
    if (!l->out.len) return 0;
    n = sm_bq_shift(&l->out); n |= (i32)sm_bq_shift(&l->out) << 8;
    memcpy(body, &sm_bq_at(&l->out, 0), (size_t)n);
    sm_bq_drop(&l->out, n);
    return n;
}

/* ============================ Xid.js ====================================== */
#define FI_GENERAL_PURPOSE 0x82
#define GI_PARAMETER 0x80
#define GI_PRIVATE   0xf0
#define GI_USER_DATA 0xff
#define PI_HDLC_OPTIONAL 3
#define PI_N401_TX 5
#define PI_N401_RX 6
#define PI_WIN_TX 7
#define PI_WIN_RX 8
#define PPI_PARAMETER_SET 0
#define PPI_COMPRESSION 1
#define PPI_CODEWORDS 2
#define PPI_MAX_STRING 3
#define UPI_PARAMETER_SET 0x40
#define UPI_CAPABILITY 0x41
#define UPI_REQUEST 0x42
#define UPI_CODEWORDS_TX 0x43
#define UPI_CODEWORDS_RX 0x44
#define UPI_MAX_STRING_TX 0x45
#define UPI_MAX_STRING_RX 0x46
#define UPI_HISTORY_TX 0x47
#define UPI_HISTORY_RX 0x48
#define BIT_SREJ_SINGLE 3
#define BIT_TEST_FRAME 14
#define BIT_FCS32 17
#define BIT_SREJ_MULTIPLE 24
#define BIT_CLEARED_BY_FCS32 16

static const u8 SET_V42[3] = { 0x56, 0x34, 0x32 };
static const u8 SET_V44[3] = { 0x56, 0x34, 0x34 };
static const int HDLC_REQUIRED[6] = { 2, 4, 8, 9, 12, 16 };

static int flipped(int c) { return c == 1 ? 2 : c == 2 ? 1 : c; }

static void offer_proposal(v44_offer *o, int compression)
{
    o->compression = compression;
    v44_params_of(&o->tx, V44_OFFERED_N2, V44_OFFERED_N7);
    v44_params_of(&o->rx, V44_OFFERED_N2, V44_OFFERED_N7);
}

/* Settled crosswise (7.4): this end's transmit against what the far end can receive. */
static int offer_resolve(v44_offer *out, const v44_offer *a, const v44_offer *b)
{
    int c = a->compression & flipped(b->compression) & 3;
    if (c == COMP_NEITHER) return 0;
    v44_params_resolve(&out->tx, &a->tx, &b->rx);
    v44_params_resolve(&out->rx, &a->rx, &b->tx);
    if (!v44_params_valid(&out->tx) || !v44_params_valid(&out->rx)) return 0;
    out->compression = c;
    return 1;
}

static void xid_empty(ec_xid *x)
{
    memset(x, 0, sizeof *x);
    x->n401_tx = x->n401_rx = x->win_tx = x->win_rx = -1;
    x->compression = -1; x->codewords = x->max_string = -1;
}

void ec_xid_proposal(ec_xid *x, int compression)
{
    xid_empty(x);
    x->n401_tx = x->n401_rx = LAPM_DEFAULT_N401;
    x->win_tx = x->win_rx = LAPM_DEFAULT_K;
    x->fcs32 = 1; x->srej_single = 1; x->test_frame = 1; x->srej_multiple = 0;
    x->compression = compression; x->codewords = V42B_OFFERED_N2; x->max_string = V42B_OFFERED_N7;
    x->has_v44 = 1; offer_proposal(&x->v44, compression);
}

static void put_param(u8 *out, i32 *n, int pi, const u8 *v, int len)
{
    int i;
    out[(*n)++] = (u8)pi; out[(*n)++] = (u8)len;
    for (i = 0; i < len; i++) out[(*n)++] = v[i];
}

static void put_be16(u8 *out, i32 *n, int pi, i32 v)
{
    u8 b[2];
    b[0] = (u8)((v >> 8) & 0xff); b[1] = (u8)(v & 0xff);
    put_param(out, n, pi, b, 2);
}

static void put_u8(u8 *out, i32 *n, int pi, i32 v)
{
    u8 b = (u8)(v & 0xff);
    put_param(out, n, pi, &b, 1);
}

static void put_subfield(u8 *out, i32 *n, int gi, const u8 *params, i32 len)
{
    out[(*n)++] = (u8)gi;
    out[(*n)++] = (u8)((len >> 8) & 0xff); out[(*n)++] = (u8)(len & 0xff);
    memcpy(out + *n, params, (size_t)len); *n += len;
}

/* Note 1: a command sets 2, 4, 8, 9, 12 and 16; a response clears 16 if it sets 17. */
static u32 hdlc_mask(const ec_xid *x, int kind)
{
    u32 m = 0;
    int i;
    for (i = 0; i < 6; i++) m |= (u32)1 << (HDLC_REQUIRED[i] - 1);
    if (x->srej_single) m |= (u32)1 << (BIT_SREJ_SINGLE - 1);
    if (x->test_frame) m |= (u32)1 << (BIT_TEST_FRAME - 1);
    if (x->fcs32) {
        m |= (u32)1 << (BIT_FCS32 - 1);
        if (kind == EC_RESPONSE) m &= ~((u32)1 << (BIT_CLEARED_BY_FCS32 - 1));
    }
    if (x->srej_multiple) m |= (u32)1 << (BIT_SREJ_MULTIPLE - 1);
    return m;
}

i32 ec_xid_encode(const ec_xid *x, int kind, u8 *out)
{
    u8 p[64];
    i32 n = 0, np = 0;
    u32 mask = hdlc_mask(x, kind);
    u8 mo[4];
    out[n++] = FI_GENERAL_PURPOSE;
    mo[0] = (u8)(mask & 0xff); mo[1] = (u8)((mask >> 8) & 0xff);
    mo[2] = (u8)((mask >> 16) & 0xff); mo[3] = (u8)((mask >> 24) & 0xff);
    /* three octets unless a bit past 24 is set: one real far end abandons the
       field on anything but 3 */
    put_param(p, &np, PI_HDLC_OPTIONAL, mo, mo[3] ? 4 : 3);
    if (x->n401_tx >= 0) put_be16(p, &np, PI_N401_TX, x->n401_tx * 8);
    if (x->n401_rx >= 0) put_be16(p, &np, PI_N401_RX, x->n401_rx * 8);
    if (x->win_tx >= 0) put_u8(p, &np, PI_WIN_TX, x->win_tx);
    if (x->win_rx >= 0) put_u8(p, &np, PI_WIN_RX, x->win_rx);
    put_subfield(out, &n, GI_PARAMETER, p, np);

    if (x->compression >= 0) {
        np = 0;
        put_param(p, &np, PPI_PARAMETER_SET, SET_V42, 3);        /* Note 2: always first */
        put_u8(p, &np, PPI_COMPRESSION, x->compression);
        if (x->codewords >= 0) put_be16(p, &np, PPI_CODEWORDS, x->codewords);
        if (x->max_string >= 0) put_u8(p, &np, PPI_MAX_STRING, x->max_string);
        put_subfield(out, &n, GI_PRIVATE, p, np);
    }

    if (x->has_v44) {
        const v44_offer *v = &x->v44;
        out[n++] = GI_USER_DATA;                                  /* no group length, last */
        put_param(out, &n, UPI_PARAMETER_SET, SET_V44, 3);
        put_u8(out, &n, UPI_CAPABILITY, 0);
        put_u8(out, &n, UPI_REQUEST, v->compression);
        put_be16(out, &n, UPI_CODEWORDS_TX, v->tx.n2);
        put_be16(out, &n, UPI_CODEWORDS_RX, v->rx.n2);
        put_u8(out, &n, UPI_MAX_STRING_TX, v->tx.n7);
        put_u8(out, &n, UPI_MAX_STRING_RX, v->rx.n7);
        put_be16(out, &n, UPI_HISTORY_TX, v->tx.n8);
        put_be16(out, &n, UPI_HISTORY_RX, v->rx.n8);
    }
    return n;
}

/* One or two octets, high-order first (Note 4); -1 otherwise (the default stands). */
static i32 be_u16(const u8 *v, int len) { return len == 1 ? v[0] : len == 2 ? ((i32)v[0] << 8) | v[1] : -1; }

/* One parameter off the front: 1 taken, 0 at the end, -1 running past. */
static int take_param(const u8 **f, i32 *n, int *pi, const u8 **v, int *len)
{
    i32 end;
    if (!*n) return 0;
    if (*n < 2) return -1;
    *pi = (*f)[0]; *len = (*f)[1]; end = 2 + *len;
    if (end > *n) return -1;
    *v = *f + 2;
    *f += end; *n -= end;
    return 1;
}

static int read_parameters(ec_xid *x, const u8 *f, i32 n)
{
    int pi, len, r, i;
    const u8 *v;
    while ((r = take_param(&f, &n, &pi, &v, &len)) > 0) {
        i32 u = be_u16(v, len);
        if (pi == PI_HDLC_OPTIONAL) {
            u32 mask = 0;
            if (!len) continue;
            for (i = 0; i < SM_MIN(4, len); i++) mask |= (u32)v[i] << (8 * i);
            x->srej_single = (int)((mask >> (BIT_SREJ_SINGLE - 1)) & 1);
            x->test_frame = (int)((mask >> (BIT_TEST_FRAME - 1)) & 1);
            x->fcs32 = (int)((mask >> (BIT_FCS32 - 1)) & 1);
            x->srej_multiple = (int)((mask >> (BIT_SREJ_MULTIPLE - 1)) & 1);
        } else if (pi == PI_N401_TX) x->n401_tx = u < 0 ? -1 : u / 8;
        else if (pi == PI_N401_RX) x->n401_rx = u < 0 ? -1 : u / 8;
        else if (pi == PI_WIN_TX) x->win_tx = u < 0 ? -1 : u & 0xff;
        else if (pi == PI_WIN_RX) x->win_rx = u < 0 ? -1 : u & 0xff;
    }
    return r;
}

static int read_private(ec_xid *x, const u8 *f, i32 n)
{
    int pi, len, r, is_v42bis = 0;
    const u8 *v;
    while ((r = take_param(&f, &n, &pi, &v, &len)) > 0) {
        if (pi == PPI_PARAMETER_SET) is_v42bis = len == 3 && !memcmp(v, SET_V42, 3);
        else if (!is_v42bis) continue;          /* everything after belongs to the set it named */
        else if (pi == PPI_COMPRESSION) x->compression = len ? v[0] & 3 : -1;
        else if (pi == PPI_CODEWORDS) x->codewords = be_u16(v, len);
        else if (pi == PPI_MAX_STRING) x->max_string = len ? v[0] : -1;
    }
    return r;
}

static int read_user_data(ec_xid *x, const u8 *f, i32 n)
{
    int pi, len, r, is_v44 = 0, said = 0;
    const u8 *v;
    v44_offer o;
    offer_proposal(&o, COMP_NEITHER);          /* unreadable parameters leave these */
    while ((r = take_param(&f, &n, &pi, &v, &len)) > 0) {
        i32 u16 = be_u16(v, len), u8v = len ? v[0] : -1;
        if (pi == UPI_PARAMETER_SET) { is_v44 = len == 3 && !memcmp(v, SET_V44, 3); continue; }
        if (!is_v44) continue;
        switch (pi) {
        case UPI_REQUEST: if (u8v >= 0) { o.compression = (int)(u8v & 3); said = 1; } break;
        case UPI_CODEWORDS_TX: if (u16 >= 0) o.tx.n2 = u16; break;
        case UPI_CODEWORDS_RX: if (u16 >= 0) o.rx.n2 = u16; break;
        case UPI_MAX_STRING_TX: if (u8v >= 0) o.tx.n7 = u8v; break;
        case UPI_MAX_STRING_RX: if (u8v >= 0) o.rx.n7 = u8v; break;
        case UPI_HISTORY_TX: if (u16 >= 0) o.tx.n8 = u16; break;
        case UPI_HISTORY_RX: if (u16 >= 0) o.rx.n8 = u16; break;
        default: break;        /* C0's packet bits are "ignored for modem connections" */
        }
    }
    if (r < 0) return r;
    if (is_v44 && said) { x->has_v44 = 1; x->v44 = o; }
    return 0;
}

/* 12.2.2: unrecognised fields are ignored; what fails is a field that cannot be walked. */
int ec_xid_decode(ec_xid *x, const u8 *body, i32 n)
{
    i32 pos = 1;
    xid_empty(x);
    if (!n) return -1;
    if (body[0] != FI_GENERAL_PURPOSE) return -1;
    while (pos < n) {
        int gi = body[pos];
        i32 gl, start, end;
        if (gi == GI_USER_DATA) return read_user_data(x, body + pos + 1, n - pos - 1) < 0 ? -1 : 0;
        if (pos + 3 > n) return -1;
        gl = ((i32)body[pos + 1] << 8) | body[pos + 2];
        start = pos + 3; end = start + gl;
        if (end > n) return -1;
        if (gi == GI_PARAMETER) { if (read_parameters(x, body + start, gl) < 0) return -1; }
        else if (gi == GI_PRIVATE) { if (read_private(x, body + start, gl) < 0) return -1; }
        pos = end;                       /* an unrecognised group is skipped whole */
    }
    return 0;
}

static i32 lower(i32 a, i32 b, i32 def) { if (a < 0) a = def; if (b < 0) b = def; return SM_MIN(a, b); }

/* The lower value where they differ (9.2.3, 9.2.4, V.42bis 5.1). */
void ec_xid_resolve(ec_xid *out, const ec_xid *a, const ec_xid *b)
{
    v42b_params bp;
    xid_empty(out);
    out->codewords = lower(a->codewords, b->codewords, V42B_DEFAULT_N2);
    out->max_string = lower(a->max_string, b->max_string, V42B_DEFAULT_N7);
    out->compression = a->compression >= 0 && b->compression >= 0 ? a->compression & b->compression & 3 : -1;
    bp.n2 = out->codewords; bp.n7 = (int)out->max_string;
    if (out->compression > 0 && v42b_params_validate(&bp)) out->compression = COMP_NEITHER;
    out->n401_tx = lower(a->n401_tx, b->n401_tx, LAPM_DEFAULT_N401);
    out->n401_rx = lower(a->n401_rx, b->n401_rx, LAPM_DEFAULT_N401);
    out->win_tx = lower(a->win_tx, b->win_tx, LAPM_DEFAULT_K);
    out->win_rx = lower(a->win_rx, b->win_rx, LAPM_DEFAULT_K);
    out->fcs32 = a->fcs32 && b->fcs32; out->srej_single = a->srej_single && b->srej_single;
    out->test_frame = a->test_frame && b->test_frame; out->srej_multiple = a->srej_multiple && b->srej_multiple;
    out->has_v44 = a->has_v44 && b->has_v44 && offer_resolve(&out->v44, &a->v44, &b->v44);
}

/* This proposal as an answer naming one algorithm at most (V.44 7.3 NOTE). */
void ec_xid_answering(ec_xid *out, const ec_xid *mine, const ec_xid *settled)
{
    *out = *mine;
    if (settled->has_v44) out->compression = -1;
    else {
        out->has_v44 = 0;
        if (settled->compression == COMP_NEITHER) out->compression = COMP_NEITHER;
    }
}

int ec_xid_v42bis_params(const ec_xid *x, v42b_params *p)
{
    if (x->compression < 0 || x->compression == COMP_NEITHER) return 0;
    p->n2 = x->codewords >= 0 ? x->codewords : V42B_DEFAULT_N2;
    p->n7 = x->max_string >= 0 ? (int)x->max_string : V42B_DEFAULT_N7;
    return 1;
}
