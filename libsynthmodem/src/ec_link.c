/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2026 Joseph Quinn
 *
 * C port of SynthLink's ec/Bits.js, Frame.js, Hdlc.js and Detect.js, ported
 * from BinModem <https://github.com/CasualArclamp/BinModem> crates/ec
 * (bits.rs, frame.rs, hdlc.rs, detect.rs) at commit
 * 623f935e28fe6de3a8a4f41492feb46e1bb86c3a of <https://github.com/synexo/BinModem>.
 * Copyright the BinModem authors; GPL-3.0-or-later. See NOTICE.
 */
#include "ec_int.h"

/* ---- packed bits ---------------------------------------------------------- */
void ec_bits_init(ec_bits *b) { b->d = 0; b->n = b->cap = 0; }
void ec_bits_free(ec_bits *b) { SM_FREE(b->d); b->n = b->cap = 0; }
void ec_bits_clear(ec_bits *b) { b->n = 0; }
void ec_bits_push(ec_bits *b, int bit)
{
    if (b->n >= b->cap) {
        i32 nc = b->cap ? b->cap * 2 : 1024;
        b->d = (u8 *)sm_realloc(b->d, (size_t)(nc >> 3));
        memset(b->d + (b->cap >> 3), 0, (size_t)((nc - b->cap) >> 3));
        b->cap = nc;
    }
    if (bit) b->d[b->n >> 3] |= (u8)(1 << (b->n & 7));
    else b->d[b->n >> 3] &= (u8)~(1 << (b->n & 7));
    b->n++;
}

/* ---- Bits.js ---------------------------------------------------------------- */
void ec_bw_init(ec_bw *w) { w->acc = 0; w->bits = 0; }
void ec_bw_write(ec_bw *w, u32 value, int count, sm_bq *out)
{
    w->acc |= (value & (((u32)1 << count) - 1)) << w->bits;
    w->bits += count;
    while (w->bits >= 8) { sm_bq_push(out, (u8)(w->acc & 0xff)); w->acc >>= 8; w->bits -= 8; }
}
void ec_bw_align(ec_bw *w, sm_bq *out)
{
    if (w->bits > 0) { sm_bq_push(out, (u8)(w->acc & 0xff)); w->acc = 0; w->bits = 0; }
}

void ec_br_init(ec_br *r) { sm_bq_init(&r->q); r->head = 0; r->acc = 0; r->bits = 0; }
void ec_br_free(ec_br *r) { sm_bq_free(&r->q); }
void ec_br_push(ec_br *r, int octet)
{
    if (r->head > 1024 && r->head * 2 > r->q.len) { sm_bq_drop(&r->q, r->head); r->head = 0; }
    sm_bq_push(&r->q, (u8)octet);
}
i32 ec_br_read(ec_br *r, int count)
{
    i32 v;
    while (r->bits < count && r->head < r->q.len) {
        r->acc |= (u32)sm_bq_at(&r->q, r->head) << r->bits;
        r->head++;
        r->bits += 8;
    }
    if (r->bits < count) return -1;
    v = (i32)(r->acc & (((u32)1 << count) - 1));
    r->acc >>= count; r->bits -= count;
    return v;
}
i32 ec_br_available(const ec_br *r) { return r->bits + (r->q.len - r->head) * 8; }
void ec_br_align(ec_br *r) { int drop = r->bits % 8; r->acc >>= drop; r->bits -= drop; }
void ec_br_assign(ec_br *r, const ec_br *p) { r->head = p->head; r->acc = p->acc; r->bits = p->bits; }

/* ---- Frame.js --------------------------------------------------------------- */
#define U_SABME 0x6f
#define U_DM    0x0f
#define U_UI    0x03
#define U_DISC  0x43
#define U_UA    0x63
#define U_FRMR  0x87
#define U_XID   0xaf
#define U_TEST  0xe3
#define U_PF    0x10
#define S_RR    0x01
#define S_RNR   0x05
#define S_REJ   0x09
#define S_SREJ  0x0d

i32 ec_encode_frame(const ec_frame *f, int dlci, int sender, int kind, u8 *out)
{
    int addressed = kind == EC_COMMAND ? !sender : sender;   /* a command names the peer */
    i32 n = 0, i;
    int sfn = -1, ufn = -1, info = 0;
    out[n++] = (u8)(((dlci << 2) | ((addressed == EC_ANSWERER ? 1 : 0) << 1) | 1) & 0xff);
    switch (f->type) {
    case FT_I:
        out[n++] = (u8)((f->ns << 1) & 0xff);
        out[n++] = (u8)(((f->nr << 1) | (f->pf ? 1 : 0)) & 0xff);
        info = 1;
        break;
    case FT_RR: sfn = S_RR; break;
    case FT_RNR: sfn = S_RNR; break;
    case FT_REJ: sfn = S_REJ; break;
    case FT_SREJ: sfn = S_SREJ; break;
    case FT_SABME: ufn = U_SABME; break;
    case FT_DISC: ufn = U_DISC; break;
    case FT_UA: ufn = U_UA; break;
    case FT_DM: ufn = U_DM; break;
    case FT_FRMR: ufn = U_FRMR; info = 1; break;
    case FT_UI: ufn = U_UI; info = 1; break;
    case FT_XID: ufn = U_XID; info = 1; break;
    case FT_TEST: ufn = U_TEST; info = 1; break;
    default: return n;
    }
    if (sfn >= 0) {
        out[n++] = (u8)sfn;
        out[n++] = (u8)(((f->nr << 1) | (f->type != FT_SREJ && f->pf ? 1 : 0)) & 0xff);   /* Table 8: SREJ's P/F is 0 */
    } else if (ufn >= 0) out[n++] = (u8)(f->pf ? ufn | U_PF : ufn);
    if (info) for (i = 0; i < f->ninfo; i++) out[n++] = f->info[i];
    return n;
}

int ec_decode_frame(const u8 *body, i32 n, int receiver, ec_frame *f, int *kind)
{
    int control, c, addressed;
    if (n < 2) return -1;
    if ((body[0] & 1) == 0) return -1;            /* an extended address */
    addressed = (body[0] & 2) ? EC_ANSWERER : EC_ORIGINATOR;
    *kind = addressed == receiver ? EC_COMMAND : EC_RESPONSE;
    control = body[1];
    memset(f, 0, sizeof *f);
    if ((control & 1) == 0) {
        if (n < 3) return -1;
        f->type = FT_I; f->ns = control >> 1; f->nr = body[2] >> 1; f->pf = body[2] & 1;
        f->info = body + 3; f->ninfo = n - 3;
        return 0;
    }
    if ((control & 3) == 1) {
        if (n < 3) return -1;
        if (n > 3) return -1;                    /* S frames carry none */
        f->nr = body[2] >> 1; f->pf = body[2] & 1;
        switch (control) {
        case S_RR: f->type = FT_RR; break;
        case S_RNR: f->type = FT_RNR; break;
        case S_REJ: f->type = FT_REJ; break;
        case S_SREJ: f->type = FT_SREJ; f->pf = 0; break;
        default: return -1;
        }
        return 0;
    }
    f->pf = !!(control & U_PF);
    f->info = body + 2; f->ninfo = n - 2;
    c = control & ~U_PF & 0xff;
    switch (c) {
    case U_SABME: case U_DISC: case U_UA: case U_DM:
        if (f->ninfo > 0) return -1;
        f->type = c == U_SABME ? FT_SABME : c == U_DISC ? FT_DISC : c == U_UA ? FT_UA : FT_DM;
        break;
    case U_FRMR: f->type = FT_FRMR; break;
    case U_UI: f->type = FT_UI; break;
    case U_XID: f->type = FT_XID; break;
    case U_TEST: f->type = FT_TEST; break;
    default: return -1;
    }
    return 0;
}

/* ---- Hdlc.js ---------------------------------------------------------------- */
#define FLAG 0x7e
#define CRC16_GOOD 0xf0b8u
#define CRC32_GOOD 0xdebb20e3UL

static u32 crc_run(const u8 *p, i32 n, int fcs)
{
    i32 k;
    int i;
    if (fcs == EC_FCS32) {
        u32 v = 0xffffffffUL;
        for (k = 0; k < n; k++) {
            v ^= p[k];
            for (i = 0; i < 8; i++) v = (v & 1) ? ((v >> 1) ^ 0xedb88320UL) : (v >> 1);
        }
        return v & 0xffffffffUL;
    } else {
        u32 v = 0xffff;
        for (k = 0; k < n; k++) {
            v ^= p[k];
            for (i = 0; i < 8; i++) v = (v & 1) ? ((v >> 1) ^ 0x8408) : (v >> 1);
        }
        return v;
    }
}

void ec_henc_init(ec_henc *e, int fcs) { sm_bq_init(&e->bits); e->fcs = fcs; }
void ec_henc_free(ec_henc *e) { sm_bq_free(&e->bits); }

static void raw_flag(ec_henc *e)
{
    int i;
    for (i = 0; i < 8; i++) sm_bq_push(&e->bits, (u8)((FLAG >> i) & 1));
}

static void stuff_octet(ec_henc *e, int byte, int *ones)
{
    int i;
    for (i = 0; i < 8; i++) {
        int bit = (byte >> i) & 1;               /* low-order bit first */
        sm_bq_push(&e->bits, (u8)bit);
        if (bit) { if (++*ones == 5) { sm_bq_push(&e->bits, 0); *ones = 0; } }   /* transparency */
        else *ones = 0;
    }
}

void ec_henc_frame_with(ec_henc *e, const u8 *p, i32 n, int fcs)
{
    i32 k;
    int ones = 0;
    u32 v = ~crc_run(p, n, fcs);
    raw_flag(e);
    for (k = 0; k < n; k++) stuff_octet(e, p[k], &ones);
    stuff_octet(e, (int)(v & 0xff), &ones);
    stuff_octet(e, (int)((v >> 8) & 0xff), &ones);
    if (fcs == EC_FCS32) {
        stuff_octet(e, (int)((v >> 16) & 0xff), &ones);
        stuff_octet(e, (int)((v >> 24) & 0xff), &ones);
    }
    raw_flag(e);
}

void ec_henc_idle(ec_henc *e, int n) { int k; for (k = 0; k < n; k++) raw_flag(e); }
int ec_henc_next_bit(ec_henc *e) { return sm_bq_shift(&e->bits); }

void ec_hdec_init(ec_hdec *d, int fcs)
{
    memset(d, 0, sizeof *d);
    d->fcs = fcs; d->matched = fcs;
}

void ec_hdec_set_fcs(ec_hdec *d, int fcs) { d->fcs = fcs; d->matched = fcs; d->either = 0; }

static void enter_frame(ec_hdec *d) { d->state = 1; d->nbits = 0; d->ones = 0; d->overlong = 0; }

/* 1 frame (body in d->frame), -1 damaged, 0 idle fill */
static int finish(ec_hdec *d, i32 nbits, int fcs, int overlong)
{
    i32 n = nbits / 8, w = fcs == EC_FCS32 ? 4 : 2;
    if (!nbits) return 0;                       /* back-to-back flags: idle fill */
    if (overlong) return -1;
    if (nbits % 8) return -1;
    if (n < 2 + w) return -1;
    if (crc_run(d->bits, n, fcs) != (fcs == EC_FCS32 ? CRC32_GOOD : CRC16_GOOD)) return -2;
    memcpy(d->frame, d->bits, (size_t)(n - w));
    d->nframe = n - w;
    return 1;
}

int ec_hdec_feed(ec_hdec *d, int bit)
{
    bit = bit ? 1 : 0;
    switch (d->state) {
    case 0:
        d->history = (d->history >> 1) | (bit ? 0x80 : 0);
        if (d->history == FLAG) enter_frame(d);
        return 0;
    case 1:
        if (d->ones == 5) {
            d->ones = 0;
            if (!bit) return 0;                 /* a stuffed zero */
            d->state = 2;                       /* a sixth one: flag or abort */
            return 0;
        }
        if (bit) d->ones++; else d->ones = 0;
        if (d->nbits >= (i32)EC_MAX_OCTETS * 8) d->overlong = 1;
        else {
            if (bit) d->bits[d->nbits >> 3] |= (u8)(1 << (d->nbits & 7));
            else d->bits[d->nbits >> 3] &= (u8)~(1 << (d->nbits & 7));
            d->nbits++;
        }
        return 0;
    default: {
        i32 keep, len = d->nbits;
        int overlong, r;
        if (bit) {
            d->state = 0; d->history = 0; d->nbits = 0; d->ones = 0; d->overlong = 0;
            return len > 5 ? -1 : 0;            /* aborted */
        }
        keep = SM_MAX(0, len - 6);
        overlong = d->overlong;
        /* a closing flag may open the next frame; the bits stay readable until
           the next one is fed */
        enter_frame(d);
        r = finish(d, keep, d->fcs, overlong);
        d->matched = d->fcs;
        if (d->either && r == -2) {
            int other = d->fcs == EC_FCS16 ? EC_FCS32 : EC_FCS16;
            if (finish(d, keep, other, overlong) == 1) { d->matched = other; return 1; }
        }
        return r < 0 ? -1 : r;
    }
    }
}

/* ---- Detect.js -------------------------------------------------------------- */
#define ODP_EVEN 0x11
#define ODP_ODD  0x91
#define ADP_E    0x45
#define ADP_C    0x43
#define ADP_NULL 0x00
#define ADP_M    0x4d
#define ADP_P    0x50
#define FILL_ONES 12
#define FILL_MIN 8
#define FILL_MAX 16
#define TEXT_RUN 16
#define UNFILLED_PAIRS 4
#define HEARD_LIMIT 65536L
#define ADP_REPEATS 10
#define FLAG_RUN 3

static ec_answer answer_from(int c)
{
    ec_answer a;
    a.ch = c;
    a.kind = c == ADP_C ? ANS_EC : c == ADP_NULL ? ANS_NONE : (c == ADP_M || c == ADP_P) ? ANS_EXTENDED : ANS_RESERVED;
    return a;
}

int ec_answer_error_controlled(const ec_answer *a) { return a->kind == ANS_EC || a->kind == ANS_EXTENDED; }

static void scanner_init(ec_scanner *s) { s->collecting = 0; s->value = 0; s->count = 0; s->idle = EC_INF; }

/* 0 nothing, 1 a character (value, gap), -1 a framing error */
static int scan(ec_scanner *s, int bit, int *value, i32 *gap)
{
    if (!s->collecting) {
        if (bit) { if (s->idle < EC_INF) s->idle++; }
        else { s->collecting = 1; s->value = 0; s->count = 0; }   /* a space on idle is a start bit */
        return 0;
    }
    if (s->count < 8) { s->value |= (bit ? 1 : 0) << s->count; s->count++; return 0; }   /* low-order first */
    s->collecting = 0;
    *gap = s->idle; s->idle = 0;
    *value = s->value;
    return bit ? 1 : -1;
}

#define FILL(g) ((g) >= FILL_MIN && (g) <= FILL_MAX)
static int texty(int c) { return (c >= 0x20 && c <= 0x7e) || c == 0x0d || c == 0x0a || c == 0x09; }

static void push_character(sm_bq *bits, int value)
{
    int i;
    sm_bq_push(bits, 0);
    for (i = 0; i < 8; i++) sm_bq_push(bits, (u8)((value >> i) & 1));
    sm_bq_push(bits, 1);
    for (i = 0; i < FILL_ONES; i++) sm_bq_push(bits, 1);
}

/* Two adjacent patterns as Table 3 draws them, fill and all. */
static int filled_answer(const int *v, const i32 *g, int n, ec_answer *out)
{
    const int *a;
    const i32 *ga;
    if (n < 4) return 0;
    a = v + n - 4; ga = g + n - 4;
    if (FILL(ga[1]) && FILL(ga[2]) && FILL(ga[3]) && a[0] == ADP_E && a[2] == ADP_E && a[1] == a[3]) {
        *out = answer_from(a[1]);
        return 1;
    }
    return 0;
}

/* The same pattern back to back, as a real modem sends it; only the four meant answers. */
static int unfilled_answer(const int *v, const i32 *g, int n, ec_answer *out)
{
    const int *run;
    const i32 *gr;
    int kind, i, repeated = 1, b2b = 1;
    if (n < 2 * UNFILLED_PAIRS) return 0;
    run = v + n - 2 * UNFILLED_PAIRS; gr = g + n - 2 * UNFILLED_PAIRS;
    kind = run[1];
    if (!(kind == ADP_C || kind == ADP_NULL || kind == ADP_M || kind == ADP_P)) return 0;
    for (i = 0; i < 2 * UNFILLED_PAIRS; i += 2) if (run[i] != ADP_E || run[i + 1] != kind) repeated = 0;
    for (i = 1; i < 2 * UNFILLED_PAIRS; i++) if (gr[i] >= FILL_MIN) b2b = 0;
    if (repeated && b2b) { *out = answer_from(kind); return 1; }
    return 0;
}

static void queue_odp(ec_dorig *o) { push_character(&o->out, ODP_EVEN); push_character(&o->out, ODP_ODD); }

void ec_dorig_init(ec_dorig *o, double t400)
{
    memset(o, 0, sizeof *o);
    sm_bq_init(&o->out); scanner_init(&o->sc); ec_bits_init(&o->heard);
    o->t400 = t400;
    o->outcome = OUT_PENDING;
    queue_odp(o);
}

void ec_dorig_free(ec_dorig *o) { sm_bq_free(&o->out); ec_bits_free(&o->heard); }

/* The ODP repeats until detection ends, then mark. */
int ec_dorig_transmit(ec_dorig *o)
{
    if (o->outcome != OUT_PENDING) return 1;
    if (!o->out.len) queue_odp(o);
    return o->out.len ? sm_bq_shift(&o->out) : 1;
}

int ec_dorig_receive(ec_dorig *o, int bit)
{
    int r, value = 0;
    i32 gap = 0;
    if (o->outcome != OUT_PENDING) return o->outcome;
    if (o->heard.n < HEARD_LIMIT) ec_bits_push(&o->heard, bit ? 1 : 0);
    r = scan(&o->sc, bit, &value, &gap);
    if (r == 1) {
        ec_answer a;
        o->text = texty(value) && gap < FILL_MIN ? o->text + 1 : 0;
        if (o->text >= TEXT_RUN) { o->outcome = OUT_TEXT; return o->outcome; }
        if (o->nseen == 2 * UNFILLED_PAIRS) {
            memmove(o->seen_v, o->seen_v + 1, sizeof(int) * 7);
            memmove(o->seen_g, o->seen_g + 1, sizeof(i32) * 7);
            o->nseen--;
        }
        o->seen_v[o->nseen] = value; o->seen_g[o->nseen] = gap; o->nseen++;
        /* adjacent ADPs saying the same thing; an extended one is listened past (Appendix VI.1) */
        if (filled_answer(o->seen_v, o->seen_g, o->nseen, &a) || unfilled_answer(o->seen_v, o->seen_g, o->nseen, &a)) {
            o->nadps++; o->last_adp = a;
            o->text = 0;           /* a pattern is not text, however printable */
            if (a.kind != ANS_EXTENDED) { o->outcome = OUT_ANSWERED; o->answer = a; }
        }
    } else if (r < 0) o->text = 0;
    return o->outcome;
}

/* 9.1.1. A V.42-saying pattern heard before an EC lost to the line is not nothing. */
int ec_dorig_tick(ec_dorig *o, double dt)
{
    if (o->outcome != OUT_PENDING) return o->outcome;
    o->elapsed += dt;
    if (o->elapsed >= o->t400) {
        if (o->nadps && ec_answer_error_controlled(&o->last_adp)) { o->outcome = OUT_ANSWERED; o->answer = o->last_adp; }
        else o->outcome = OUT_TIMED_OUT;
    }
    return o->outcome;
}

void ec_dans_init(ec_dans *a, double t400, int declining)
{
    memset(a, 0, sizeof *a);
    sm_bq_init(&a->out); scanner_init(&a->sc); ec_bits_init(&a->heard);
    a->last_parity = -1;
    a->t400 = t400;
    a->outcome = OUT_PENDING;
    a->answer = answer_from(declining ? ADP_NULL : ADP_C);
    a->since_flag = EC_INF;
    a->wide = 0;                 /* prompt(): the two directions reach data mode together */
}

void ec_dans_free(ec_dans *a) { sm_bq_free(&a->out); ec_bits_free(&a->heard); }

/* Ten repetitions is the floor; past it, until the flags come (Appendix III.1). */
static int said_enough(const ec_dans *a)
{
    return a->outcome == OUT_PROTOCOL_STARTED || a->outcome == OUT_TIMED_OUT || a->expired
        || (a->repeats >= ADP_REPEATS && a->flags);
}

static void queue_adp(ec_dans *a)
{
    int second = a->answer.kind == ANS_EC ? ADP_C : a->answer.kind == ANS_NONE ? ADP_NULL : a->answer.ch;
    push_character(&a->out, ADP_E); push_character(&a->out, second);
    a->repeats++;
}

int ec_dans_transmit(ec_dans *a)
{
    if (!a->out.len && a->outcome == OUT_ORIG_DETECTED && !said_enough(a)) queue_adp(a);
    return a->out.len ? sm_bq_shift(&a->out) : 1;
}

int ec_dans_receive(ec_dans *a, int bit)
{
    int r, c = 0;
    i32 gap = 0;
    bit = bit ? 1 : 0;
    a->history = ((a->history << 1) | bit) & 0xff;
    if (a->since_flag < EC_INF) a->since_flag++;
    if (a->history == FLAG) {
        a->flag_run = a->since_flag == 8 ? a->flag_run + 1 : 1;   /* eight apart a run, nine a coincidence */
        a->since_flag = 0;
        if (a->flag_run >= FLAG_RUN) {
            a->flags = 1;
            if (a->outcome == OUT_PENDING) { a->outcome = OUT_PROTOCOL_STARTED; return a->outcome; }
        }
    }
    if (a->outcome != OUT_PENDING) return a->outcome;
    if (a->heard.n < HEARD_LIMIT) ec_bits_push(&a->heard, bit);
    r = scan(&a->sc, bit, &c, &gap);
    if (!r) return a->outcome;
    if (r < 0) { a->text = 0; return a->outcome; }
    a->text = texty(c) && gap < FILL_MIN ? a->text + 1 : 0;
    if (a->text >= TEXT_RUN) { a->outcome = OUT_TEXT; return a->outcome; }
    if (c == ODP_EVEN || c == ODP_ODD) {
        a->dc1_run = a->last_parity == c ? 1 : a->dc1_run + 1;
        a->last_parity = c;
        if (a->dc1_run >= 4) {
            a->detecting = 1;
            a->outcome = OUT_ORIG_DETECTED;
            a->elapsed = 0;          /* the bound is on the repeating, not what was left */
            queue_adp(a);
        }
    } else { a->dc1_run = 0; a->last_parity = -1; }
    return a->outcome;
}

/* 7.2.1.3 gives no deadline for the ODP; a silent line is given up on at one
 * T400 here (prompt()), and a refusal being given waits only one. */
int ec_dans_tick(ec_dans *a, double dt)
{
    double patience;
    a->elapsed += dt;
    if (a->outcome != OUT_PENDING && a->outcome != OUT_ORIG_DETECTED) return a->outcome;
    patience = a->answer.kind == ANS_NONE && (a->detecting || a->flags) ? a->t400 : a->wide ? a->t400 * 10 : a->t400;
    if (a->elapsed >= patience) {
        if (a->outcome == OUT_ORIG_DETECTED) a->expired = 1;
        else a->outcome = OUT_TIMED_OUT;
    }
    return a->outcome;
}

int ec_dans_finished_sending(ec_dans *a)
{
    return a->outcome != OUT_PENDING && !a->out.len && said_enough(a);
}
