/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * C port of vendor/src/dsp/Handshake.js, ClockPair.js, TwoWire.js and
 * AutomodeListen.js.  Call connect to data mode: with V.8, V8Sequencer runs
 * Phase 1 and the agreed protocol's training follows; without it, a forced
 * protocol after V.25's silence and plain ANS, or V.25 automode's probes.
 *
 * The JavaScript ran two decisions on wall-clock timers (the end of a fixed
 * training burst and the carrier-detect deadline); here they count this
 * modem's transmitted samples, which is the same clock in real time and stays
 * right when the modem is run faster or slower than real time.
 */
#include <stdio.h>
#include "hshake.h"

static const char *TAG = "Handshake";

/* ===== ClockPair / TwoWire ============================================== */
void sm_twowire_init(sm_twowire *w, double near_db, double near_ms, double far_db,
                     double far_ms, double line_db)
{
    w->g_near = sm_db_gain(near_db);
    w->g_far = sm_db_gain(far_db);
    w->g_line = sm_db_gain(line_db);
    w->d_near = IROUND(near_ms * SR / 1000);
    w->d_far = IROUND(far_ms * SR / 1000);
}

void sm_clockpair_init(sm_clockpair *c, const sm_twowire *line)
{
    memset(c, 0, sizeof *c);
    c->line = line;
    c->ring = SM_NEWN(float, CP_RING);
    sm_fq_init(&c->held);
    sm_fq_init(&c->out);
}

void sm_clockpair_free(sm_clockpair *c)
{
    SM_FREE(c->ring);
    sm_fq_free(&c->held);
    sm_fq_free(&c->out);
}

void sm_clockpair_rebase(sm_clockpair *c) { c->rebase = 1; }

static float cp_tx_at(const sm_clockpair *c, i32 m)
{
    return (m >= 0 && m < c->T && m > c->T - CP_RING) ? c->ring[m % CP_RING] : 0.0f;
}

static const float *cp_release(sm_clockpair *c, i32 *nout)
{
    i32 ready, skip, i, k = 0;
    float tmp;
    sm_fq_clear(&c->out);
    *nout = 0;
    if (c->rebase) return c->out.d;
    ready = SM_MIN(c->held.len, SM_MAX(0, c->T - c->R));
    skip = SM_MIN(ready, SM_MAX(0, c->origin - c->R));
    for (i = 0; i < ready; i++) {
        i32 nn = c->R++;
        if (i < skip) continue;
        if (c->line) {
            const sm_twowire *w = c->line;
            tmp = (float)(sm_fq_at(&c->held, i) * w->g_line + w->g_near * cp_tx_at(c, nn - w->d_near)
                          + w->g_far * cp_tx_at(c, nn - w->d_far));
        } else tmp = sm_fq_at(&c->held, i);
        sm_fq_pushn(&c->out, &tmp, 1);
        k++;
    }
    if (ready) sm_fq_drop(&c->held, ready);
    *nout = k;
    return c->out.d ? c->out.d + c->out.head : 0;
}

const float *sm_clockpair_sent(sm_clockpair *c, const float *x, i32 n, i32 *nout)
{
    i32 i;
    if (c->rebase) { c->rebase = 0; c->origin = c->T; }
    for (i = 0; i < n; i++) c->ring[(c->T++) % CP_RING] = x[i];
    return cp_release(c, nout);
}

const float *sm_clockpair_received(sm_clockpair *c, const float *x, i32 n, i32 *nout)
{
    sm_fq_pushn(&c->held, x, n);
    return cp_release(c, nout);
}

/* ===== AutomodeListen ==================================================== */
#define AM_WIN 800
#define AM_HOLD 2
#define AM_FLOOR 1e-6
#define AM_ANSWER_HOLD 3
enum { C_NONE = 0, C_AC, C_AA, C_USB1, C_B103, C_V21, C_V23 };
static const double AM_FREQS[13] = { 600, 1800, 3000, 1300, 1650, 2225, 2250, 390, 450, 980, 1070, 1180, 1270 };
enum { G600, G1800, G3000, G1300, G1650, G2225, G2250, G390, G450, G980, G1070, G1180, G1270 };

static double am_goertzel(const float *x, i32 n, double f)
{
    double w = 2 * SM_PI * f / SR, c = 2 * cos(w), s1 = 0, s2 = 0, s;
    i32 i;
    for (i = 0; i < n; i++) { s = x[i] + c * s1 - s2; s2 = s1; s1 = s; }
    return (s1 * s1 + s2 * s2 - c * s1 * s2) / ((double)n * n);
}

static int am_powers(const float *x, i32 n, double *g)
{
    double e = 0, mean;
    i32 i;
    for (i = 0; i < n; i++) e += (double)x[i] * x[i];
    mean = e / n;
    if (mean < AM_FLOOR) return 0;
    for (i = 0; i < 13; i++) g[i] = 2 * am_goertzel(x, n, AM_FREQS[i]) / mean;
    return 1;
}

static int classify_caller(const float *x)
{
    double g[13];
    if (!am_powers(x, AM_WIN, g)) return C_NONE;
    if (g[G1800] > 0.6) return C_AA;
    if (g[G980] > 0.5 && g[G1180] < 0.1) return C_V21;
    if (g[G1270] > 0.5 && g[G1070] < 0.1) return C_B103;
    if (g[G390] > 0.5 && g[G450] < 0.1) return C_V23;
    return C_NONE;
}

static int classify(const float *x)
{
    double g[13];
    if (!am_powers(x, AM_WIN, g)) return C_NONE;
    if (g[G600] + g[G3000] > 0.6 && g[G1800] < 0.1) return C_AC;
    if (g[G2250] > 0.5 && g[G2225] < 0.3 * g[G2250]) return C_USB1;
    if (g[G2225] > 0.5 && g[G2250] < 0.3 * g[G2225]) return C_B103;
    if (g[G1650] > 0.5) return C_V21;
    if (g[G1300] > 0.5) return C_V23;
    return C_NONE;
}

void sm_automode_init(sm_automode *a, const sm_protocol *offered, int n, int answer)
{
    memset(a, 0, sizeof *a);
    if (n > SM_MAXLIST) n = SM_MAXLIST;
    memcpy(a->offered, offered, sizeof(sm_protocol) * (size_t)n);
    a->noffered = n;
    a->answer = answer;
}

sm_protocol sm_automode_process(sm_automode *a, const float *x, i32 n)
{
    i32 i;
    for (i = 0; i < n; i++) {
        int c;
        a->buf[a->n++] = x[i];
        if (a->n < AM_WIN) continue;
        a->n = 0; a->heard += AM_WIN;
        c = a->answer ? classify_caller(a->buf) : classify(a->buf);
        a->run = (c && c == a->last) ? a->run + 1 : (c ? 1 : 0);
        a->last = c;
        if (c && a->run >= (a->answer ? AM_ANSWER_HOLD : AM_HOLD)) {
            sm_protocol who[2]; int nw = 0, k;
            switch (c) {
            case C_AC: case C_AA: who[0] = SM_V32BIS; who[1] = SM_V32; nw = 2; break;
            case C_USB1: who[0] = SM_V22BIS; who[1] = SM_V22; nw = 2; break;
            case C_B103: who[0] = SM_BELL103; nw = 1; break;
            case C_V21: who[0] = SM_V21; nw = 1; break;
            case C_V23: who[0] = SM_V23; nw = 1; break;
            }
            for (k = 0; k < nw; k++)
                if (sm_list_has(a->offered, a->noffered, who[k])) return who[k];
        }
    }
    return SM_NONE;
}

double sm_automode_ms(const sm_automode *a) { return a->heard * 1000.0 / SR; }

i32 sm_automode_pending(const sm_automode *a)
{
    int hold = a->answer ? AM_ANSWER_HOLD : AM_HOLD;
    if (!a->run) return 0;
    return (i32)SM_MAX(1, hold - a->run) * AM_WIN + (AM_WIN - a->n);
}

/* ===== FskDiscriminator ================================================== */
typedef struct { double in_hz, cross_hz, in_e, cross_e, alpha; } fskdisc;

static void disc_init(fskdisc *d, double in_hz, double cross_hz)
{
    d->in_hz = in_hz; d->cross_hz = cross_hz; d->in_e = 0; d->cross_e = 0; d->alpha = 0.2;
}

static void disc_process(fskdisc *d, const float *x, i32 n)
{
    double ci = 2 * cos(2 * SM_PI * d->in_hz / SR), cc = 2 * cos(2 * SM_PI * d->cross_hz / SR);
    double s1i = 0, s2i = 0, s1c = 0, s2c = 0, nw, mi, mc;
    i32 i;
    for (i = 0; i < n; i++) {
        nw = x[i] + ci * s1i - s2i; s2i = s1i; s1i = nw;
        nw = x[i] + cc * s1c - s2c; s2c = s1c; s1c = nw;
    }
    mi = sqrt(s1i * s1i + s2i * s2i - ci * s1i * s2i) / n;
    mc = sqrt(s1c * s1c + s2c * s2c - cc * s1c * s2c) / n;
    d->in_e = d->in_e * (1 - d->alpha) + mi * d->alpha;
    d->cross_e = d->cross_e * (1 - d->alpha) + mc * d->alpha;
}

static int disc_in_band(const fskdisc *d) { return d->in_e > 1.5 * d->cross_e + 0.001; }

/* ===== the engine ========================================================= */
#define ANS_FREQ 2100
#define B103_ANS_MS 2400
#define TE_MS 1000
#define AUTOMODE_MS 8000
#define POST_CJ_MS 75
#define V22_FAR_LATE_MS 750
#define POLL_MS 50

/* own_flags on a protocol: which of this engine's listeners it carries */
#define HF_READY_SELECT   0x01   /* once('ready') from _selectProtocol        */
#define HF_READY_LOG      0x02   /* on('ready') logging a retrain              */
#define HF_READY_TRAIN    0x04   /* once('ready') completing a start-up retrain */
#define HF_READY_FALLBACK 0x08   /* on('ready') of a fallen-back-to instance   */
#define HF_WATCH_RETRAIN  0x10
#define HF_WATCH_FALLBACK 0x20
#define HF_MOVED          0x40   /* 'retrained' moves CONNECT's rate           */
#define HF_DATA           0x80

enum { Q_SILENCE, Q_TONE, Q_BUF };
typedef struct { int kind; float *buf; i32 n, pos; double amp, phase, inc; } qitem;
#define QMAX 8

typedef struct { sm_protocol p; i32 listen_ms; } probe_t;

struct sm_hs {
    sm_role role;
    const sm_config *cfg;
    sm_hs_events ev;
    sm_clockpair clocks;
    int state;
    sm_proto *proto;
    sm_protocol pname;
    qitem q[QMAX]; int nq;
    sm_protocol forced;
    sm_protocol pending_forced;
    v8_seq *v8;
    v8_seq *v8_dead;
    int nadv; sm_protocol adv[SM_MAXLIST];
    int nprefs; sm_protocol prefs[SM_MAXLIST];
    int ec_enabled; sm_compression comp;
    int v8_lapm, came_from_v8;
    double lead_silence_ms;
    sm_automode automode; int automode_on;
    sm_automode caller; int caller_on;
    i32 caller_grace_end; int grace_on;
    probe_t probes[4]; int nprobes, probe_head, probes_on;
    fskdisc disc; int disc_on;
    /* the JavaScript's timers, in transmitted samples */
    i32 now;
    i32 train_at; int train_armed;
    i32 train_listen_ms; int train_listen_given;
    i32 poll_start, poll_next; int poll_mode;    /* 0 none, 1 idle-wait connect, 2 cd deadline */
    i32 final_window;
    int cd_gate; i32 cd_run, cd_stable;
    sm_ec *ec;
    sm_ec *ec_dead;
    i32 now_bps;            /* the rate CONNECT will report */
    sm_protocol conn_proto;
    sm_proto *moved_proto;
    sm_proto *dead;
    int in_call;
};

static int is_v8_required(sm_protocol p) { return p == SM_V34 || p == SM_V90; }
static int is_v42_pump(sm_protocol p)
{
    return p == SM_V22 || p == SM_V22BIS || p == SM_V32 || p == SM_V32BIS || p == SM_V34 || p == SM_V90;
}
static int is_ready_proto(sm_protocol p)
{
    return p == SM_V22BIS || p == SM_V22 || p == SM_V29 || p == SM_V32 || p == SM_V32BIS ||
           p == SM_V34 || p == SM_V90;
}
#define LEAD_SILENCE(p)  ((p) == SM_V34)
#define FRESH_RETRAIN(p) ((p) == SM_V90)

static void pev(void *ctx, sm_proto *src, const sm_pevent *e);
static void select_protocol(sm_hs *h, sm_protocol name, i32 listen_ms, int listen_given);
static void data_up(sm_hs *h, sm_protocol p, i32 bps);

/* ---- protocol lifetime: never freed inside its own call ---------------- */
static void detach(sm_hs *h, sm_proto *p)
{
    if (!p) return;
    p->on_event = 0;
    p->own_flags = 0;
    if (h->moved_proto == p) h->moved_proto = 0;
    p->next_dead = h->dead;
    h->dead = p;
}

static void reap(sm_hs *h)
{
    while (h->dead) {
        sm_proto *p = h->dead;
        h->dead = p->next_dead;
        sm_proto_destroy(p);
    }
    if (h->v8_dead) { v8_seq_free(h->v8_dead); free(h->v8_dead); h->v8_dead = 0; }
    if (h->ec_dead) { sm_ec_free(h->ec_dead); h->ec_dead = 0; }
}

static void drop_v8(sm_hs *h)
{
    if (!h->v8) return;
    h->v8->on_event = 0;
    if (h->v8_dead) { v8_seq_free(h->v8_dead); free(h->v8_dead); }
    h->v8_dead = h->v8;
    h->v8 = 0;
}

static void drop_ec(sm_hs *h)
{
    if (!h->ec) return;
    if (h->ec_dead) sm_ec_free(h->ec_dead);
    h->ec_dead = h->ec;
    h->ec = 0;
}

/* ---- the audio queue ---------------------------------------------------- */
static void enqueue_silence(sm_hs *h, double ms)
{
    qitem *it;
    if (h->nq >= QMAX) return;
    it = &h->q[h->nq++];
    memset(it, 0, sizeof *it);
    it->kind = Q_SILENCE;
    it->n = IROUND(SR * ms / 1000);
}

static void enqueue_tone(sm_hs *h, double freq, double ms, double amp)
{
    qitem *it;
    if (h->nq >= QMAX) return;
    it = &h->q[h->nq++];
    memset(it, 0, sizeof *it);
    it->kind = Q_TONE;
    it->n = IROUND(ms * SR / 1000);
    it->amp = amp;
    it->inc = TWO_PI * freq / SR;
}

static void enqueue_buf(sm_hs *h, float *buf, i32 n)
{
    qitem *it;
    if (h->nq >= QMAX) { free(buf); return; }
    it = &h->q[h->nq++];
    memset(it, 0, sizeof *it);
    it->kind = Q_BUF; it->buf = buf; it->n = n;
}

static void queue_shift(sm_hs *h)
{
    if (h->q[0].buf) free(h->q[0].buf);
    memmove(&h->q[0], &h->q[1], sizeof(qitem) * (size_t)(h->nq - 1));
    h->nq--;
}

static void queue_clear(sm_hs *h) { while (h->nq) queue_shift(h); }

/* Fill out[0..n) from the queue; returns how many samples came from it. */
static i32 drain_into(sm_hs *h, float *out, i32 n)
{
    i32 pos = 0;
    while (pos < n && h->nq > 0) {
        qitem *it = &h->q[0];
        i32 take = SM_MIN(it->n - it->pos, n - pos), i;
        if (it->kind == Q_SILENCE) memset(out + pos, 0, sizeof(float) * (size_t)take);
        else if (it->kind == Q_BUF) memcpy(out + pos, it->buf + it->pos, sizeof(float) * (size_t)take);
        else {
            for (i = 0; i < take; i++) {
                out[pos + i] = (float)(it->amp * cos(it->phase));
                it->phase = fmod(it->phase + it->inc, TWO_PI);
            }
        }
        it->pos += take;
        pos += take;
        if (it->pos >= it->n) queue_shift(h);
    }
    return pos;
}

static void drain_or_generate(sm_hs *h, float *out, i32 n)
{
    i32 pos = drain_into(h, out, n);
    if (pos < n) h->proto->ops->generate(h->proto, out + pos, n - pos);
}

/* ---- events up ----------------------------------------------------------- */
static void emit_failed(sm_hs *h, const char *reason)
{
    if (h->ev.failed) h->ev.failed(h->ev.ctx, reason);
}

static void emit_connected(sm_hs *h, sm_protocol p, i32 bps, const char *ec, const char *comp)
{
    if (h->ev.connected) h->ev.connected(h->ev.ctx, p, bps, ec, comp);
}

/* ---- V.8 --------------------------------------------------------------------- */
static void legacy_probes(sm_hs *h)
{
    static const probe_t all[4] = {
        { SM_V22BIS, 5000 }, { SM_V21, 3000 }, { SM_BELL103, 5000 }, { SM_V23, 3000 }
    };
    int i, n = 0;
    for (i = 0; i < 4; i++)
        if (sm_list_has(h->prefs, h->nprefs, all[i].p)) h->probes[n++] = all[i];
    if (!n) { for (i = 0; i < 4; i++) h->probes[i] = all[i]; n = 4; }
    h->nprobes = n; h->probe_head = 0; h->probes_on = 1;
}

static int probes_left(const sm_hs *h) { return h->nprobes - h->probe_head; }

static void clear_timers(sm_hs *h)
{
    h->train_armed = 0;
    h->poll_mode = 0;
    h->cd_gate = 0; h->cd_run = 0;
}

static void advance_probe(sm_hs *h)
{
    probe_t pr;
    if (h->proto) { detach(h, h->proto); h->proto = 0; h->pname = SM_NONE; }
    clear_timers(h);
    h->disc_on = 0;
    if (!h->probes_on || probes_left(h) == 0) {
        sm_log(SM_LOG_WARN, TAG, "Legacy automode probe chain exhausted - no protocol matched");
        h->state = HS_FAILED;
        emit_failed(h, "all-probes-failed");
        return;
    }
    pr = h->probes[h->probe_head++];
    sm_log(SM_LOG_INFO, TAG, "Legacy probe: trying %s (%ldms listen window)", sm_protocol_name(pr.p), (long)pr.listen_ms);
    select_protocol(h, pr.p, pr.listen_ms, 1);
}

static void needs_v8(sm_hs *h, sm_protocol p, const char *why)
{
    sm_log(SM_LOG_WARN, TAG, "V.8 failed (%s): %s cannot start without it - clearing down", why, sm_protocol_name(p));
    emit_failed(h, "needs-v8");
}

static void v8_done(sm_hs *h, const v8_result *r)
{
    sm_log(SM_LOG_INFO, TAG, "V.8 negotiation complete - selected %s", sm_protocol_name(r->protocol));
    drop_v8(h);
    h->came_from_v8 = 1;
    h->v8_lapm = !!r->lapm;
    select_protocol(h, r->protocol, 0, 0);
}

static void v8_event(void *ctx, int ev, const v8_result *r, const char *reason)
{
    sm_hs *h = (sm_hs *)ctx;
    if (ev == V8EV_AGREED) {
        if (!r || !h->v8) return;
        if (!LEAD_SILENCE(r->protocol)) return;
        h->lead_silence_ms = POST_CJ_MS;
        v8_done(h, r);
    } else if (ev == V8EV_RESULT) {
        if (h->v8) v8_done(h, r);
    } else if (ev == V8EV_FAILED) {
        drop_v8(h);
        if (!strcmp(reason, "timeout-no-cm") || !strcmp(reason, "timeout-no-ansam")) {
            if (h->caller_on && sm_automode_pending(&h->caller)) {
                h->caller_grace_end = h->caller.heard + sm_automode_pending(&h->caller);
                h->grace_on = 1;
                sm_log(SM_LOG_INFO, TAG, "V.8 timed out (%s) with a caller's tone under way - listening on", reason);
                return;
            }
            h->caller_on = 0;
            sm_log(SM_LOG_INFO, TAG, "V.8 timed out (%s) - entering V.25 legacy automode probe", reason);
            legacy_probes(h);
            advance_probe(h);
        } else if (!strcmp(reason, "no-deal")) {
            sm_log(SM_LOG_WARN, TAG, "V.8: no modulation in common - clearing down");
            emit_failed(h, "no-deal");
        } else {
            sm_protocol fb = h->prefs[h->nprefs - 1];
            if (is_v8_required(fb)) { needs_v8(h, fb, reason); return; }
            sm_log(SM_LOG_WARN, TAG, "V.8 handshake failed (%s) - falling back to %s", reason, sm_protocol_name(fb));
            select_protocol(h, fb, 0, 0);
        }
    } else if (ev == V8EV_NONV8) {
        sm_protocol off[SM_MAXLIST];
        int n = 0, i;
        drop_v8(h);
        for (i = 0; i < h->nprefs; i++) if (!is_v8_required(h->prefs[i])) off[n++] = h->prefs[i];
        if (!n) { needs_v8(h, h->prefs[h->nprefs - 1], "plain ANS"); return; }
        if (n == 1) {
            sm_log(SM_LOG_INFO, TAG, "V.8: peer not V.8-capable - starting %s", sm_protocol_name(off[0]));
            select_protocol(h, off[0], 0, 0);
            return;
        }
        sm_log(SM_LOG_INFO, TAG, "V.8: peer not V.8-capable - listening for its modulation");
        sm_automode_init(&h->automode, off, n, 0);
        h->automode_on = 1;
        h->state = HS_AUTOMODE;
    }
}

static void start_v8(sm_hs *h)
{
    sm_protocol legacy[SM_MAXLIST];
    int nl = 0, i, lapm = 0;
    h->state = HS_V8_NEGOTIATE;
    h->v8_lapm = 0;
    for (i = 0; i < h->nprefs; i++) if (!is_v8_required(h->prefs[i])) legacy[nl++] = h->prefs[i];
    h->caller_on = 0;
    if (h->role == SM_ANSWER && nl) { sm_automode_init(&h->caller, legacy, nl, 1); h->caller_on = 1; }
    if (h->ec_enabled) for (i = 0; i < h->nadv; i++) if (is_v42_pump(h->adv[i])) lapm = 1;
    h->v8 = SM_NEW(v8_seq);
    v8_seq_init(h->v8, h->role, h->cfg, h->adv, h->nadv, 6, lapm);
    h->v8->on_event = v8_event; h->v8->ev_ctx = h;
    v8_seq_start(h->v8);
}

/* ---- protocol selection and training --------------------------------------- */
static int has_cd(sm_hs *h)
{
    sm_proto *p = h->proto;
    int cd;
    if (p && p->ops->carrier_detected && (cd = p->ops->carrier_detected(p)) >= 0) {
        if (!cd) return 0;
        if (p->ops->far_end_idle && p->ops->far_end_idle(p) == 0) return 0;
        if (h->disc_on && !disc_in_band(&h->disc)) return 0;
        return 1;
    }
    return -1;
}

static i32 pbps(sm_proto *p) { return p && p->ops->bps ? p->ops->bps(p) : 0; }

static void handle_failure(sm_hs *h, sm_protocol name, const char *reason)
{
    if (h->probes_on && probes_left(h) > 0) {
        sm_log(SM_LOG_INFO, TAG, "%s probe failed (%s) - advancing to next probe", sm_protocol_name(name), reason);
        advance_probe(h);
        return;
    }
    if (h->probes_on && probes_left(h) == 0) {
        sm_log(SM_LOG_WARN, TAG, "%s probe failed (%s) - chain exhausted", sm_protocol_name(name), reason);
        h->state = HS_FAILED;
        emit_failed(h, "all-probes-failed");
        return;
    }
    h->state = HS_IDLE;
    emit_failed(h, reason);
}

static void connect_now(sm_hs *h, const char *how)
{
    h->poll_mode = 0;
    h->cd_gate = 0;
    h->state = HS_DATA;
    sm_log(SM_LOG_INFO, TAG, "Handshake complete - %s @ %ld bps (%s)", sm_protocol_name(h->pname),
           (long)pbps(h->proto), how);
    h->probes_on = 0;
    data_up(h, h->pname, pbps(h->proto));
}

static void cd_gate_check(sm_hs *h)
{
    if (h->cd_gate && h->cd_run >= h->cd_stable) connect_now(h, "CD held");
}

/* The training-end timer firing (setTimeout(trainEndMs) in the JavaScript). */
static void train_timer(sm_hs *h)
{
    int cd = has_cd(h);
    h->train_armed = 0;
    h->poll_start = h->now;
    h->poll_next = h->now + POLL_MS * (SR / 1000);
    if (cd == -1 || h->cfg->skip_cd_verification) {
        sm_proto *p = h->proto;
        if (p && p->ops->far_end_idle && p->ops->far_end_idle(p) == 0) { h->poll_mode = 1; return; }
        connect_now(h, "CD verification skipped");
        return;
    }
    h->cd_gate = 1;
    cd_gate_check(h);
    if (h->state == HS_DATA) return;
    h->poll_mode = 2;
}

static void poll_timer(sm_hs *h)
{
    h->poll_next += POLL_MS * (SR / 1000);
    if (h->poll_mode == 1) {
        sm_proto *p = h->proto;
        int idle = p && p->ops->far_end_idle ? p->ops->far_end_idle(p) : -1;
        if (idle > 0 || (h->now - h->poll_start) >= h->final_window) {
            h->poll_mode = 0;
            connect_now(h, "CD verification skipped");
        }
    } else if (h->poll_mode == 2) {
        if ((h->now - h->poll_start) >= h->final_window) {
            h->poll_mode = 0;
            h->cd_gate = 0;
            sm_log(SM_LOG_WARN, TAG, "%s handshake FAILED - no stable remote carrier within %ldms",
                   sm_protocol_name(h->pname), (long)(h->final_window / (SR / 1000)));
            handle_failure(h, h->pname, "no-stable-carrier");
        }
    }
}

static void run_timers(sm_hs *h)
{
    if (h->train_armed && h->now >= h->train_at) train_timer(h);
    while (h->poll_mode && h->now >= h->poll_next) poll_timer(h);
}

static void attach(sm_hs *h, sm_proto *p, int flags)
{
    p->on_event = pev;
    p->ev_ctx = h;
    p->own_flags = flags;
}

static void select_protocol(sm_hs *h, sm_protocol name, i32 listen_ms, int listen_given)
{
    sm_proto *p;
    i32 train_ms_i;
    double train_ms;
    sm_log(SM_LOG_INFO, TAG, "Selecting protocol: %s", sm_protocol_name(name));
    h->train_armed = 0;
    h->pname = name;
    p = sm_proto_new(name, h->role, h->cfg);
    if (!p) { name = SM_V21; h->pname = SM_V21; p = sm_proto_new(SM_V21, h->role, h->cfg); }
    if (h->proto && h->proto != p) detach(h, h->proto);
    h->proto = p;
    if (p->ops->set_v8_complete) p->ops->set_v8_complete(p, !!h->came_from_v8);
    if (h->lead_silence_ms != 0 && p->ops->set_lead_silence) p->ops->set_lead_silence(p, h->lead_silence_ms);
    h->lead_silence_ms = 0;
    sm_clockpair_rebase(&h->clocks);
    h->cd_gate = 0; h->cd_run = 0;
    drop_ec(h);
    attach(h, p, HF_DATA | (FRESH_RETRAIN(name) ? HF_WATCH_RETRAIN : 0) | HF_WATCH_FALLBACK);
    h->state = HS_TRAINING;

    if (is_ready_proto(name)) {
        p->own_flags |= HF_READY_SELECT;
        return;
    }

    train_ms = h->cfg->training_ms[name];
    if (!(train_ms > 0)) train_ms = 600;
    train_ms_i = IROUND(SR * train_ms / 1000);
    if (train_ms_i > 0) {
        float *buf = SM_NEWN(float, train_ms_i);
        p->ops->generate(p, buf, train_ms_i);
        enqueue_buf(h, buf, train_ms_i);
    }
    h->disc_on = 0;
    if (h->role == SM_ANSWER && h->probes_on) {
        if (name == SM_V21) { disc_init(&h->disc, 980, 1270); h->disc_on = 1; }
        else if (name == SM_BELL103) { disc_init(&h->disc, 1270, 980); h->disc_on = 1; }
        else if (name == SM_V23) { disc_init(&h->disc, 390, 980); h->disc_on = 1; }
    }
    {
        double win_ms = listen_given ? (double)listen_ms
                      : (h->cfg->listen_window_ms > 0 ? h->cfg->listen_window_ms : 5000);
        double cds = h->cfg->cd_stable_ms >= 0 ? h->cfg->cd_stable_ms : 500;
        h->final_window = IROUND(win_ms * SR / 1000);
        h->cd_stable = IROUND(cds * SR / 1000);
    }
    h->train_at = h->now + IROUND((train_ms + 100) * SR / 1000);
    h->train_armed = 1;
}

/* ---- data mode -------------------------------------------------------------- */
static void ec_data(void *ctx, const u8 *buf, i32 n)
{
    sm_hs *h = (sm_hs *)ctx;
    if (h->ev.data) h->ev.data(h->ev.ctx, buf, n);
}

static void ec_settled(void *ctx, const char *ec, const char *comp)
{
    sm_hs *h = (sm_hs *)ctx;
    if (h->moved_proto) { h->moved_proto->own_flags &= ~HF_MOVED; h->moved_proto = 0; }
    sm_log(SM_LOG_INFO, TAG, "Error control: %s%s%s", ec, comp ? " / " : "", comp ? comp : "");
    emit_connected(h, h->conn_proto, h->now_bps, ec, comp);
}

static void data_up(sm_hs *h, sm_protocol name, i32 bps)
{
    sm_proto *p = h->proto;
    sm_ec_events ev;
    double far_late, rtt;
    if (!h->ec_enabled || !p || !p->ops->set_bit_link) {
        emit_connected(h, name, bps, "NONE", 0);
        return;
    }
    far_late = (h->role == SM_ANSWER && (name == SM_V22 || name == SM_V22BIS)) ? V22_FAR_LATE_MS : 0;
    rtt = p->ops->round_trip_ms ? p->ops->round_trip_ms(p) : 0;
    h->conn_proto = name;
    h->now_bps = bps;
    p->own_flags |= HF_MOVED;
    h->moved_proto = p;
    ev.on_data = ec_data; ev.on_settled = ec_settled; ev.ctx = h;
    drop_ec(h);
    h->ec = sm_ec_new(h->role, p, bps, h->comp, h->v8_lapm, far_late, rtt, &ev);
}

static void protocol_data(sm_hs *h, const u8 *buf, i32 n)
{
    if (h->state != HS_DATA) return;
    if (h->ec) { sm_ec_heard(h->ec, buf, n); return; }
    if (h->ev.data) h->ev.data(h->ev.ctx, buf, n);
}

static void on_retrain(sm_hs *h, sm_proto *p, const char *why)
{
    int training = h->state == HS_TRAINING;
    sm_proto *fresh;
    if (h->proto != p || !(h->state == HS_DATA || training)) return;
    sm_log(SM_LOG_INFO, TAG, "%s retrain (%s) - on a fresh instance", sm_protocol_name(h->pname), why ? why : "");
    fresh = sm_proto_new(h->pname, h->role, h->cfg);
    if (fresh->ops->set_v8_complete) fresh->ops->set_v8_complete(fresh, 1);
    if (fresh->ops->resume_from) fresh->ops->resume_from(fresh, p);
    detach(h, p);
    h->proto = fresh;
    sm_clockpair_rebase(&h->clocks);
    attach(h, fresh, HF_DATA | HF_READY_LOG | (training ? HF_READY_TRAIN : 0) |
                     (FRESH_RETRAIN(h->pname) ? HF_WATCH_RETRAIN : 0) | HF_WATCH_FALLBACK);
    if (h->ec) sm_ec_relink(h->ec, fresh);
}

static void on_fallback(sm_hs *h, sm_proto *p, sm_proto *inst, sm_protocol to)
{
    int training;
    if (h->proto != p) return;
    training = h->state == HS_TRAINING;
    sm_log(SM_LOG_INFO, TAG, "%s -> %s: the far end asked for it in INFO1a", sm_protocol_name(h->pname), sm_protocol_name(to));
    detach(h, p);
    h->proto = inst;
    h->pname = to;
    attach(h, inst, HF_DATA | HF_READY_FALLBACK);
    if (!training && h->ec) sm_ec_relink(h->ec, inst);
}

static void pev(void *ctx, sm_proto *src, const sm_pevent *e)
{
    sm_hs *h = (sm_hs *)ctx;
    switch (e->type) {
    case PEV_DATA:
        if (src->own_flags & HF_DATA) protocol_data(h, e->buf, e->len);
        break;
    case PEV_LISTENING:
        sm_log(SM_LOG_INFO, TAG, "%s sequencer running - listening for remote carrier", sm_protocol_name(h->pname));
        break;
    case PEV_REMOTE:
        sm_log(SM_LOG_INFO, TAG, "%s remote carrier detected (rx RMS=%.3f)", sm_protocol_name(h->pname), e->rms);
        break;
    case PEV_RETRAINED:
        if ((src->own_flags & HF_MOVED) && e->bps) h->now_bps = e->bps;
        break;
    case PEV_RETRAIN:
        if (src->own_flags & HF_WATCH_RETRAIN) on_retrain(h, src, e->why);
        break;
    case PEV_FALLBACK:
        if (src->own_flags & HF_WATCH_FALLBACK) on_fallback(h, src, e->instance, e->to);
        break;
    case PEV_READY:
        if (src->own_flags & HF_READY_SELECT) {
            src->own_flags &= ~HF_READY_SELECT;
            if (e->remote == 0) {
                sm_log(SM_LOG_WARN, TAG, "%s handshake FAILED - no remote carrier detected during listen window", sm_protocol_name(h->pname));
                handle_failure(h, h->pname, "no-remote-carrier");
                return;
            }
            h->state = HS_DATA;
            sm_log(SM_LOG_INFO, TAG, "Handshake complete - %s @ %ld bps%s", sm_protocol_name(h->pname), (long)e->bps,
                   e->remote == 1 ? " (remote detected)" : "");
            h->probes_on = 0;
            data_up(h, h->pname, e->bps);
            return;
        }
        if (src->own_flags & HF_READY_LOG)
            sm_log(SM_LOG_INFO, TAG, "%s retrained @ %ld bps", sm_protocol_name(h->pname), (long)e->bps);
        if (src->own_flags & HF_READY_TRAIN) {
            src->own_flags &= ~HF_READY_TRAIN;
            if (h->proto == src && h->state == HS_TRAINING) {
                h->state = HS_DATA;
                h->probes_on = 0;
                sm_log(SM_LOG_INFO, TAG, "Handshake complete - %s @ %ld bps (after a start-up retrain)", sm_protocol_name(h->pname), (long)e->bps);
                data_up(h, h->pname, e->bps);
                return;
            }
        }
        if (src->own_flags & HF_READY_FALLBACK) {
            if (h->proto != src) return;
            if (h->state != HS_TRAINING) {
                sm_log(SM_LOG_INFO, TAG, "%s retrained @ %ld bps", sm_protocol_name(h->pname), (long)e->bps);
                return;
            }
            h->state = HS_DATA;
            h->probes_on = 0;
            sm_log(SM_LOG_INFO, TAG, "Handshake complete - %s @ %ld bps (fallen back from V90)", sm_protocol_name(h->pname), (long)e->bps);
            data_up(h, h->pname, e->bps);
        }
        break;
    }
}

/* ---- audio ----------------------------------------------------------------- */
static void hs_receive_inner(sm_hs *h, const float *x, i32 n)
{
    if (n <= 0) return;
    if (h->state == HS_DATA && h->proto) { h->proto->ops->receive(h->proto, x, n); return; }
    if (h->state == HS_TRAINING && h->proto) {
        h->proto->ops->receive(h->proto, x, n);
        h->cd_run = has_cd(h) == 1 ? h->cd_run + n : 0;
        if (h->cd_gate) cd_gate_check(h);
        if (h->disc_on) disc_process(&h->disc, x, n);
        return;
    }
    if (h->state == HS_AUTOMODE && h->automode_on) {
        sm_automode *a = &h->automode;
        sm_protocol pick = sm_automode_process(a, x, n);
        if (pick == SM_NONE && sm_automode_ms(a) >= AUTOMODE_MS) pick = a->offered[a->noffered - 1];
        if (pick != SM_NONE) {
            h->automode_on = 0;
            sm_log(SM_LOG_INFO, TAG, "Automode: %s (after %ld ms)", sm_protocol_name(pick), (long)sm_automode_ms(a));
            select_protocol(h, pick, 0, 0);
        }
        return;
    }
    {
        int grace = h->grace_on;
        if (h->state == HS_V8_NEGOTIATE && (h->v8 || grace)) {
            sm_protocol pick = SM_NONE;
            if (h->v8) v8_seq_receive(h->v8, x, n);
            if (h->caller_on && (h->v8 || h->grace_on)) pick = sm_automode_process(&h->caller, x, n);
            if (pick != SM_NONE) {
                sm_log(SM_LOG_INFO, TAG, "Caller without V.8: %s (after %ld ms)", sm_protocol_name(pick), (long)sm_automode_ms(&h->caller));
                drop_v8(h);
                h->caller_on = 0; h->grace_on = 0;
                h->came_from_v8 = 1;
                select_protocol(h, pick, 0, 0);
            } else if (grace && h->caller.heard >= h->caller_grace_end) {
                h->caller_on = 0; h->grace_on = 0;
                sm_log(SM_LOG_INFO, TAG, "V.8 timed out - entering V.25 legacy automode probe");
                legacy_probes(h);
                advance_probe(h);
            }
        }
    }
}

static void hs_generate_inner(sm_hs *h, float *out, i32 n)
{
    if (h->state == HS_DATA && h->proto) {
        h->proto->ops->generate(h->proto, out, n);
        if (h->ec) sm_ec_tick(h->ec, n * 1000.0 / SR);
        return;
    }
    if (h->state == HS_V8_NEGOTIATE && h->v8) {
        if (h->nq > 0) {
            i32 pos = drain_into(h, out, n);
            if (pos < n) v8_seq_generate(h->v8, out + pos, n - pos);
            return;
        }
        v8_seq_generate(h->v8, out, n);
        return;
    }
    if (h->state == HS_ANS_SEND && h->pending_forced != SM_NONE) {
        i32 pos = drain_into(h, out, n);
        if (pos < n) {
            sm_protocol f = h->pending_forced;
            h->pending_forced = SM_NONE;
            select_protocol(h, f, 0, 0);
            if (h->proto) drain_or_generate(h, out + pos, n - pos);
            else memset(out + pos, 0, sizeof(float) * (size_t)(n - pos));
        }
        return;
    }
    if (h->state == HS_TRAINING && h->proto) { drain_or_generate(h, out, n); return; }
    {
        i32 pos = drain_into(h, out, n);
        if (pos < n) memset(out + pos, 0, sizeof(float) * (size_t)(n - pos));
    }
}

void sm_hs_generate(sm_hs *h, float *out, i32 n)
{
    const float *heard;
    i32 nh;
    reap(h);
    hs_generate_inner(h, out, n);
    heard = sm_clockpair_sent(&h->clocks, out, n, &nh);
    if (nh) {
        /* copy: a receive may re-enter the clock pair through a rebase */
        float *tmp = SM_NEWN(float, nh);
        memcpy(tmp, heard, sizeof(float) * (size_t)nh);
        hs_receive_inner(h, tmp, nh);
        free(tmp);
    }
    h->now += n;
    run_timers(h);
}

void sm_hs_receive(sm_hs *h, const float *x, i32 n)
{
    const float *heard;
    i32 nh;
    reap(h);
    heard = sm_clockpair_received(&h->clocks, x, n, &nh);
    if (nh) {
        float *tmp = SM_NEWN(float, nh);
        memcpy(tmp, heard, sizeof(float) * (size_t)nh);
        hs_receive_inner(h, tmp, nh);
        free(tmp);
    }
}

/* ---- API --------------------------------------------------------------------- */
sm_hs *sm_hs_new(sm_role role, const sm_config *cfg, const sm_hs_events *ev)
{
    sm_hs *h = SM_NEW(sm_hs);
    h->role = role;
    h->cfg = cfg;
    if (ev) h->ev = *ev;
    sm_clockpair_init(&h->clocks, 0);
    h->state = HS_IDLE;
    h->pname = SM_NONE;
    h->forced = cfg->force;
    h->pending_forced = SM_NONE;
    h->conn_proto = SM_NONE;
    return h;
}

void sm_hs_free(sm_hs *h)
{
    if (!h) return;
    sm_hs_stop(h);
    reap(h);
    sm_clockpair_free(&h->clocks);
    free(h);
}

void sm_hs_start(sm_hs *h, int skip_v8, int skip_ansam)
{
    const sm_config *c = h->cfg;
    sm_protocol single;
    (void)skip_ansam;
    h->state = HS_IDLE;
    h->ec_enabled = c->ec_enabled;
    h->comp = c->compression;
    memcpy(h->prefs, c->prefs, sizeof(sm_protocol) * (size_t)c->nprefs);
    h->nprefs = c->nprefs;
    if (c->advertise != SM_NONE && h->role == SM_ORIGINATE) { h->adv[0] = c->advertise; h->nadv = 1; }
    else if (c->nmodes > 0) { memcpy(h->adv, c->modes, sizeof(sm_protocol) * (size_t)c->nmodes); h->nadv = c->nmodes; }
    else { memcpy(h->adv, c->prefs, sizeof(sm_protocol) * (size_t)c->nprefs); h->nadv = c->nprefs; }
    single = c->nmodes > 0 ? c->modes[0] : (c->nprefs > 0 ? c->prefs[0] : SM_NONE);
    if (h->forced == SM_NONE && !c->enable_v8 && single != SM_NONE) {
        if (is_v8_required(single)) sm_log(SM_LOG_INFO, TAG, "V.8 off for this call, but %s starts with V.8 - keeping it", sm_protocol_name(single));
        else h->forced = single;
    }
    sm_log(SM_LOG_INFO, TAG, "Handshake starting (%s)%s", h->role == SM_ANSWER ? "answer" : "originate", skip_v8 ? " [skipV8]" : "");

    if (skip_v8) {
        legacy_probes(h);
        advance_probe(h);
        return;
    }
    if (h->forced == SM_V29 || (c->nmodes && c->modes[0] == SM_V29) || (c->nprefs && c->prefs[0] == SM_V29)) {
        select_protocol(h, SM_V29, 0, 0);
        return;
    }
    if (h->forced == SM_BELL103 || (c->nmodes && c->modes[0] == SM_BELL103) || (c->nprefs && c->prefs[0] == SM_BELL103)) {
        if (h->role == SM_ANSWER) enqueue_tone(h, ANS_FREQ, B103_ANS_MS, 0.15);
        else enqueue_silence(h, B103_ANS_MS);
        h->state = HS_ANS_SEND;
        h->pending_forced = SM_BELL103;
        return;
    }
    if (h->forced == SM_V32 || h->forced == SM_V32BIS) {
        sm_log(SM_LOG_INFO, TAG, "Protocol forced to %s - bypassing V.8; its own answer tone", sm_protocol_name(h->forced));
        select_protocol(h, h->forced, 0, 0);
        return;
    }
    if (h->forced != SM_NONE) {
        if (h->role == SM_ANSWER) {
            double delay = SM_MAX(c->answer_tone_delay_ms, 1800);
            double te = (h->forced == SM_V22 || h->forced == SM_V22BIS) ? 150 : TE_MS;
            enqueue_silence(h, delay);
            enqueue_tone(h, ANS_FREQ, c->answer_tone_duration_ms, 0.15);
            enqueue_silence(h, te);
            h->state = HS_ANS_SEND;
            h->pending_forced = h->forced;
        } else select_protocol(h, h->forced, 0, 0);
        return;
    }
    if (h->role == SM_ANSWER && c->answer_tone_delay_ms > 0) enqueue_silence(h, c->answer_tone_delay_ms);
    start_v8(h);
}

void sm_hs_stop(sm_hs *h)
{
    drop_ec(h);
    clear_timers(h);
    h->pending_forced = SM_NONE;
    h->state = HS_IDLE;
    if (h->proto) { detach(h, h->proto); h->proto = 0; }
    if (h->v8) { v8_seq_stop(h->v8); drop_v8(h); }
    queue_clear(h);
}

void sm_hs_write(sm_hs *h, const u8 *d, i32 n)
{
    reap(h);
    if (h->ec) sm_ec_write(h->ec, d, n);
    else if (h->proto && h->proto->ops->write) h->proto->ops->write(h->proto, d, n);
}

i32 sm_hs_tx_pending(sm_hs *h)
{
    i32 v;
    if (h->ec) return sm_ec_tx_pending(h->ec);
    if (h->proto && h->proto->ops->tx_pending && (v = h->proto->ops->tx_pending(h->proto)) >= 0) return v;
    return 0;
}

int sm_hs_describe(sm_hs *h, sm_phase_info *d)
{
    sm_desc pd;
    sm_proto *p = h->proto;
    d->protocol = h->pname;
    if (h->state == HS_DATA) {
        const char *v42 = (h->ec && !sm_ec_settled(h->ec)) ? sm_ec_stage(h->ec) : 0;
        if (!v42 && p && p->ops->carrying && p->ops->carrying(p) == 0 && p->ops->describe) {
            if (p->ops->describe(p, &pd) && pd.signal && strcmp(pd.signal, "data")) {
                d->phase = pd.phase; d->signal = pd.signal; return 1;
            }
            return 0;
        }
        d->phase = 5; d->signal = v42 ? v42 : "data";
        return 1;
    }
    if (h->state == HS_V8_NEGOTIATE && h->v8) {
        if (v8_seq_describe(h->v8, &pd)) { d->phase = pd.phase; d->signal = pd.signal; return 1; }
        return 0;
    }
    if (h->state == HS_ANS_SEND) { d->phase = 1; d->signal = "ANS"; return 1; }
    if (h->state == HS_AUTOMODE) { d->phase = 1; d->signal = "automode"; return 1; }
    if (p && p->ops->describe) {
        if (!p->ops->describe(p, &pd) || !pd.signal) return 0;
        if (!strcmp(pd.signal, "data")) return 0;
        d->phase = pd.phase; d->signal = pd.signal;
        return 1;
    }
    if (h->state == HS_TRAINING) { d->phase = 3; d->signal = "train"; return 1; }
    return 0;
}

int sm_hs_state(const sm_hs *h) { return h->state; }
sm_protocol sm_hs_protocol(const sm_hs *h) { return h->pname; }
sm_proto *sm_hs_pump(sm_hs *h) { return h->proto; }
