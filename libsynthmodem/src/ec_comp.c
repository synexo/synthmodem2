/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2026 Joseph Quinn
 *
 * C port of SynthLink's ec/V42bisDictionary.js, V42bis.js, V44.js,
 * V44Encoder.js and V44Decoder.js, ported from BinModem
 * <https://github.com/CasualArclamp/BinModem> crates/ec (v42bis, v44) at commit
 * 623f935e28fe6de3a8a4f41492feb46e1bb86c3a of <https://github.com/synexo/BinModem>.
 * Copyright the BinModem authors; GPL-3.0-or-later. See NOTICE.
 */
#include "ec_int.h"

/* ============================ V.42bis ===================================== */
#define B_N3 8
#define B_N4 256
#define B_N6 3
#define B_N5 (B_N4 + B_N6)
#define B_ETM 0
#define B_FLUSH 1
#define B_STEPUP 2
#define B_ECM 0
#define B_EID 1
#define B_RESET 2
#define B_TEST_WINDOW 256
#define B_COMPRESS_AT_PERCENT 90
#define ROOT(c) (B_N6 + (c))

const char *v42b_params_validate(const v42b_params *p)
{
    if (p->n2 < V42B_DEFAULT_N2) return "N2 below the minimum of 512";
    if (p->n7 < 6 || p->n7 > 250) return "N7 outside the permitted range of 6 to 250";
    return 0;
}

static int b_max_code_bits(const v42b_params *p) { int b = B_N3 + 1; while (((i32)1 << b) < p->n2) b++; return b; }

static int hkey(int parent, int ch, int mask) { return (int)(((unsigned)parent * 31u + (unsigned)ch) & (unsigned)mask); }

static void dict_reset(v42b_dict *d)
{
    i32 n = d->p.n2, c;
    for (c = 0; c < n; c++) { d->parent[c] = -1; d->hnext[c] = -1; }
    memset(d->ch, 0, (size_t)n); memset(d->children, 0, sizeof(u16) * (size_t)n);
    memset(d->depth, 0, (size_t)n); memset(d->used, 0, (size_t)n);
    for (c = 0; c <= d->nbmask; c++) d->bucket[c] = -1;
    for (c = 0; c < B_N4; c++) {
        i32 code = ROOT(c);
        d->ch[code] = (u8)c; d->depth[code] = 1; d->used[code] = 1;
    }
    d->c1 = B_N5;
}

static void dict_init(v42b_dict *d, const v42b_params *p)
{
    i32 n = p->n2;
    int nb = 1;
    d->p = *p;
    while (nb < n) nb <<= 1;
    d->nbmask = nb - 1;
    d->parent = SM_NEWN(short, n); d->ch = SM_NEWN(u8, n); d->children = SM_NEWN(u16, n);
    d->depth = SM_NEWN(u8, n); d->used = SM_NEWN(u8, n); d->hnext = SM_NEWN(short, n);
    d->bucket = SM_NEWN(short, nb);
    dict_reset(d);
}

static void dict_free(v42b_dict *d)
{
    SM_FREE(d->parent); SM_FREE(d->ch); SM_FREE(d->children); SM_FREE(d->depth);
    SM_FREE(d->used); SM_FREE(d->hnext); SM_FREE(d->bucket);
}

static i32 find_child(const v42b_dict *d, i32 parent, int ch)
{
    int c = d->bucket[hkey((int)parent, ch, d->nbmask)];
    while (c >= 0) {
        if (d->parent[c] == parent && d->ch[c] == ch) return c;
        c = d->hnext[c];
    }
    return -1;
}

static int dict_depth(const v42b_dict *d, i32 code) { return code >= 0 && code < d->p.n2 ? d->depth[code] : 0; }

static void evict(v42b_dict *d, i32 code)
{
    i32 p;
    if (!d->used[code]) return;
    p = d->parent[code];
    if (p >= 0) {
        short *link = &d->bucket[hkey((int)p, d->ch[code], d->nbmask)];
        while (*link >= 0 && *link != code) link = &d->hnext[*link];
        if (*link == code) *link = d->hnext[code];
        if (d->children[p] > 0) d->children[p]--;
    }
    d->parent[code] = -1; d->ch[code] = 0; d->children[code] = 0; d->depth[code] = 0; d->used[code] = 0;
    d->hnext[code] = -1;
}

/* 6.4: recovery runs after every creation; only leaves are recovered (6.5). */
static void recover(v42b_dict *d)
{
    i32 span = d->p.n2 - B_N5, k;
    for (k = 0; k < span; k++) {
        d->c1++;
        if (d->c1 > d->p.n2 - 1) d->c1 = B_N5;
        if (d->used[d->c1] && d->children[d->c1] > 0) continue;
        if (d->used[d->c1]) evict(d, d->c1);
        return;
    }
}

static i32 dict_add(v42b_dict *d, i32 parent, int ch)
{
    i32 code;
    int h;
    if (dict_depth(d, parent) + 1 > d->p.n7) return -1;
    if (find_child(d, parent, ch) >= 0) return -1;
    code = d->c1;
    evict(d, code);                    /* the slot may hold an entry recovered earlier */
    d->parent[code] = (short)parent; d->ch[code] = (u8)ch; d->children[code] = 0;
    d->depth[code] = (u8)(dict_depth(d, parent) + 1); d->used[code] = 1;
    h = hkey((int)parent, ch, d->nbmask);
    d->hnext[code] = d->bucket[h]; d->bucket[h] = (short)code;
    d->children[parent]++;
    recover(d);
    return code;
}

static int dict_string(const v42b_dict *d, i32 code, u8 *out)
{
    int n = 0, i;
    i32 c = code;
    u8 t;
    while (c >= 0 && c < d->p.n2 && d->used[c] && n < 256) { out[n++] = d->ch[c]; c = d->parent[c]; }
    for (i = 0; i < n / 2; i++) { t = out[i]; out[i] = out[n - 1 - i]; out[n - 1 - i] = t; }
    return n;
}

static void common_init(v42b_common *c, const v42b_params *p)
{
    dict_init(&c->dict, p);
    c->max_bits = b_max_code_bits(p);
    c->compressed = 0; c->c2 = 9; c->c3 = B_N4 * 2; c->escape = 0;
}

static void common_reset(v42b_common *c)
{
    dict_reset(&c->dict);
    c->compressed = 0; c->c2 = 9; c->c3 = B_N4 * 2; c->escape = 0;
}

void v42b_enc_init(v42b_enc *e, const v42b_params *p)
{
    memset(e, 0, sizeof *e);
    common_init(&e->in, p);
    ec_bw_init(&e->w);
    e->matched = e->owed = e->last_added = -1;
}

void v42b_enc_free(v42b_enc *e) { dict_free(&e->in.dict); }

static void b_write(v42b_enc *e, i32 code, sm_bq *out) { ec_bw_write(&e->w, (u32)code, e->in.c2, out); e->bits_out += e->in.c2; }

static void b_emit(v42b_enc *e, i32 code, sm_bq *out)
{
    while (code >= e->in.c3 && e->in.c2 < e->in.max_bits) { b_write(e, B_STEPUP, out); e->in.c2++; e->in.c3 *= 2; }
    b_write(e, code, out);
}

static void enter_transparent(v42b_enc *e, sm_bq *out)
{
    i32 accumulated = e->matched;
    e->matched = -1;
    if (accumulated >= 0 && e->in.compressed) b_emit(e, accumulated, out);
    b_write(e, B_ETM, out);
    ec_bw_align(&e->w, out);
    e->in.compressed = 0;
    if (accumulated >= 0) e->owed = accumulated;
    e->last_added = -1;
}

static void consider_mode(v42b_enc *e, sm_bq *out)
{
    i32 transparent_bits;
    if (e->chars_in < B_TEST_WINDOW) return;
    transparent_bits = e->chars_in * 8;
    if (!e->in.compressed) {
        if (e->codewords_out * e->in.c2 * 100 < transparent_bits * B_COMPRESS_AT_PERCENT) {
            sm_bq_push(out, (u8)e->in.escape); sm_bq_push(out, B_ECM);
            e->in.compressed = 1;
            e->owed = e->matched; e->matched = -1; e->last_added = -1;
        }
    } else if (e->bits_out >= transparent_bits) enter_transparent(e, out);
    e->chars_in = 0; e->codewords_out = 0; e->bits_out = 0;
}

static void b_feed(v42b_enc *e, int c, sm_bq *out)
{
    int is_escape = c == e->in.escape;
    i32 current, next;
    e->chars_in++;
    if (!e->in.compressed) { sm_bq_push(out, (u8)c); if (is_escape) sm_bq_push(out, B_EID); }
    if (is_escape) e->in.escape = (e->in.escape + 51) & 0xff;
    current = e->matched;
    if (current < 0) {
        if (e->owed >= 0) { e->last_added = dict_add(&e->in.dict, e->owed, c); e->owed = -1; }
        e->matched = ROOT(c);
        return;
    }
    next = find_child(&e->in.dict, current, c);
    if (next >= 0 && next != e->last_added) { e->matched = next; return; }
    if (e->in.compressed) b_emit(e, current, out);
    e->codewords_out++;
    e->last_added = dict_add(&e->in.dict, current, c);
    e->matched = ROOT(c);
    consider_mode(e, out);
}

void v42b_enc_encode(v42b_enc *e, const u8 *in, i32 n, sm_bq *out)
{
    i32 i;
    for (i = 0; i < n; i++) b_feed(e, in[i], out);
}

void v42b_enc_flush(v42b_enc *e, sm_bq *out)
{
    i32 current;
    if (!e->in.compressed) return;          /* transparent has sent every character */
    current = e->matched;
    if (current >= 0) { e->matched = -1; b_emit(e, current, out); e->owed = current; }
    if (e->w.bits > 0) { b_write(e, B_FLUSH, out); ec_bw_align(&e->w, out); }
}

void v42b_dec_init(v42b_dec *d, const v42b_params *p)
{
    memset(d, 0, sizeof *d);
    common_init(&d->in, p);
    ec_br_init(&d->r);
    d->previous = d->last_added = d->matched = d->owed = -1;
}

void v42b_dec_free(v42b_dec *d) { dict_free(&d->in.dict); ec_br_free(&d->r); }

static void match_step(v42b_dec *d, int c)
{
    i32 current = d->matched, next;
    if (current < 0) {
        if (d->owed >= 0) { d->last_added = dict_add(&d->in.dict, d->owed, c); d->owed = -1; }
        d->matched = ROOT(c);
        return;
    }
    next = find_child(&d->in.dict, current, c);
    if (next >= 0 && next != d->last_added) { d->matched = next; return; }
    d->last_added = dict_add(&d->in.dict, current, c);
    d->matched = ROOT(c);
}

static int transparent_octet(v42b_dec *d, int byte, sm_bq *out)
{
    if (d->awaiting) {
        d->awaiting = 0;
        switch (byte) {
        case B_ECM:
            d->in.compressed = 1;
            d->owed = -1;
            d->previous = d->matched; d->last_added = -1; d->matched = -1;
            break;
        case B_EID: {                              /* the escape was literal data (9.2) */
            int literal = d->in.escape;
            sm_bq_push(out, (u8)literal);
            match_step(d, literal);
            d->in.escape = (d->in.escape + 51) & 0xff;
            break;
        }
        case B_RESET:
            common_reset(&d->in);
            d->previous = d->last_added = d->matched = d->owed = -1;
            break;
        default: return -1;                        /* a reserved command */
        }
        return 0;
    }
    if (byte == d->in.escape) { d->awaiting = 1; return 0; }
    sm_bq_push(out, (u8)byte);
    match_step(d, byte);
    return 0;
}

static int decode_string(v42b_dec *d, i32 code, sm_bq *out)
{
    u8 s[256];
    int n, i;
    if (!(code >= 0 && code < d->in.dict.p.n2 && d->in.dict.used[code])) return -1;
    n = dict_string(&d->in.dict, code, s);
    for (i = 0; i < n; i++) if (s[i] == d->in.escape) d->in.escape = (d->in.escape + 51) & 0xff;
    sm_bq_pushn(out, s, n);
    if (d->previous >= 0 && n) d->last_added = dict_add(&d->in.dict, d->previous, s[0]);
    d->previous = code;
    return 0;
}

static int drain_codewords(v42b_dec *d, sm_bq *out)
{
    while (d->in.compressed && ec_br_available(&d->r) >= d->in.c2) {
        i32 code = ec_br_read(&d->r, d->in.c2);
        if (code < 0) break;
        if (code == B_STEPUP) {
            if (d->in.c2 + 1 > d->in.max_bits) return -1;
            d->in.c2++; d->in.c3 *= 2;
        } else if (code == B_ETM) {
            ec_br_align(&d->r);
            d->in.compressed = 0;
            d->owed = d->previous; d->previous = -1; d->last_added = -1; d->matched = -1;
        } else if (code == B_FLUSH) ec_br_align(&d->r);
        else if (decode_string(d, code, out) < 0) return -1;
    }
    return 0;
}

int v42b_dec_decode(v42b_dec *d, const u8 *in, i32 n, sm_bq *out)
{
    i32 i;
    for (i = 0; i < n; i++) {
        if (!d->in.compressed) { if (transparent_octet(d, in[i], out) < 0) return -1; }
        else { ec_br_push(&d->r, in[i]); if (drain_codewords(d, out) < 0) return -1; }
    }
    return 0;
}

/* ============================ V.44 ======================================== */
#define V_N5 4
#define C_ETM 0
#define C_FLUSH 1
#define C_STEPUP 2
#define C_REINIT 3
#define K_ECM 0
#define K_EID 1
#define V_TEST_WINDOW 512
#define V_GIVE_UP_PERCENT 100
#define OWED_NOTHING 0
#define OWED_ROOT 1
#define OWED_UNDER 2
#define HIST_LIMIT 60000L      /* a far end that never reinitialises is broken */

void v44_params_of(v44_params *p, i32 n2, i32 n7)
{
    p->n2 = n2; p->n7 = n7;
    p->n8 = SM_MIN(0xffffL, n2 * 3);           /* Table 10: three times N2 */
}

int v44_params_valid(const v44_params *p) { return p->n2 >= 256 && p->n7 >= 32 && p->n8 >= 512; }

void v44_params_resolve(v44_params *o, const v44_params *a, const v44_params *b)
{
    o->n2 = SM_MIN(a->n2, b->n2); o->n7 = SM_MIN(a->n7, b->n7); o->n8 = SM_MIN(a->n8, b->n8);
}

static int v_max_code_bits(const v44_params *p) { int b = 6; while (((i32)1 << b) < p->n2) b++; return b; }

static int tail_bits(i32 n7) { return n7 <= 46 ? 5 : n7 <= 78 ? 6 : n7 <= 142 ? 7 : 8; }

static void write_length(i32 length, i32 n7, ec_bw *w, sm_bq *out)
{
    if (length == 1) ec_bw_write(w, 1, 1, out);
    else if (length <= 4) { ec_bw_write(w, 0, 1, out); ec_bw_write(w, (u32)(length - 1), 2, out); }
    else if (length <= 12) {
        ec_bw_write(w, 0, 1, out); ec_bw_write(w, 0, 2, out); ec_bw_write(w, 0, 1, out);
        ec_bw_write(w, (u32)(length - 5), 3, out);
    } else {
        ec_bw_write(w, 0, 1, out); ec_bw_write(w, 0, 2, out); ec_bw_write(w, 1, 1, out);
        ec_bw_write(w, (u32)(length - 13), tail_bits(n7), out);
    }
}

/* reads from a peek copy; -1 when the bits are not all here yet */
static i32 read_length(ec_br *peek, i32 n7)
{
    i32 first, two, which, value;
    first = ec_br_read(peek, 1);
    if (first < 0) return -1;
    if (first == 1) return 1;
    two = ec_br_read(peek, 2);
    if (two < 0) return -1;
    if (two != 0) return two + 1;
    which = ec_br_read(peek, 1);
    if (which < 0) return -1;
    value = ec_br_read(peek, which == 0 ? 3 : tail_bits(n7));
    if (value < 0) return -1;
    return value + (which == 0 ? 5 : 13);
}

/* ---- encoder ---- */
static void v_reinitialize(v44_enc *e)
{
    sm_bq_drop(&e->hist, e->at);
    e->at = 0;
    memset(e->root, 0xff, sizeof e->root);
    e->nnodes = 0;
    e->c2 = 6; e->c3 = 64; e->c5 = 7;
    e->after_codeword = 0;
    e->owed_kind = OWED_NOTHING;
}

void v44_enc_init(v44_enc *e, const v44_params *p)
{
    i32 n = p->n2;
    memset(e, 0, sizeof *e);
    e->p = *p; e->max_bits = v_max_code_bits(p);
    e->compressed = 1;
    sm_bq_init(&e->hist);
    e->n_at = SM_NEWN(i32, n); e->n_len = SM_NEWN(short, n); e->n_total = SM_NEWN(short, n);
    e->n_down = SM_NEWN(short, n); e->n_side = SM_NEWN(short, n);
    ec_bw_init(&e->w);
    e->escape = 0;
    v_reinitialize(e);
}

void v44_enc_free(v44_enc *e)
{
    sm_bq_free(&e->hist);
    SM_FREE(e->n_at); SM_FREE(e->n_len); SM_FREE(e->n_total); SM_FREE(e->n_down); SM_FREE(e->n_side);
}

#define H(i) sm_bq_at(&e->hist, (i))
#define C1(e) (V_N5 + (e)->nnodes)

static int room(const v44_enc *e) { return C1(e) < e->p.n2; }

static i32 new_node(v44_enc *e, i32 at, i32 len, i32 total)
{
    i32 i;
    if (!room(e) || total > e->p.n7) return -1;
    i = e->nnodes++;
    e->n_at[i] = at; e->n_len[i] = (short)len; e->n_total[i] = (short)total; e->n_down[i] = -1; e->n_side[i] = -1;
    return i;                       /* the index, the codeword less N5 */
}

static void link_side(v44_enc *e, i32 head, i32 node)
{
    i32 at = head;
    while (e->n_side[at] >= 0) at = e->n_side[at];
    e->n_side[at] = (short)node;
}

static void append_to_root(v44_enc *e, int first, i32 at)
{
    i32 node = new_node(e, at, 1, 2);
    if (node < 0) return;
    if (e->root[first] < 0) e->root[first] = (short)node; else link_side(e, e->root[first], node);
}

static void add_child(v44_enc *e, i32 parent, i32 at, i32 len)
{
    i32 node = new_node(e, at, len, e->n_total[parent] + len);
    if (node < 0) return;
    if (e->n_down[parent] < 0) e->n_down[parent] = (short)node; else link_side(e, e->n_down[parent], node);
}

static void v_write(v44_enc *e, u32 v, int bits, sm_bq *out) { ec_bw_write(&e->w, v, bits, out); e->bits_out += bits; }

static void put_control(v44_enc *e, int code, sm_bq *out)
{
    ec_bw_write(&e->w, 1, 1, out); ec_bw_write(&e->w, (u32)code, e->c2, out);
    e->after_codeword = 0;
}

static void put_ordinal(v44_enc *e, int value, sm_bq *out)
{
    if (value > 127 && e->c5 == 7) { put_control(e, C_STEPUP, out); e->c5 = 8; }
    v_write(e, 0, e->after_codeword ? 2 : 1, out);        /* "0", or "00" after a codeword */
    v_write(e, (u32)value, e->c5, out);
    e->after_codeword = 0;
}

static void put_codeword(v44_enc *e, i32 code, sm_bq *out)
{
    while (code >= e->c3 && e->c2 < e->max_bits) { put_control(e, C_STEPUP, out); e->c2++; e->c3 *= 2; }
    v_write(e, 1, 1, out);
    v_write(e, (u32)code, e->c2, out);
    e->after_codeword = 1;
}

static void put_extension(v44_enc *e, i32 len, sm_bq *out)
{
    v_write(e, 0, 1, out); v_write(e, 1, 1, out);
    write_length(len, e->p.n7, &e->w, out);            /* not counted, as BinModem's is not */
    e->after_codeword = 0;
}

static void v_enter_transparent(v44_enc *e, sm_bq *out)
{
    put_control(e, C_ETM, out); ec_bw_align(&e->w, out); e->compressed = 0;
}

static void v_enter_compressed(v44_enc *e, sm_bq *out)
{
    if (e->compressed) return;
    v_reinitialize(e);
    sm_bq_push(out, (u8)e->escape); sm_bq_push(out, K_ECM);
    e->compressed = 1;
}

static void v_consider_mode(v44_enc *e, sm_bq *out)
{
    i32 plain;
    if (e->chars_in < V_TEST_WINDOW) return;
    plain = e->chars_in * 8;
    if (e->compressed) { if ((double)e->bits_out * 100 >= (double)plain * V_GIVE_UP_PERCENT) v_enter_transparent(e, out); }
    else v_enter_compressed(e, out);      /* another go every window */
    e->chars_in = 0; e->bits_out = 0;
}

/* the longest match from the dictionary at e->at: node, and characters used */
static i32 find(v44_enc *e, i32 *used_out)
{
    i32 hl = e->hist.len, level, used = 1, last = -1;
    int first = H(e->at);
    level = e->root[first];
    if (level < 0) return -1;
    for (;;) {
        i32 best = -1, index;
        for (index = level; index >= 0; index = e->n_side[index]) {
            i32 same = 0, base = e->at + used, nat = e->n_at[index], nlen = e->n_len[index];
            while (same < nlen && base + same < hl && H(nat + same) == H(base + same)) same++;
            if (same == nlen && same > 0) { best = index; break; }
        }
        if (best < 0) break;
        used += e->n_len[best];
        last = best;
        if (e->n_down[best] >= 0 && e->at + used < hl) level = e->n_down[best]; else break;
    }
    *used_out = used;
    return last;
}

static void step(v44_enc *e, sm_bq *out)
{
    int first;
    i32 node, used = 0, rm, after, n, hl;
    if (e->at >= e->p.n8 || !room(e)) {
        if (e->compressed) put_control(e, C_REINIT, out);
        v_reinitialize(e);
    }
    hl = e->hist.len;
    if (e->at >= hl) return;
    first = H(e->at);
    node = find(e, &used);
    if (node < 0) {
        e->at++;
        put_ordinal(e, first, out);
        e->owed_kind = OWED_ROOT; e->owed_arg = first;
        return;
    }
    e->at += used;
    put_codeword(e, V_N5 + node, out);
    rm = SM_MAX(0, e->p.n7 - used);
    after = e->n_at[node] + e->n_len[node];
    n = 0;
    while (n < rm && e->at + n < hl && after + n < hl && H(after + n) == H(e->at + n)) n++;
    if (n > 0) {
        i32 at = e->at;                   /* 6.3.2: the copy just matched */
        e->at += n;
        put_extension(e, n, out);
        add_child(e, node, at, n);
    } else { e->owed_kind = OWED_UNDER; e->owed_arg = node; }
}

static void settle_owed(v44_enc *e)
{
    int kind = e->owed_kind;
    e->owed_kind = OWED_NOTHING;
    if (kind == OWED_ROOT) append_to_root(e, (int)e->owed_arg, e->at);
    else if (kind == OWED_UNDER) add_child(e, e->owed_arg, e->at, 1);
}

static void run(v44_enc *e, int all, sm_bq *out)
{
    for (;;) {
        if (!e->compressed) {
            while (e->at < e->hist.len) {
                int c = H(e->at); e->at++;
                sm_bq_push(out, (u8)c);
                if (c == e->escape) { sm_bq_push(out, K_EID); e->escape = (e->escape + 51) & 0xff; }
            }
            v_consider_mode(e, out);
            if (!e->compressed) return;
            continue;
        }
        if (e->hist.len - e->at == 0 || (!all && !(e->hist.len - e->at > e->p.n7))) return;
        settle_owed(e);
        step(e, out);
        v_consider_mode(e, out);
    }
}

void v44_enc_encode(v44_enc *e, const u8 *in, i32 n, sm_bq *out)
{
    sm_bq_pushn(&e->hist, in, n);
    e->chars_in += n;
    run(e, 0, out);
}

void v44_enc_flush(v44_enc *e, sm_bq *out)
{
    run(e, 1, out);
    if (e->compressed && e->w.bits > 0) { put_control(e, C_FLUSH, out); ec_bw_align(&e->w, out); }
}
#undef H

/* ---- decoder ---- */
enum { P_START, P_ORDINAL, P_CODEWORD, P_EXTENSION };
enum { T_CONTROL, T_CODEWORD, T_ORDINAL, T_EXTENSION };

static void d_reinitialize(v44_dec *d)
{
    sm_bq_clear(&d->hist); d->nstrings = 0;
    d->c2 = 6; d->c5 = 7;
    d->prev = P_START; d->after_codeword = 0; d->stepping_up = 0;
}

void v44_dec_init(v44_dec *d, const v44_params *p)
{
    memset(d, 0, sizeof *d);
    d->p = *p; d->max_bits = v_max_code_bits(p);
    d->compressed = 1;
    sm_bq_init(&d->hist);
    d->s_end = SM_NEWN(i32, p->n2); d->s_len = SM_NEWN(short, p->n2);
    ec_br_init(&d->r);
    d_reinitialize(d);
}

void v44_dec_free(v44_dec *d)
{
    sm_bq_free(&d->hist); SM_FREE(d->s_end); SM_FREE(d->s_len); ec_br_free(&d->r);
}

/* 1 a code (t, v), 0 not all here, -1 an error */
static int take_code(v44_dec *d, int *t, i32 *v)
{
    ec_br peek = d->r;
    i32 first = ec_br_read(&peek, 1), value;
    int ext = 0;
    if (first < 0) return 0;
    if (first == 1) {
        int c2 = d->c2;
        if (d->stepping_up) { if (c2 + 1 > d->max_bits) return -1; c2++; }
        value = ec_br_read(&peek, c2);
        if (value < 0) return 0;
        ec_br_assign(&d->r, &peek); d->c2 = c2; d->stepping_up = 0;
        *t = value < V_N5 ? T_CONTROL : T_CODEWORD; *v = value;
        return 1;
    }
    if (d->after_codeword) {
        i32 second = ec_br_read(&peek, 1);
        if (second < 0) return 0;
        ext = second == 1;
    }
    if (ext) {
        i32 len = read_length(&peek, d->p.n7);
        if (len < 0) return 0;
        ec_br_assign(&d->r, &peek);
        *t = T_EXTENSION; *v = len;
        return 1;
    }
    {
        int c5 = d->c5;
        if (d->stepping_up) { if (c5 + 1 > 8) return -1; c5 = 8; }
        value = ec_br_read(&peek, c5);
        if (value < 0) return 0;
        ec_br_assign(&d->r, &peek); d->c5 = c5; d->stepping_up = 0;
        *t = T_ORDINAL; *v = value;
        return 1;
    }
}

/* a codeword's string: start in the history, length; 0 if there is none */
static int dstring(const v44_dec *d, i32 code, i32 *start, i32 *len)
{
    i32 i = code - V_N5;
    if (code < V_N5 || i >= d->nstrings) return 0;
    *len = d->s_len[i];
    *start = d->s_end[i] - (*len - 1);
    return *start >= 0;
}

static void dpush(v44_dec *d, int c, sm_bq *out) { sm_bq_push(out, (u8)c); sm_bq_push(&d->hist, (u8)c); }

static void dcopy(v44_dec *d, i32 start, i32 len, sm_bq *out)
{
    i32 i;
    for (i = 0; i < len; i++) dpush(d, sm_bq_at(&d->hist, start + i), out);
}

static int longer(const v44_dec *d, i32 previous, i32 end, i32 more, i32 *mend, i32 *mlen)
{
    i32 i = previous - V_N5;
    if (previous < V_N5 || i >= d->nstrings) return 0;
    *mend = end; *mlen = d->s_len[i] + more;
    return 1;
}

static void dcreate(v44_dec *d, int t, i32 at, i32 produced)
{
    i32 mend = 0, mlen = 0;
    int made = 0;
    if (V_N5 + d->nstrings >= d->p.n2) return;      /* full; the far end will REINIT */
    if (t == T_ORDINAL && d->prev == P_ORDINAL) { mend = at; mlen = 2; made = 1; }
    else if (t == T_ORDINAL && d->prev == P_CODEWORD) made = longer(d, d->prev_v, at, 1, &mend, &mlen);
    else if (t == T_CODEWORD && d->prev == P_ORDINAL) { mend = at; mlen = 2; made = 1; }
    else if (t == T_CODEWORD && d->prev == P_CODEWORD) made = longer(d, d->prev_v, at, 1, &mend, &mlen);
    else if (t == T_EXTENSION && d->prev == P_CODEWORD) made = longer(d, d->prev_v, at + produced - 1, produced, &mend, &mlen);
    if (made && mlen <= d->p.n7) { d->s_end[d->nstrings] = mend; d->s_len[d->nstrings] = (short)mlen; d->nstrings++; }
}

static int ddata(v44_dec *d, int t, i32 v, sm_bq *out)
{
    i32 at = d->hist.len, produced, s0, s1;
    i32 c1 = V_N5 + d->nstrings;
    if (at > HIST_LIMIT) return -1;
    if (t == T_ORDINAL) { dpush(d, (int)v, out); produced = 1; }
    else if (t == T_CODEWORD && v < c1) {
        if (!dstring(d, v, &s0, &s1)) return -1;
        dcopy(d, s0, s1, out); produced = s1;
    } else if (t == T_CODEWORD && v == c1) {
        int first;
        if (d->prev == P_CODEWORD) { if (!dstring(d, d->prev_v, &s0, &s1)) return -1; }
        else if (d->prev == P_ORDINAL) { s0 = d->hist.len - 1; s1 = 1; }   /* "as if a string of length one" */
        else return -1;
        dcopy(d, s0, s1, out);
        first = sm_bq_at(&d->hist, s0);
        dpush(d, first, out);
        produced = s1 + 1;
    } else if (t == T_CODEWORD) return -1;
    else {
        i32 after;
        if (d->prev != P_CODEWORD) return -1;
        if (!dstring(d, d->prev_v, &s0, &s1)) return -1;
        after = s0 + s1;
        if (after >= d->hist.len) return -1;
        dcopy(d, after, v, out); produced = v;
    }
    dcreate(d, t, at, produced);
    d->prev = t == T_ORDINAL ? P_ORDINAL : t == T_CODEWORD ? P_CODEWORD : P_EXTENSION;
    d->prev_v = v;
    return 0;
}

static int ddrain(v44_dec *d, sm_bq *out)
{
    while (d->compressed) {
        int t = 0, r;
        i32 v = 0;
        r = take_code(d, &t, &v);
        if (r < 0) return -1;
        if (!r) break;
        if (t == T_CONTROL) {
            d->after_codeword = 0;
            if (v == C_ETM) { ec_br_align(&d->r); d->compressed = 0; d->awaiting = 0; }   /* 6.5.1 */
            else if (v == C_FLUSH) ec_br_align(&d->r);                                    /* 7.13 */
            else if (v == C_STEPUP) d->stepping_up = 1;
            else d_reinitialize(d);                                                       /* REINIT (7.12) */
            continue;
        }
        d->after_codeword = t == T_CODEWORD;
        if (ddata(d, t, v, out) < 0) return -1;
    }
    return 0;
}

int v44_dec_decode(v44_dec *d, const u8 *in, i32 n, sm_bq *out)
{
    i32 i;
    for (i = 0; i < n; i++) {
        int b = in[i];
        if (!d->compressed) {
            if (d->awaiting) {
                d->awaiting = 0;
                if (b == K_ECM) { d_reinitialize(d); d->compressed = 1; }    /* the ESCAPE carries on */
                else if (b == K_EID) { sm_bq_push(out, (u8)d->escape); d->escape = (d->escape + 51) & 0xff; }
                else return -1;
            } else if (b == d->escape) d->awaiting = 1;
            else sm_bq_push(out, (u8)b);
        } else {
            ec_br_push(&d->r, b);
            if (ddrain(d, out) < 0) return -1;
        }
    }
    return 0;
}
