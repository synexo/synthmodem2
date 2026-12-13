/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * Copyright (C) 2003-2009 Steve Underwood <steveu@coppice.org>   (original C)
 * Copyright (C) 2026 Joseph Quinn                                 (JavaScript port)
 *
 * The sequencer is derived from spandsp <https://github.com/freeswitch/spandsp>,
 * src/v8.c, which is licensed under the GNU Lesser General Public License
 * version 2.1.  Distributed here under the GNU General Public License version 3
 * or later, as permitted by LGPL-2.1 section 3.  The original work remains
 * LGPL-2.1 upstream.
 *
 * C port of vendor/src/dsp/V8.js (byte-level API) and V8Sequencer.js.
 */
#include <stdio.h>
#include "v8.h"

static const char *TAG = "V8Sequencer";

#define V8_BYTE_CI_SYNC   0x00
#define V8_BYTE_CMJM_SYNC 0xE0
#define V8_BYTE_LAPM      0x2A
#define CM_MAX_OCTETS     8

/* ---- builders ------------------------------------------------------------- */
i32 v8_build_cm(const v8_modes *m, u8 *out)
{
    i32 n = 0;
    int need1 = m->v32bis || m->v22bis || m->v17 || m->v29hd || m->v27ter;
    int need2 = m->v26ter || m->v26bis || m->v23 || m->v23hd || m->v21;
    u8 modn0 = 0x05;
    out[n++] = V8_BYTE_CMJM_SYNC;
    out[n++] = 0xC1;
    if (m->pcm) modn0 |= 0x20;
    if (m->v34) modn0 |= 0x40;
    if (m->v34hd) modn0 |= 0x80;
    out[n++] = modn0;
    if (need1 || need2) {
        u8 b = 0x10;
        if (m->v32bis) b |= 0x01;
        if (m->v22bis) b |= 0x02;
        if (m->v17) b |= 0x04;
        if (m->v29hd) b |= 0x40;
        if (m->v27ter) b |= 0x80;
        out[n++] = b;
    }
    if (need2) {
        u8 b = 0x10;
        if (m->v26ter) b |= 0x01;
        if (m->v26bis) b |= 0x02;
        if (m->v23) b |= 0x04;
        if (m->v23hd) b |= 0x40;
        if (m->v21) b |= 0x80;
        out[n++] = b;
    }
    if (m->lapm) out[n++] = V8_BYTE_LAPM;
    if (m->pcm_analogue || m->pcm_digital) {
        out[n++] = (u8)(0x0D | (m->pstn_digital ? 0x80 : 0));
        out[n++] = (u8)(0x07 | (m->pcm_analogue ? 0x20 : 0) | (m->pcm_digital ? 0x40 : 0));
    }
    return n;
}

/* ---- parser ------------------------------------------------------------------ */
static void modes_from_bytes(const u8 *o, int n, v8_modes *m)
{
    if (n == 0) return;
    if ((o[0] & 0x1F) == 0x05) {
        m->pcm = !!(o[0] & 0x20); m->v34 = !!(o[0] & 0x40); m->v34hd = !!(o[0] & 0x80);
    }
    if (n >= 2 && (o[1] & 0x38) == 0x10) {
        m->v32bis = !!(o[1] & 0x01); m->v22bis = !!(o[1] & 0x02); m->v17 = !!(o[1] & 0x04);
        m->v29hd = !!(o[1] & 0x40); m->v27ter = !!(o[1] & 0x80);
    }
    if (n >= 3 && (o[2] & 0x38) == 0x10) {
        m->v26ter = !!(o[2] & 0x01); m->v26bis = !!(o[2] & 0x02); m->v23 = !!(o[2] & 0x04);
        m->v23hd = !!(o[2] & 0x40); m->v21 = !!(o[2] & 0x80);
    }
}

/* decodeModes over the category octets after the modulation octets: only the
 * categories the caller copies (V.90 availability, PSTN access). */
static void cats_from_bytes(const u8 *o, int n, v8_modes *m)
{
    int i = 0;
    while (i < n) {
        int v = o[i];
        int b4 = (v >> 4) & 1, b5 = (v >> 5) & 1, b6 = (v >> 6) & 1, b7 = (v >> 7) & 1;
        if (b4 == 0) {
            int tag = v & 0x0F;
            if (tag == 0x5) {
                /* a modulation category among the later octets: skip its extensions */
                if (i + 1 < n && ((o[i + 1] >> 3) & 7) == 2) {
                    i++;
                    if (i + 1 < n && ((o[i + 1] >> 3) & 7) == 2) i++;
                }
            } else if (tag == 0xD) {
                m->call_cellular = b5; m->answer_cellular = b6; m->pstn_digital = b7;
            } else if (tag == 0x7) {
                m->pcm_analogue = b5; m->pcm_digital = b6; m->v91 = b7;
            }
        }
        i++;
    }
}

static int cm_ends(int v) { return v == V8_BYTE_CMJM_SYNC || v == 0x00 || (v & 0x1F) == 0x01; }

void v8_parse(v8_parser *st, const u8 *bytes, i32 n,
              void (*fn)(void *ctx, const v8_msg *m), void *ctx)
{
    sm_bq *b = &st->buf;
    sm_bq_pushn(b, bytes, n);
    while (b->len > 0) {
        int b0 = sm_bq_at(b, 0);
        if (b0 == V8_BYTE_CI_SYNC) {
            int b1;
            v8_msg m;
            if (b->len < 2) return;
            b1 = sm_bq_at(b, 1);
            memset(&m, 0, sizeof m);
            if (b1 == 0x00) {
                m.type = V8MSG_CJ;
                if (b->len >= 3 && sm_bq_at(b, 2) == 0x00) sm_bq_drop(b, 3);
                else sm_bq_drop(b, 2);
                fn(ctx, &m);
                continue;
            }
            if ((b1 & 0x1F) != 0x01) { sm_bq_drop(b, 1); continue; }
            m.type = V8MSG_CI;
            m.call_fn = ((b1 >> 5) & 1) | (((b1 >> 6) & 1) << 1) | (((b1 >> 7) & 1) << 2);
            sm_bq_drop(b, 2);
            fn(ctx, &m);
            continue;
        }
        if (b0 == V8_BYTE_CMJM_SYNC) {
            int cfb, callfn, nmod, i, k, lapm, consume, hit;
            u8 oct[CM_MAX_OCTETS];
            int no = 0;
            v8_msg m;
            if (b->len >= 2 && (sm_bq_at(b, 1) & 0x1F) != 0x01) { sm_bq_drop(b, 1); continue; }
            if (b->len < 4) return;
            cfb = sm_bq_at(b, 1);
            if ((cfb & 0x1F) != 0x01) { sm_bq_drop(b, 1); continue; }
            callfn = ((cfb >> 5) & 1) | (((cfb >> 6) & 1) << 1) | (((cfb >> 7) & 1) << 2);
            if ((sm_bq_at(b, 2) & 0x1F) != 0x05) { sm_bq_drop(b, 1); continue; }
            i = 2;
            while (i < b->len && no < CM_MAX_OCTETS) {
                if (cm_ends(sm_bq_at(b, i))) break;
                oct[no++] = sm_bq_at(b, i);
                i++;
            }
            hit = i < b->len && cm_ends(sm_bq_at(b, i));
            if (!hit && no < CM_MAX_OCTETS) return;
            lapm = 0;
            for (k = 0; k < no; k++) if (oct[k] == V8_BYTE_LAPM) lapm = 1;
            consume = 2 + no;
            nmod = 1;
            while (nmod < no && nmod < 3 && ((oct[nmod] >> 3) & 7) == 2) nmod++;
            memset(&m, 0, sizeof m);
            m.type = V8MSG_CMJM;
            modes_from_bytes(oct, nmod, &m.modes);
            cats_from_bytes(oct + nmod, no - nmod, &m.modes);
            m.modes.call_fn = callfn;
            m.modes.lapm = lapm;
            m.call_fn = callfn;
            m.nbytes = consume;
            for (k = 0; k < consume && k < 16; k++) m.bytes[k] = sm_bq_at(b, k);
            sm_bq_drop(b, consume);
            fn(ctx, &m);
            continue;
        }
        sm_bq_drop(b, 1);
    }
}

sm_protocol v8_select(const v8_modes *r, const sm_protocol *pref, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        int has = 0;
        switch (pref[i]) {
        case SM_V90: has = r->pcm; break;
        case SM_V34: has = r->v34; break;
        case SM_V32BIS: case SM_V32: has = r->v32bis; break;
        case SM_V22BIS: case SM_V22: has = r->v22bis; break;
        case SM_V23: has = r->v23; break;
        case SM_V21: has = r->v21; break;
        default: has = 0;
        }
        if (has) return pref[i];
    }
    return SM_NONE;
}

/* ---- sequencer -------------------------------------------------------------- */
#define WAIT_1S_MS 1000
#define CI_OFF_MS 500
#define TE_MS 1000
#define POST_SIG_MS 75
#define MAX_CI_COUNT 10
#define CM_WAIT_TIMEOUT_MS 5000
#define JM_WAIT_TIMEOUT_MS 5000
#define CM_ABSENT_MS 200
#define ANS_FREQ 2100
#define ANS_PURITY 0.5
#define ANS_FLOOR 0.00155
#define AM_DEPTH_MIN 0.1
#define ANSAM_AM_FREQ 15
#define ANSAM_REVERSAL_MS 450
#define MS(x) IROUND((x) * (double)SR / 1000.0)   /* double first: x * SR passes 16 bits */

static const char *state_name(int s)
{
    static const char *n[] = { "WAIT_1S", "CI_ON", "CI_OFF", "HEARD_ANSAM", "CM_ON", "CJ_ON",
        "SIGC", "CM_WAIT", "JM_ON", "SIGA", "PARKED" };
    return n[s];
}

static void ansam_init(v8_ansam *a)
{
    double peak = TONE_AMP * 1.2 / sqrt(1.02);
    a->avg = peak / 1.2;
    a->cph = 0; a->aph = 0;
    a->cinc = TWO_PI * ANS_FREQ / SR;
    a->ainc = TWO_PI * ANSAM_AM_FREQ / SR;
    a->pr = 1;
    a->per = MS(ANSAM_REVERSAL_MS);
    a->until = a->per;
}

static void ansam_gen(v8_ansam *a, float *out, i32 n)
{
    i32 i;
    for (i = 0; i < n; i++) {
        double env = a->avg * (1 + 0.2 * sin(a->aph));
        out[i] = (float)(env * cos(a->cph));
        a->cph = fmod(a->cph + a->cinc, TWO_PI);
        a->aph = fmod(a->aph + a->ainc, TWO_PI);
        if (a->pr && --a->until <= 0) {
            a->cph = fmod(a->cph + SM_PI, TWO_PI);
            a->until = a->per;
        }
    }
}

static void set_state(v8_seq *s, int st)
{
    if (st != s->state) {
        if (LOG_ON(SM_LOG_DEBUG))
            sm_log(SM_LOG_DEBUG, TAG, "%s state %s -> %s", s->role == SM_ANSWER ? "[A]" : "[O]",
                   state_name(s->state), state_name(st));
        s->state = st;
    }
}

static void emit(v8_seq *s, int ev, const v8_result *r, const char *reason)
{
    if (s->on_event) s->on_event(s->ev_ctx, ev, r, reason);
}

static void handle_msg(void *ctx, const v8_msg *m);

static void rx_byte(void *ctx, int byte)
{
    v8_seq *s = (v8_seq *)ctx;
    u8 b = (u8)byte;
    s->since_rx = 0;
    v8_parse(&s->parser, &b, 1, handle_msg, s);
}

static void init_rx(v8_seq *s)
{
    sm_v21dem_init(&s->rx, s->role == SM_ANSWER ? 2 : 1);
    s->rx.on_byte = rx_byte; s->rx.ctx = s;
    s->have_rx = 1;
}

static void init_tx(v8_seq *s)
{
    if (s->have_tx) sm_fskmod_free(&s->tx);
    sm_v21mod_init(&s->tx, s->role == SM_ANSWER ? 2 : 1);
    s->have_tx = 1;
}

static void write_frame(v8_seq *s, const u8 *bytes, i32 n)
{
    static const u8 ones[10] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
    if (!s->have_tx) return;
    sm_fskmod_write_bits(&s->tx, ones, 10);
    sm_fskmod_write(&s->tx, bytes, n);
}

static int has_mod(const v8_seq *s, sm_protocol p) { return sm_list_has(s->mods, s->nmods, p); }

static void local_modes(const v8_seq *s, v8_modes *m)
{
    memset(m, 0, sizeof *m);
    m->v34 = has_mod(s, SM_V34);
    m->v32bis = has_mod(s, SM_V32BIS) || has_mod(s, SM_V32);
    m->v22bis = has_mod(s, SM_V22BIS) || has_mod(s, SM_V22);
    m->v23 = has_mod(s, SM_V23);
    m->v21 = has_mod(s, SM_V21);
    m->pcm = has_mod(s, SM_V90);
    m->lapm = !!s->lapm;
    if (has_mod(s, SM_V90)) {
        int digital = s->role == SM_ANSWER;
        m->v34 = 1;
        m->pcm_analogue = !digital;
        m->pcm_digital = digital;
        m->pstn_digital = digital;
    }
}

static sm_protocol select_proto(const v8_seq *s, const v8_modes *m)
{
    static const sm_protocol def[4] = { SM_V22BIS, SM_V22, SM_V23, SM_V21 };
    if (s->cfg->nprefs > 0) return v8_select(m, s->cfg->prefs, s->cfg->nprefs);
    return v8_select(m, def, 4);
}

static int seen_again(v8_seq *s, const u8 *b, int n)
{
    int i, again = 0;
    for (i = 0; i < s->nseen; i++)
        if (s->seen_len[i] == n && memcmp(s->seen[i], b, (size_t)n) == 0) { again = 1; break; }
    if (s->nseen == 16) {
        memmove(s->seen[0], s->seen[1], sizeof(s->seen[0]) * 15);
        memmove(s->seen_len, s->seen_len + 1, sizeof(int) * 15);
        s->nseen = 15;
    }
    memcpy(s->seen[s->nseen], b, (size_t)n);
    s->seen_len[s->nseen] = n;
    s->nseen++;
    return again;
}

static void answer_start_jm(v8_seq *s)
{
    v8_modes loc, jm;
    int any;
    local_modes(s, &loc);
    memset(&jm, 0, sizeof jm);
    jm.v34 = s->peer.v34 && loc.v34;
    jm.v34hd = s->peer.v34hd && loc.v34hd;
    jm.v32bis = s->peer.v32bis && loc.v32bis;
    jm.v22bis = s->peer.v22bis && loc.v22bis;
    jm.v17 = s->peer.v17 && loc.v17;
    jm.v29hd = s->peer.v29hd && loc.v29hd;
    jm.v27ter = s->peer.v27ter && loc.v27ter;
    jm.v26ter = s->peer.v26ter && loc.v26ter;
    jm.v26bis = s->peer.v26bis && loc.v26bis;
    jm.v23 = s->peer.v23 && loc.v23;
    jm.v23hd = s->peer.v23hd && loc.v23hd;
    jm.v21 = s->peer.v21 && loc.v21;
    jm.pcm = s->peer.pcm && loc.pcm;
    if (jm.pcm && (s->peer.pcm_analogue || s->peer.pcm_digital)) {
        jm.pcm_analogue = loc.pcm_analogue;
        jm.pcm_digital = loc.pcm_digital;
        jm.pstn_digital = loc.pstn_digital;
        jm.v34 = 1;
    }
    jm.lapm = s->peer.lapm && loc.lapm;
    any = jm.v34 || jm.v34hd || jm.v32bis || jm.v22bis || jm.v17 || jm.v29hd || jm.v27ter ||
          jm.v26ter || jm.v26bis || jm.v23 || jm.v23hd || jm.v21 || jm.pcm;
    if (!any) sm_log(SM_LOG_WARN, TAG, "[A] V.8 JM intersection empty - sending no-deal JM");
    else sm_log(SM_LOG_INFO, TAG, "[A] V.8 JM: sending");
    s->njm = v8_build_cm(&jm, s->jm);
    s->negotiated = jm;
    init_tx(s);
    write_frame(s, s->jm, s->njm);
    s->neg_timer = MS(JM_WAIT_TIMEOUT_MS);
    s->ansam_left = 0;
    s->ansam_post = MS(POST_SIG_MS);
    s->fsk_tx_on = 1;
    s->since_rx = 0;
    set_state(s, V8_JM_ON);
}

static void on_cj_received(v8_seq *s)
{
    if (s->state != V8_JM_ON) return;
    sm_log(SM_LOG_INFO, TAG, "[A] V.8 CJ detected - flushing JM, entering 75 ms post-CJ silence");
    sm_bq_clear(&s->tx.bits);
    s->fsk_tx_on = 0;
    s->state_timer = MS(POST_SIG_MS);
    set_state(s, V8_SIGA);
    memset(&s->result, 0, sizeof s->result);
    s->result.modes = s->negotiated;
    s->result.lapm = !!s->negotiated.lapm;
    s->result.protocol = select_proto(s, &s->negotiated);
    emit(s, V8EV_AGREED, &s->result, 0);
}

static void originate_start_cj(v8_seq *s)
{
    static const u8 ones[10] = { 1, 1, 1, 1, 1, 1, 1, 1, 1, 1 };
    static const u8 cj[3] = { 0, 0, 0 };
    sm_protocol proto = select_proto(s, &s->peer);
    if (proto == SM_NONE) {
        sm_log(SM_LOG_WARN, TAG, "[O] V.8: empty JM intersection, no deal");
        set_state(s, V8_PARKED);
        emit(s, V8EV_FAILED, 0, "no-deal");
        return;
    }
    if (s->have_tx) sm_bq_truncate(&s->tx.bits, s->tx.bits.len % 10);
    else init_tx(s);
    sm_fskmod_write_bits(&s->tx, ones, 10);
    sm_fskmod_write(&s->tx, cj, 3);
    s->fsk_tx_on = 1;
    memset(&s->result, 0, sizeof s->result);
    s->result.modes = s->peer;
    s->result.lapm = !!(s->peer.lapm && s->lapm);
    s->result.protocol = proto;
    set_state(s, V8_CJ_ON);
    s->state_timer = 0;
}

static void handle_msg(void *ctx, const v8_msg *m)
{
    v8_seq *s = (v8_seq *)ctx;
    if (s->role == SM_ANSWER) {
        if (m->type == V8MSG_CMJM && s->state == V8_CM_WAIT) {
            if (seen_again(s, m->bytes, m->nbytes)) {
                s->got_cmjm = 1;
                s->peer = m->modes;
                sm_log(SM_LOG_INFO, TAG, "[A] V.8 CM accepted: callFn=%d", m->call_fn);
                answer_start_jm(s);
            }
        } else if (m->type == V8MSG_CJ && s->state == V8_JM_ON) {
            on_cj_received(s);
        }
    } else {
        if (m->type == V8MSG_CMJM && s->state == V8_CM_ON) {
            if (seen_again(s, m->bytes, m->nbytes)) {
                s->got_cmjm = 1;
                s->peer = m->modes;
                sm_log(SM_LOG_INFO, TAG, "[O] V.8 JM accepted");
                originate_start_cj(s);
            }
        }
    }
}

void v8_seq_init(v8_seq *s, sm_role role, const sm_config *cfg,
                 const sm_protocol *mods, int nmods, int call_fn, int lapm)
{
    memset(s, 0, sizeof *s);
    s->role = role; s->cfg = cfg;
    if (nmods > SM_MAXLIST) nmods = SM_MAXLIST;
    memcpy(s->mods, mods, sizeof(sm_protocol) * (size_t)nmods);
    s->nmods = nmods;
    s->call_fn = call_fn; s->lapm = lapm;
    s->state = V8_PARKED;
    sm_bq_init(&s->parser.buf);
    sm_dq_init(&s->env_pts);
}

void v8_seq_free(v8_seq *s)
{
    if (s->have_tx) sm_fskmod_free(&s->tx);
    s->have_tx = 0;
    sm_bq_free(&s->parser.buf);
    sm_dq_free(&s->env_pts);
}

void v8_seq_start(v8_seq *s)
{
    if (s->role == SM_ANSWER) {
        init_rx(s);
        ansam_init(&s->ansam); s->have_ansam = 1;
        s->ansam_left = MS(s->cfg->answer_tone_duration_ms);
        s->fsk_tx_on = 0;
        s->neg_timer = MS(CM_WAIT_TIMEOUT_MS);
        set_state(s, V8_CM_WAIT);
    } else {
        init_rx(s);
        s->state_timer = MS(WAIT_1S_MS);
        set_state(s, V8_WAIT_1S);
        init_tx(s);
        s->neg_timer = MS(CM_WAIT_TIMEOUT_MS);
    }
}

void v8_seq_generate(v8_seq *s, float *out, i32 n)
{
    i32 pos = 0, take;
    memset(out, 0, sizeof(float) * (size_t)n);
    if (s->have_ansam && s->ansam_left > 0) {
        take = SM_MIN(s->ansam_left, n - pos);
        ansam_gen(&s->ansam, out + pos, take);
        pos += take;
        s->ansam_left -= take;
    }
    if (s->ansam_post > 0 && pos < n) {
        take = SM_MIN(s->ansam_post, n - pos);
        pos += take;
        s->ansam_post -= take;
    }
    if (s->fsk_tx_on && s->have_tx && pos < n) {
        sm_fskmod_generate(&s->tx, out + pos, n - pos);
        pos = n;
    }
}

static int rx_active(const v8_seq *s)
{
    if (s->role == SM_ANSWER) return s->state == V8_CM_WAIT || s->state == V8_JM_ON;
    return s->state == V8_CM_ON || s->state == V8_CJ_ON;
}

static void handle_timeout(v8_seq *s)
{
    if (s->state == V8_PARKED) return;
    if (s->role == SM_ANSWER && s->state == V8_CM_WAIT) {
        sm_log(SM_LOG_WARN, TAG, "[A] V.8: timeout waiting for CM");
        set_state(s, V8_PARKED);
        emit(s, V8EV_FAILED, 0, "timeout-no-cm");
    } else if (s->role == SM_ANSWER && s->state == V8_JM_ON) {
        sm_log(SM_LOG_WARN, TAG, "[A] V.8: timeout waiting for CJ");
        set_state(s, V8_PARKED);
        emit(s, V8EV_FAILED, 0, "timeout-no-cj");
    } else if (s->role == SM_ORIGINATE && s->state == V8_CM_ON) {
        sm_log(SM_LOG_WARN, TAG, "[O] V.8: timeout waiting for JM");
        set_state(s, V8_PARKED);
        emit(s, V8EV_FAILED, 0, "timeout-no-jm");
    }
}

static void refill(v8_seq *s)
{
    if (!s->have_tx) return;
    if (s->role == SM_ANSWER && s->state == V8_JM_ON) {
        if (s->tx.bits.len < 10 && s->njm) write_frame(s, s->jm, s->njm);
    } else if (s->role == SM_ORIGINATE && s->state == V8_CM_ON) {
        if (s->tx.bits.len < 10 && s->ncm) write_frame(s, s->cm, s->ncm);
    }
}

static void ans_envelope(v8_seq *s, const float *x, i32 n)
{
    i32 i;
    if (!s->env_on) { s->env_on = 1; s->env_acc = 0; s->env_k = 0; sm_dq_clear(&s->env_pts); }
    for (i = 0; i < n; i++) {
        s->env_acc += fabs(x[i]);
        if (++s->env_k == SR / 1000) { sm_dq_push(&s->env_pts, s->env_acc / s->env_k); s->env_acc = 0; s->env_k = 0; }
    }
}

static double am_depth(v8_seq *s)
{
    i32 i, np = s->env_on ? s->env_pts.len : 0;
    double m = 0, re = 0, im = 0, r;
    s->env_on = 0;
    if (np < 200) return 1;
    for (i = 0; i < np; i++) m += sm_dq_at(&s->env_pts, i);
    m /= np;
    for (i = 0; i < np; i++) {
        double a = 2 * SM_PI * ANSAM_AM_FREQ * i / 1000;
        double v = sm_dq_at(&s->env_pts, i) - m;
        re += v * cos(a); im -= v * sin(a);
    }
    r = m > 0 ? 2 * sm_hypot(re, im) / np / m : 1;
    return r;
}

static void send_ci_burst(v8_seq *s)
{
    static const u8 ci[8] = { 0x00, 0xC1, 0x00, 0xC1, 0x00, 0xC1, 0x00, 0xC1 };
    write_frame(s, ci, 8);
    s->fsk_tx_on = 1;
    s->state_timer = 0;
    set_state(s, V8_CI_ON);
}

static void originate_start_cm(v8_seq *s)
{
    v8_modes loc;
    init_tx(s);
    local_modes(s, &loc);
    sm_log(SM_LOG_INFO, TAG, "[O] V.8 CM: sending");
    s->ncm = v8_build_cm(&loc, s->cm);
    write_frame(s, s->cm, s->ncm);
    s->fsk_tx_on = 1;
    s->neg_timer = MS(CM_WAIT_TIMEOUT_MS);
    set_state(s, V8_CM_ON);
}

static void drive_ci(v8_seq *s, const float *x, i32 n)
{
    double ans = sm_goertzel(x, n, ANS_FREQ);
    double ms = 0, rms;
    i32 i;
    for (i = 0; i < n; i++) ms += (double)x[i] * x[i];
    rms = sqrt(ms / n);
    if (ans > ANS_FLOOR && ans > ANS_PURITY * rms) {
        if (++s->ans_count >= 3) {
            sm_log(SM_LOG_INFO, TAG, "[O] V.8: ANSam detected, Te silence then CM");
            s->fsk_tx_on = 0;
            sm_bq_clear(&s->tx.bits);
            s->state_timer = MS(TE_MS);
            set_state(s, V8_HEARD_ANSAM);
            return;
        }
    } else s->ans_count = 0;

    if (s->state_timer > 0) {
        s->state_timer -= n;
        if (s->state_timer > 0) return;
    }
    if (s->state == V8_WAIT_1S) { send_ci_burst(s); return; }
    if (s->state == V8_CI_ON) {
        if (s->tx.bits.len == 0) {
            s->fsk_tx_on = 0;
            s->state_timer = MS(CI_OFF_MS);
            set_state(s, V8_CI_OFF);
        }
        return;
    }
    if (s->state == V8_CI_OFF) {
        s->ci_count++;
        if (s->ci_count >= MAX_CI_COUNT) {
            sm_log(SM_LOG_WARN, TAG, "[O] V.8: gave up after %d CI bursts (no ANSam)", s->ci_count);
            set_state(s, V8_PARKED);
            emit(s, V8EV_FAILED, 0, "timeout-no-ansam");
            return;
        }
        send_ci_burst(s);
    }
}

void v8_seq_receive(v8_seq *s, const float *x, i32 n)
{
    if (s->have_rx && rx_active(s)) sm_fskdem_process(&s->rx, x, n);
    if (s->state == V8_JM_ON) {
        s->since_rx += n;
        if (s->since_rx > MS(CM_ABSENT_MS)) {
            sm_log(SM_LOG_INFO, TAG, "[A] V.8 CM absent %d ms in JM_ON - taking it as CJ", CM_ABSENT_MS);
            on_cj_received(s);
        }
    }
    if (s->neg_timer > 0) {
        s->neg_timer -= n;
        if (s->neg_timer <= 0) { handle_timeout(s); return; }
    }
    if (s->state == V8_JM_ON || s->state == V8_CM_ON) refill(s);
    if (s->state == V8_SIGA || s->state == V8_SIGC) {
        s->state_timer -= n;
        if (s->state_timer <= 0) {
            s->fsk_tx_on = 0;
            set_state(s, V8_PARKED);
            emit(s, V8EV_RESULT, &s->result, 0);
            return;
        }
    }
    if (s->state == V8_HEARD_ANSAM) {
        s->state_timer -= n;
        ans_envelope(s, x, n);
        if (s->state_timer <= 0) {
            double depth = am_depth(s);
            if (depth < AM_DEPTH_MIN) {
                sm_log(SM_LOG_INFO, TAG, "[O] V.8: plain ANS (15 Hz depth %.3f) - not V.8", depth);
                s->fsk_tx_on = 0;
                set_state(s, V8_PARKED);
                emit(s, V8EV_NONV8, 0, 0);
                return;
            }
            originate_start_cm(s);
        }
    }
    if (s->state == V8_CJ_ON) {
        if (s->have_tx && s->tx.bits.len == 0) {
            s->fsk_tx_on = 0;
            s->state_timer = MS(POST_SIG_MS);
            set_state(s, V8_SIGC);
            emit(s, V8EV_AGREED, &s->result, 0);
        }
    }
    if (s->role == SM_ORIGINATE &&
        (s->state == V8_CI_ON || s->state == V8_CI_OFF || s->state == V8_WAIT_1S))
        drive_ci(s, x, n);
}

void v8_seq_stop(v8_seq *s)
{
    set_state(s, V8_PARKED);
    s->have_rx = 0;
    if (s->have_tx) { sm_fskmod_free(&s->tx); s->have_tx = 0; }
    s->have_ansam = 0;
}

int v8_seq_describe(v8_seq *s, sm_desc *d)
{
    const char *sig = 0;
    switch (s->state) {
    case V8_CI_ON: sig = "CI"; break;
    case V8_HEARD_ANSAM: sig = "ANSam"; break;
    case V8_CM_ON: sig = "CM"; break;
    case V8_CJ_ON: sig = "CJ"; break;
    case V8_CM_WAIT: sig = "ANSam"; break;
    case V8_JM_ON: sig = "JM"; break;
    default: sig = 0;
    }
    if (!sig) return 0;
    d->phase = 1; d->signal = sig;
    return 1;
}
