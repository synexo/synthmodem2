/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2026 Joseph Quinn
 *
 * C port of SynthLink's ec/Stack.js (ported from BinModem
 * <https://github.com/CasualArclamp/BinModem> crates/ec/src/stack.rs at commit
 * 623f935e28fe6de3a8a4f41492feb46e1bb86c3a of <https://github.com/synexo/BinModem>;
 * copyright the BinModem authors, GPL-3.0-or-later, see NOTICE) and of
 * ec/ErrorControl.js: V.42 run over a data pump's synchronous bit stream.
 *
 * The terminal is told it has connected only once error control is settled.
 * With none, the bit stream carries start-stop characters (V.14), deframed by
 * one deframer from the detection phase's own bits onward, so a far end that
 * began typing at once loses no character at the change (V.42 Appendix I.3).
 */
#include "ec.h"
#include "ec_int.h"

#define LEADING_FLAGS 16
#define XID_N400 1
#define UNDECODABLE_RESETS 3
#define ENCODE_CHUNK 512
#define DEFAULT_T400_MS 750.0

enum { PH_DETECTING, PH_NEGOTIATING, PH_PROTOCOL, PH_TRANSPARENT };
enum { CK_V42BIS, CK_V44 };

typedef struct {
    int kind, speculative, negotiated;
    v42b_params bp; v44_params tx, rx;
    v42b_enc be; v42b_dec bd;
    v44_enc ve; v44_dec vd;
} compressor;

typedef struct {
    int role;
    ec_lapm lapm;
    sm_bq tx_raw;
    ec_henc enc; ec_hdec *dec;
    compressor *comp;
    sm_bq delivered;
    i32 damaged;
    int phase;
    int has_orig, has_ans; ec_dorig orig; ec_dans ans;
    int offer, offer_v44, offer_v42bis;
    int guessed_wrong, declared;
    int heard_xid, heard_answer;
    int agreed_fcs, established, undecodable, gave_up, opened;
    int xid_due; double xid_ms; int xid_retries;
    int sabme_wait_on; double sabme_wait;
    double round_trip_ms, far_late_ms;
    ec_bits unclaimed;
    int suspended;
    sm_bq scratch;
} ec_stack;

struct sm_ec {
    sm_proto *pump;
    ec_stack st;
    sm_ec_events ev;
    int settled, plain;
    sm_bq held;
    int df_state, df_bit, df_byte;       /* AsyncDeframer */
    sm_bq tx_bits, rx_plain;
    sm_bitlink link;
};

/* ---- the compressor --------------------------------------------------------- */
static void comp_open(compressor *c)
{
    if (c->kind == CK_V42BIS) { v42b_enc_init(&c->be, &c->bp); v42b_dec_init(&c->bd, &c->bp); }
    else { v44_enc_init(&c->ve, &c->tx); v44_dec_init(&c->vd, &c->rx); }
}

static void comp_close(compressor *c)
{
    if (c->kind == CK_V42BIS) { v42b_enc_free(&c->be); v42b_dec_free(&c->bd); }
    else { v44_enc_free(&c->ve); v44_dec_free(&c->vd); }
}

static void comp_drop(ec_stack *s) { if (s->comp) { comp_close(s->comp); free(s->comp); s->comp = 0; } }

static void enable_v42bis(ec_stack *s, const v42b_params *p)
{
    comp_drop(s);
    s->comp = SM_NEW(compressor);
    s->comp->kind = CK_V42BIS; s->comp->bp = *p; s->comp->negotiated = 1;
    comp_open(s->comp);
}

static void enable_v44(ec_stack *s, const v44_params *tx, const v44_params *rx)
{
    comp_drop(s);
    s->comp = SM_NEW(compressor);
    s->comp->kind = CK_V44; s->comp->tx = *tx; s->comp->rx = *rx; s->comp->negotiated = 1;
    comp_open(s->comp);
}

static void comp_reinitialize(compressor *c) { comp_close(c); comp_open(c); }

static void comp_encode(compressor *c, const u8 *d, i32 n, int end, sm_bq *out)
{
    if (c->kind == CK_V42BIS) { v42b_enc_encode(&c->be, d, n, out); if (end) v42b_enc_flush(&c->be, out); }
    else { v44_enc_encode(&c->ve, d, n, out); if (end) v44_enc_flush(&c->ve, out); }
}

static int comp_decode(compressor *c, const u8 *d, i32 n, sm_bq *out)
{
    return c->kind == CK_V42BIS ? v42b_dec_decode(&c->bd, d, n, out) : v44_dec_decode(&c->vd, d, n, out);
}

/* ---- Stack.js ----------------------------------------------------------------- */
static double t400_ms(const ec_stack *s) { return DEFAULT_T400_MS + s->round_trip_ms + s->far_late_ms; }

static void start_detect(ec_stack *s)
{
    if (s->has_orig) ec_dorig_free(&s->orig);
    if (s->has_ans) ec_dans_free(&s->ans);
    s->has_orig = s->has_ans = 0;
    if (s->role == EC_ORIGINATOR) { ec_dorig_init(&s->orig, t400_ms(s)); s->has_orig = 1; }
    else { ec_dans_init(&s->ans, t400_ms(s), 0); s->has_ans = 1; }
}

static void stack_init(ec_stack *s, int role, double t401)
{
    memset(s, 0, sizeof *s);
    s->role = role;
    ec_lapm_init(&s->lapm, role, t401);
    sm_bq_init(&s->tx_raw); sm_bq_init(&s->delivered); sm_bq_init(&s->scratch);
    ec_henc_init(&s->enc, EC_FCS16);
    s->dec = SM_NEW(ec_hdec);
    ec_hdec_init(s->dec, EC_FCS16);
    s->phase = PH_DETECTING;
    s->offer = COMP_NEITHER; s->offer_v44 = 1; s->offer_v42bis = 1;
    s->agreed_fcs = EC_FCS16;
    ec_bits_init(&s->unclaimed);
    start_detect(s);
}

static void stack_free(ec_stack *s)
{
    ec_lapm_free(&s->lapm);
    sm_bq_free(&s->tx_raw); sm_bq_free(&s->delivered); sm_bq_free(&s->scratch);
    ec_henc_free(&s->enc); free(s->dec);
    comp_drop(s);
    if (s->has_orig) ec_dorig_free(&s->orig);
    if (s->has_ans) ec_dans_free(&s->ans);
    ec_bits_free(&s->unclaimed);
}

static void proposal(const ec_stack *s, ec_xid *x)
{
    ec_xid_proposal(x, s->offer);
    x->codewords = V42B_OFFERED_N2;
    x->max_string = V42B_OFFERED_N7;
    if (!s->offer_v42bis) x->compression = COMP_NEITHER;
    if (!s->offer_v44) x->has_v44 = 0;
}

static int may_follow_ecm(const ec_stack *s)
{
    return !s->guessed_wrong && !s->heard_xid && !s->heard_answer &&
           (s->offer == COMP_BOTH || s->offer == COMP_R_TO_I);
}

static const char *compression_name(const ec_stack *s)
{
    return !s->comp ? 0 : s->comp->kind == CK_V42BIS ? "V.42bis" : "V.44";
}

static int stack_settled(const ec_stack *s)
{
    if (s->phase == PH_DETECTING || s->phase == PH_NEGOTIATING) return 0;
    if (s->phase == PH_TRANSPARENT) return 1;
    return s->lapm.state == LS_CONNECTED || s->gave_up;
}

static void end_detect(ec_stack *s, int keep_heard)
{
    ec_bits *h = s->has_orig ? &s->orig.heard : s->has_ans ? &s->ans.heard : 0;
    i32 i;
    if (keep_heard && h) for (i = 0; i < h->n; i++) ec_bits_push(&s->unclaimed, ec_bits_get(h, i));
    if (s->has_orig) ec_dorig_free(&s->orig);
    if (s->has_ans) ec_dans_free(&s->ans);
    s->has_orig = s->has_ans = 0;
}

static void enter_negotiating(ec_stack *s)
{
    end_detect(s, 0);
    s->phase = PH_NEGOTIATING; s->xid_due = 1; s->xid_ms = 0; s->xid_retries = 0;
}

static void detect_failed(ec_stack *s)
{
    end_detect(s, 1);
    s->phase = PH_TRANSPARENT;
}

static void begin_protocol(ec_stack *s)
{
    if (s->phase == PH_PROTOCOL) return;
    s->phase = PH_PROTOCOL;
    if (s->agreed_fcs == EC_FCS32) {
        s->dec->either = 1;
        if (s->role == EC_ORIGINATOR) s->enc.fcs = EC_FCS32;
    }
    if (s->role == EC_ORIGINATOR) ec_lapm_connect(&s->lapm);
    else { s->sabme_wait_on = 1; s->sabme_wait = 0; }
}

static void settle_detection(ec_stack *s, int o)
{
    int still = s->has_ans && !ec_dans_finished_sending(&s->ans);   /* the answerer still saying it */
    ec_answer a;
    switch (o) {
    case OUT_PENDING: return;
    case OUT_TEXT: detect_failed(s); return;
    case OUT_ANSWERED:
        a = s->orig.answer;
        if (ec_answer_error_controlled(&a)) { if (still) return; enter_negotiating(s); }
        else detect_failed(s);
        return;
    case OUT_PROTOCOL_STARTED:
        enter_negotiating(s); s->lapm.n400 = LAPM_UNCONFIRMED_N400;
        return;
    case OUT_ORIG_DETECTED:
        if (still) return;             /* finish saying it */
        enter_negotiating(s);
        return;
    case OUT_TIMED_OUT:
        if (s->declared) { enter_negotiating(s); s->lapm.n400 = LAPM_UNCONFIRMED_N400; }
        else detect_failed(s);
        return;
    default: return;
    }
}

static void stack_drain(ec_stack *s)
{
    sm_bq *arrived = &s->scratch;
    int type, cause;
    sm_bq_clear(arrived);
    while ((type = ec_lapm_poll_event(&s->lapm, &cause, arrived)) >= 0) {
        if (type == LE_CONNECTED) { s->established = 1; if (s->comp) comp_reinitialize(s->comp); }
        else if (type == LE_RESET) { if (s->comp) comp_reinitialize(s->comp); }
        else if (type == LE_RELEASED && (cause == LC_NO_RESPONSE || cause == LC_REFUSED) && !s->established) {
            s->gave_up = 1; s->phase = PH_TRANSPARENT;
        }
    }
    if (!arrived->len) return;
    if (!s->comp && may_follow_ecm(s)) {
        /* compression the far end may have started in band, unannounced */
        v42b_params p;
        p.n2 = V42B_OFFERED_N2; p.n7 = V42B_OFFERED_N7;
        enable_v42bis(s, &p);
        s->comp->speculative = 1;
    }
    if (!s->comp) { sm_bq_pushn(&s->delivered, &sm_bq_at(arrived, 0), arrived->len); return; }
    if (comp_decode(s->comp, &sm_bq_at(arrived, 0), arrived->len, &s->delivered) < 0) {
        if (s->comp->speculative) {
            comp_drop(s); s->guessed_wrong = 1;
            sm_bq_pushn(&s->delivered, &sm_bq_at(arrived, 0), arrived->len);
            return;
        }
        s->undecodable++;
        if (s->undecodable > UNDECODABLE_RESETS) ec_lapm_disconnect(&s->lapm); else ec_lapm_connect(&s->lapm);
    }
}

static void stack_tick(ec_stack *s, double dt)
{
    if (s->suspended) { ec_lapm_tick(&s->lapm, dt); stack_drain(s); return; }
    if (s->phase == PH_DETECTING) {
        int o = s->has_orig ? ec_dorig_tick(&s->orig, dt) : s->has_ans ? ec_dans_tick(&s->ans, dt) : OUT_PENDING;
        settle_detection(s, o);
    } else if (s->phase == PH_NEGOTIATING) {
        s->xid_ms += dt;
        if (!s->xid_due) {
            if (s->xid_retries < XID_N400) {
                if (s->xid_ms >= s->lapm.t401) { s->xid_retries++; s->xid_due = 1; }   /* 8.10.3 */
            } else {
                double last = SM_MIN(SM_MAX((double)LAPM_PROPAGATION_MS, s->round_trip_ms), s->lapm.t401);
                if (s->xid_ms >= last) begin_protocol(s);                        /* 8.10.3's other ending */
            }
        }
    } else if (s->sabme_wait_on) {
        if (s->established || s->lapm.state != LS_DISCONNECTED) s->sabme_wait_on = 0;
        else if ((s->sabme_wait += dt) >= (s->lapm.n400 + 1) * s->lapm.t401) {
            s->sabme_wait_on = 0; s->gave_up = 1; s->phase = PH_TRANSPARENT;
        }
    }
    ec_lapm_tick(&s->lapm, dt);
    stack_drain(s);
}

static void stack_send(ec_stack *s, const u8 *d, i32 n)
{
    if (n <= 0) return;
    if (s->comp && !s->comp->speculative) sm_bq_pushn(&s->tx_raw, d, n);
    else ec_lapm_send(&s->lapm, d, n);           /* speculative decodes only */
}

static void feed_lapm(ec_stack *s)
{
    compressor *c = s->comp;
    if (!c || c->speculative) {
        if (s->tx_raw.len) { ec_lapm_send(&s->lapm, &sm_bq_at(&s->tx_raw, 0), s->tx_raw.len); sm_bq_clear(&s->tx_raw); }
        return;
    }
    if (s->lapm.state != LS_CONNECTED) return;
    while (s->tx_raw.len && ec_lapm_queued(&s->lapm) < s->lapm.n401) {
        i32 take = SM_MIN(s->tx_raw.len, ENCODE_CHUNK);
        sm_bq_clear(&s->scratch);
        comp_encode(c, &sm_bq_at(&s->tx_raw, 0), take, s->tx_raw.len == take, &s->scratch);
        sm_bq_drop(&s->tx_raw, take);
        if (s->scratch.len) ec_lapm_send(&s->lapm, &sm_bq_at(&s->scratch, 0), s->scratch.len);
    }
}

static int stack_next_bit(ec_stack *s)
{
    static u8 body[EC_MAX_OCTETS + 8];
    int b;
    if (s->phase == PH_DETECTING)
        return s->has_orig ? ec_dorig_transmit(&s->orig) : s->has_ans ? ec_dans_transmit(&s->ans) : 1;
    if (s->phase == PH_TRANSPARENT) return 1;
    if (ec_henc_empty(&s->enc)) {
        int queued = 0;
        i32 n;
        if (!s->opened) {
            s->opened = 1;
            ec_henc_idle(&s->enc, LEADING_FLAGS);
            b = ec_henc_next_bit(&s->enc);
            return b < 0 ? 1 : b;
        }
        if (s->phase == PH_NEGOTIATING && s->xid_due) {
            ec_xid x;
            u8 info[128];
            ec_frame f;
            s->xid_due = 0; s->xid_ms = 0;
            proposal(s, &x);
            memset(&f, 0, sizeof f);
            f.type = FT_XID; f.info = info; f.ninfo = ec_xid_encode(&x, EC_COMMAND, info);
            n = ec_encode_frame(&f, EC_DLCI_DATA, s->role, EC_COMMAND, body);
            ec_henc_frame_with(&s->enc, body, n, EC_FCS16);
            queued = 1;
        }
        feed_lapm(s);
        while ((n = ec_lapm_poll_transmit(&s->lapm, body)) > 0) {
            ec_henc_frame(&s->enc, body, n);
            queued = 1;
        }
        if (!queued) ec_henc_idle(&s->enc, 1);
    }
    b = ec_henc_next_bit(&s->enc);
    return b < 0 ? 1 : b;
}

static void receive_xid(ec_stack *s, const u8 *info, i32 n, int kind)
{
    ec_xid theirs, mine, agreed;
    v42b_params bp;
    if (ec_xid_decode(&theirs, info, n) < 0) { s->damaged++; return; }
    if (kind == EC_COMMAND) s->heard_xid = 1; else s->heard_answer = 1;
    proposal(s, &mine);
    ec_xid_resolve(&agreed, &mine, &theirs);
    if (agreed.has_v44) {
        sm_log(SM_LOG_DEBUG, "V42", "XID enabling V.44");
        enable_v44(s, &agreed.v44.tx, &agreed.v44.rx);
    } else if (ec_xid_v42bis_params(&agreed, &bp)) {
        sm_log(SM_LOG_DEBUG, "V42", "XID enabling V.42bis");
        enable_v42bis(s, &bp);
    } else if (s->lapm.state != LS_CONNECTED) {
        if (s->comp && s->comp->negotiated) comp_drop(s);
    }
    if (agreed.fcs32) {
        s->agreed_fcs = EC_FCS32;
        if (s->phase == PH_PROTOCOL && s->lapm.state != LS_CONNECTED) s->dec->either = 1;
    }
    s->lapm.srej = agreed.srej_single;
    s->lapm.n401 = SM_MIN(agreed.n401_tx, agreed.n401_rx);
    s->lapm.k = SM_MIN(agreed.win_tx, agreed.win_rx);
    if (kind == EC_COMMAND) {
        static u8 body[160];
        ec_xid ans;
        u8 ainfo[128];
        ec_frame f;
        i32 bn;
        ec_xid_answering(&ans, &mine, &agreed);
        memset(&f, 0, sizeof f);
        f.type = FT_XID; f.info = ainfo; f.ninfo = ec_xid_encode(&ans, EC_RESPONSE, ainfo);
        bn = ec_encode_frame(&f, EC_DLCI_DATA, s->role, EC_RESPONSE, body);
        ec_henc_frame_with(&s->enc, body, bn, EC_FCS16);
    }
    begin_protocol(s);
}

static void stack_feed_bit(ec_stack *s, int bit)
{
    int r, kind = 0;
    ec_frame f;
    bit = bit ? 1 : 0;
    if (s->phase == PH_DETECTING) {
        int o = s->has_orig ? ec_dorig_receive(&s->orig, bit) : s->has_ans ? ec_dans_receive(&s->ans, bit) : OUT_PENDING;
        settle_detection(s, o);
        return;
    }
    if (s->phase == PH_TRANSPARENT) { ec_bits_push(&s->unclaimed, bit); return; }
    r = ec_hdec_feed(s->dec, bit);
    if (!r) return;
    if (r < 0) { s->damaged++; return; }
    if (ec_decode_frame(s->dec->frame, s->dec->nframe, s->role, &f, &kind) < 0) { s->damaged++; return; }
    if (f.type == FT_XID) { receive_xid(s, f.info, f.ninfo, kind); return; }   /* not LAPM's */
    if (f.type == FT_SABME || f.type == FT_UA) {
        int w = s->dec->matched;
        ec_hdec_set_fcs(s->dec, w); s->enc.fcs = w;
    }
    ec_lapm_receive(&s->lapm, &f, kind);
    stack_drain(s);
}

/* ---- ErrorControl.js ---------------------------------------------------------- */
static void deframe(sm_ec *ec, int b)
{
    if (ec->df_state == 0) { if (!b) { ec->df_state = 1; ec->df_bit = 0; ec->df_byte = 0; } return; }
    if (ec->df_state == 1) {
        ec->df_byte |= (b ? 1 : 0) << ec->df_bit;
        if (++ec->df_bit == 8) ec->df_state = 2;
        return;
    }
    ec->df_state = 0;
    if (b) sm_bq_push(&ec->rx_plain, (u8)ec->df_byte);
}

/* no error control: everything the stack did not claim, through the one deframer */
static void go_plain(sm_ec *ec)
{
    i32 i;
    ec->plain = 1;
    for (i = 0; i < ec->st.unclaimed.n; i++) deframe(ec, ec_bits_get(&ec->st.unclaimed, i));
    ec_bits_clear(&ec->st.unclaimed);
}

static void link_feed(void *ctx, int b)
{
    sm_ec *ec = (sm_ec *)ctx;
    if (ec->plain) { deframe(ec, b); return; }
    stack_feed_bit(&ec->st, b);
    if (ec->st.phase == PH_TRANSPARENT) go_plain(ec);
}

static int link_next(void *ctx)
{
    sm_ec *ec = (sm_ec *)ctx;
    if (ec->plain) { int b = sm_bq_shift(&ec->tx_bits); return b < 0 ? 1 : b; }
    return stack_next_bit(&ec->st);
}

sm_ec *sm_ec_new(sm_role role, sm_proto *pump, i32 bps, sm_compression comp,
                 int declared_lapm, double far_late_ms, double round_trip_ms,
                 const sm_ec_events *ev)
{
    sm_ec *ec = SM_NEW(sm_ec);
    i32 b = bps ? bps : 2400;
    /* t401For: propagation plus one full frame and its acknowledgement */
    double t401 = LAPM_PROPAGATION_MS + floor((double)((LAPM_DEFAULT_N401 + 6) * 8 + 6 * 8) * 1000 / SM_MAX(1, b));
    ec->pump = pump;
    ec->ev = *ev;
    stack_init(&ec->st, role == SM_ORIGINATE ? EC_ORIGINATOR : EC_ANSWERER, t401);
    /* both ends said LAPM in V.8: an ADP that does not come was lost on the line */
    if (declared_lapm) ec->st.declared = 1;
    ec->st.far_late_ms = far_late_ms;
    if (round_trip_ms) ec->st.round_trip_ms = sm_jsround(round_trip_ms);
    start_detect(&ec->st);
    if (comp != SM_COMP_NONE) {
        ec->st.offer = COMP_BOTH;
        if (comp == SM_COMP_V44) ec->st.offer_v42bis = 0;
        if (comp == SM_COMP_V42BIS) ec->st.offer_v44 = 0;
    }
    sm_bq_init(&ec->held); sm_bq_init(&ec->tx_bits); sm_bq_init(&ec->rx_plain);
    ec->link.next_bit = link_next; ec->link.feed_bit = link_feed; ec->link.ctx = ec;
    pump->ops->set_bit_link(pump, &ec->link);
    return ec;
}

void sm_ec_free(sm_ec *ec)
{
    if (!ec) return;
    stack_free(&ec->st);
    sm_bq_free(&ec->held); sm_bq_free(&ec->tx_bits); sm_bq_free(&ec->rx_plain);
    free(ec);
}

/* the same link carried on by another pump instance (V.90's retrain) */
void sm_ec_relink(sm_ec *ec, sm_proto *pump)
{
    ec->pump = pump;
    pump->ops->set_bit_link(pump, &ec->link);
}

/* characters the pump framed before the link was set, put back as their bits */
void sm_ec_heard(sm_ec *ec, const u8 *buf, i32 n)
{
    i32 k;
    int i;
    for (k = 0; k < n; k++) {
        link_feed(ec, 0);
        for (i = 0; i < 8; i++) link_feed(ec, (buf[k] >> i) & 1);
        link_feed(ec, 1);
    }
}

static void plain_write(sm_ec *ec, const u8 *d, i32 n)
{
    i32 k;
    int i;
    for (k = 0; k < n; k++) {             /* V.14: start, eight data bits low first, stop */
        sm_bq_push(&ec->tx_bits, 0);
        for (i = 0; i < 8; i++) sm_bq_push(&ec->tx_bits, (u8)((d[k] >> i) & 1));
        sm_bq_push(&ec->tx_bits, 1);
    }
}

void sm_ec_write(sm_ec *ec, const u8 *d, i32 n)
{
    if (n <= 0) return;
    if (!ec->settled) { sm_bq_pushn(&ec->held, d, n); return; }
    if (!ec->plain) { stack_send(&ec->st, d, n); return; }
    plain_write(ec, d, n);
}

static void collect(sm_ec *ec)
{
    if (!ec->plain && ec->st.delivered.len) {
        if (ec->rx_plain.len) sm_bq_pushn(&ec->st.delivered, &sm_bq_at(&ec->rx_plain, 0), ec->rx_plain.len);
        sm_bq_clear(&ec->rx_plain);
        if (ec->ev.on_data) ec->ev.on_data(ec->ev.ctx, &sm_bq_at(&ec->st.delivered, 0), ec->st.delivered.len);
        sm_bq_clear(&ec->st.delivered);
    } else if (ec->rx_plain.len) {
        if (ec->ev.on_data) ec->ev.on_data(ec->ev.ctx, &sm_bq_at(&ec->rx_plain, 0), ec->rx_plain.len);
        sm_bq_clear(&ec->rx_plain);
    }
    if (!ec->settled && (ec->plain || stack_settled(&ec->st))) {
        int lapm = !ec->plain && ec->st.lapm.state == LS_CONNECTED;
        sm_bq held;
        ec->settled = 1;
        if (ec->ev.on_settled) ec->ev.on_settled(ec->ev.ctx, lapm ? "LAPM" : "NONE", lapm ? compression_name(&ec->st) : 0);
        held = ec->held; sm_bq_init(&ec->held);
        if (held.len) sm_ec_write(ec, &sm_bq_at(&held, 0), held.len);
        sm_bq_free(&held);
    }
}

/* time passing, in milliseconds of the modem's own audio */
void sm_ec_tick(sm_ec *ec, double ms)
{
    if (!ec->plain) {
        /* 7.10: a retrain takes the line away; every timer here would count a
           silence that means nothing, so the stack is suspended until it is back */
        int carrying = ec->pump->ops->carrying ? ec->pump->ops->carrying(ec->pump) : -1;
        if (carrying == 0 && !ec->st.suspended) { ec->st.suspended = 1; ec->st.lapm.suspended = 1; }
        else if (carrying != 0 && ec->st.suspended) { ec->st.suspended = 0; ec->st.lapm.suspended = 0; }
        stack_tick(&ec->st, ms);
        if (ec->st.phase == PH_TRANSPARENT) go_plain(ec);
    }
    collect(ec);
}

i32 sm_ec_tx_pending(sm_ec *ec)
{
    return ec->held.len + (ec->plain ? (ec->tx_bits.len + 9) / 10 : ec_lapm_queued(&ec->st.lapm) + ec->st.tx_raw.len);
}

const char *sm_ec_stage(sm_ec *ec)
{
    if (ec->settled) return 0;
    switch (ec->st.phase) {
    case PH_DETECTING: return "v42-detect";
    case PH_NEGOTIATING: return "v42-xid";
    case PH_PROTOCOL: return ec->st.lapm.state == LS_CONNECTED ? 0 : "v42-sabme";
    default: return 0;
    }
}

int sm_ec_settled(sm_ec *ec) { return ec->settled; }
