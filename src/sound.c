/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A sound card as a phone line (see sound.h).
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audiodev.h"
#include "dtmf.h"
#include "jbuf.h"
#include "log.h"
#include "resamp.h"
#include "sound.h"
#include "synthmdm.h"
#include "tones.h"

#define BLOCK SM_BLOCK
#define DIGIT_WAIT_MS 2000       /* after the last digit, dial */
#define COOLDOWN_MS 2000         /* after a call, before dial tone */
#define BUSY_MS 4000             /* a dial that failed: busy tone this long */
#define ARM_MS 1000              /* the modem heard this long arms the silence hang-up */
#define QUIET 1e-5f              /* mean square below this is silence (-50 dBFS) */
#define CAPR 16384               /* captured samples kept, a power of two */
#define SERVO 0.01               /* how fast the read and write points close in */
#define JUMP 4000                /* further off than this, start the clock over */

/* A tracking loop on a card's clock: where it stands (pred, in frames) and
 * how fast it runs (r, frames a 20 ms tick).  Second order; its bandwidth
 * narrows as it settles, from 0.5 Hz to 0.02 Hz. */
typedef struct {
    double pred, r;
    long ticks;
    int started;
} dll;

static void dll_feed(dll *d, double pos)
{
    double bw, wT, err;
    if (!d->started || fabs(pos - (d->pred + d->r)) > JUMP) {
        if (!d->started) d->r = BLOCK;
        d->pred = pos;
        d->started = 1;
        d->ticks = 0;
        return;
    }
    d->ticks++;
    bw = d->ticks < 250 ? 0.5 : d->ticks < 1500 ? 0.1 : 0.02;
    wT = 2.0 * 3.14159265358979 * bw * 0.02;
    d->pred += d->r;
    err = pos - d->pred;
    d->pred += 1.41421356 * wT * err;
    d->r += wT * wT * err;
    if (d->r > BLOCK * 1.003) d->r = BLOCK * 1.003;
    if (d->r < BLOCK * 0.997) d->r = BLOCK * 0.997;
}

static double dll_ppm(const dll *d) { return d->started ? (d->r / BLOCK - 1.0) * 1e6 : 0; }

typedef enum { IDLE, DIGITS, CALL, COOLDOWN } line_state;

struct sm2_sound {
    sm2_end end;                         /* first: the line as an end of a call */
    sm2_exchange *x;
    sm2_loop *loop;
    char name[80];                       /* sound:NAME, as the exchange knows it */
    char target[256];
    int dialtone, hangup_ms, latency;
    float gain_in, gain_out;
    int ticker;

    void *dev;
    const sm2_sound_dev_ops *ops;
    float capr[CAPR];                    /* captured, by the card's frame count */
    long long wr;                        /* frames taken from the card */
    double rd;                           /* where the next block is read from */
    int rd_set, slips;
    dll capclk, playclk;
    sm2_resamp *rs;
    double written;                      /* samples given the card to play */
    double have;                         /* of them, still to play when last asked */

    line_state state;
    long long until;                     /* DIGITS: when to dial; COOLDOWN: when it ends */
    char digits[64];
    int nd;
    sm2_dtmf dtmf;
    sm2_tone tone;                       /* dial or busy tone while no call */
    int tone_on;
    int answered_ms, heard_ms, quiet_ms; /* the silence hang-up */

    float cap[BLOCK];                    /* the card's latest block, on our clock */
    float play[BLOCK];                   /* what the call gave to play */
    int have_play;
};

/* ---- the real card ---- */

static int d_read(void *d, float *out, int n) { return sm2_duplex_read((sm2_duplex *)d, out, n); }
static void d_write(void *d, const float *s, int n) { sm2_duplex_write((sm2_duplex *)d, s, n); }
static void d_clock(void *d, double *f, double *p) { sm2_duplex_clock((sm2_duplex *)d, f, p); }
static void d_close(void *d) { sm2_duplex_close((sm2_duplex *)d); }
static const sm2_sound_dev_ops DUPLEX = { d_read, d_write, d_clock, d_close };

static void *open_card(const char *playback, const char *capture, int latency_ms,
                       const sm2_sound_dev_ops **ops, char *err, int errlen)
{
    *ops = &DUPLEX;
    return sm2_duplex_open(playback, capture, latency_ms, err, errlen);
}

static sm2_sound_opener g_open = open_card;
void sm2_sound_set_opener(sm2_sound_opener fn) { g_open = fn ? fn : open_card; }

/* ---- the line as an end of a call ---- */

static void e_tx(sm2_end *e, float *out, int n)
{
    sm2_sound *s = (sm2_sound *)e;
    int i;
    for (i = 0; i < n && i < BLOCK; i++) out[i] = s->cap[i];
    for (; i < n; i++) out[i] = 0;
}

static void e_rx(sm2_end *e, const float *in, int n)
{
    sm2_sound *s = (sm2_sound *)e;
    int i;
    for (i = 0; i < n && i < BLOCK; i++) s->play[i] = in[i] * s->gain_out;
    s->have_play = 1;
}

static int e_data(sm2_end *e, const unsigned char *d, int n) { (void)e; (void)d; return n; }

static void e_ring(sm2_end *e)
{
    sm2_sound *s = (sm2_sound *)e;
    /* the modem on the card answers by itself; the line is picked up now */
    if (e->call && sm2_call_state_of(e->call) == SM2_CALL_RINGING) {
        LOGI(s->name, "answers");
        sm2_call_answer(e->call);
    }
}

static void e_answered(sm2_end *e) { LOGI(((sm2_sound *)e)->name, "answered"); }

static void cool_down(sm2_sound *s, int busy)
{
    long long now = sm2_loop_now(s->loop);
    s->state = COOLDOWN;
    s->until = now + (busy ? BUSY_MS : COOLDOWN_MS);
    s->tone_on = busy;
    if (busy) sm2_tone_start(&s->tone, SM2_TONE_BUSY);
    s->have_play = 0;
}

static void e_ended(sm2_end *e, sm2_end_why why)
{
    sm2_sound *s = (sm2_sound *)e;
    LOGI(s->name, "call over (%s)", why == SM2_END_BUSY ? "busy" : why == SM2_END_NOANSWER ? "no answer" :
         why == SM2_END_FAILED ? "failed" : "hung up");
    cool_down(s, why == SM2_END_BUSY || why == SM2_END_FAILED);
}

static const sm2_end_ops END_OPS = { e_tx, e_rx, e_data, NULL, NULL, e_ring, e_answered, e_ended, NULL };

/* For the dashboard: what the line is doing. */
static const char *line_state_word(void *ctx)
{
    sm2_sound *s = (sm2_sound *)ctx;
    if (s->end.call) return sm2_call_state_of(s->end.call) == SM2_CALL_RINGING ? "ringing" : "in call";
    switch (s->state) {
    case DIGITS: return "dialling";
    case COOLDOWN: return "hung up";
    default: return "idle";
    }
}

static int offer(void *ctx, sm2_call *c, sm2_end **end)
{
    sm2_sound *s = (sm2_sound *)ctx;
    if (s->state != IDLE || s->end.call) return SM2_END_BUSY;
    if (sm2_call_is_data(c)) {
        LOGI(s->name, "a sound line carries modem audio; a bypass caller cannot ring it");
        return SM2_END_BUSY;
    }
    s->state = CALL;
    s->tone_on = 0;
    s->answered_ms = s->heard_ms = s->quiet_ms = 0;
    *end = &s->end;
    return 0;
}

/* ---- the 20 ms clock ---- */

static void dial(sm2_sound *s)
{
    char err[200];
    const char *number = s->target[0] ? s->target : s->digits;
    s->state = CALL;
    s->tone_on = 0;
    s->answered_ms = s->heard_ms = s->quiet_ms = 0;
    LOGI(s->name, "dialled %s", s->digits);
    if (!sm2_exchange_dial(s->x, &s->end, number, err, sizeof err)) {
        LOGI(s->name, "dial %s: %s", number, err);
        cool_down(s, 1);
    }
}

/* The sample at frame x (fractional) of what the card captured. */
static float cap_at(const sm2_sound *s, double x)
{
    enum { B = SM2_INTERP_HALF - 1 };
    long long i = (long long)floor(x);
    float w[2 * SM2_INTERP_HALF];
    int k;
    if (i - B < s->wr - CAPR || i + SM2_INTERP_HALF >= s->wr) return 0;    /* not here: silence */
    for (k = 0; k < 2 * SM2_INTERP_HALF; k++) w[k] = s->capr[(i - B + k) & (CAPR - 1)];
    return sm2_interp(w + B, x - (double)i);
}

/* What the card heard, onto our clock: one block from the read point, which
 * moves at the card's rate and is held the latency behind where its clock
 * stands. */
static void capture(sm2_sound *s, double frames)
{
    float buf[1024];
    double depth = s->latency * 8.0 + SM2_INTERP_HALF, target, step;
    int n, i;
    while ((n = s->ops->read(s->dev, buf, (int)(sizeof buf / sizeof buf[0]))) > 0)
        for (i = 0; i < n; i++) s->capr[(s->wr++) & (CAPR - 1)] = buf[i];
    dll_feed(&s->capclk, frames);
    target = s->capclk.pred - depth;
    if (!s->rd_set || fabs(target - s->rd) > JUMP / 2) {
        if (s->rd_set) { s->slips++; LOGI(s->name, "the card's capture jumped; reading on from where it is"); }
        s->rd = target;
        s->rd_set = 1;
    }
    step = (s->capclk.r + SERVO * (target - s->rd)) / BLOCK;
    for (i = 0; i < BLOCK; i++) s->cap[i] = cap_at(s, s->rd + i * step) * s->gain_in;
    s->rd += BLOCK * step;
}

/* One block to the card, resampled to its rate, with the queue held near
 * the latency. */
static void playback(sm2_sound *s, const float *blk, double pending)
{
    float out[BLOCK * 2];
    double want = s->latency * 8.0, have, ratio;
    int n;
    dll_feed(&s->playclk, s->written - pending);         /* samples it has played */
    have = s->written - s->playclk.pred;
    s->have = have;
    ratio = (s->playclk.r + SERVO * (want - have)) / BLOCK;
    n = sm2_resamp_run(s->rs, blk, BLOCK, ratio, out, BLOCK * 2);
    s->ops->write(s->dev, out, n);
    s->written += n;
}

static float energy(const float *x, int n)
{
    double e = 0;
    int i;
    for (i = 0; i < n; i++) e += (double)x[i] * x[i];
    return (float)(e / n);
}

static void tick(void *ctx, long long now)
{
    sm2_sound *s = (sm2_sound *)ctx;
    float blk[BLOCK];
    char got[16];
    double frames, pending;
    int i;

    s->ops->clock(s->dev, &frames, &pending);
    capture(s, frames);
    memset(blk, 0, sizeof blk);

    switch (s->state) {
    case IDLE:
    case DIGITS:
        if (sm2_dtmf_feed(&s->dtmf, s->cap, BLOCK, got, sizeof got) > 0) {
            for (i = 0; got[i]; i++)
                if (s->nd < (int)sizeof s->digits - 1) s->digits[s->nd++] = got[i];
            s->digits[s->nd] = 0;
            s->state = DIGITS;
            s->tone_on = 0;
            s->until = now + DIGIT_WAIT_MS;
        }
        if (s->state == DIGITS && now >= s->until) dial(s);
        break;
    case CALL:
        if (s->end.call && sm2_call_state_of(s->end.call) == SM2_CALL_UP && s->hangup_ms > 0) {
            s->answered_ms += 20;
            if (energy(s->cap, BLOCK) > QUIET) { s->heard_ms += 20; s->quiet_ms = 0; }
            else s->quiet_ms += 20;
            if (s->heard_ms >= ARM_MS && s->quiet_ms >= s->hangup_ms) {
                LOGI(s->name, "the line went quiet: hanging up");
                sm2_call_leave(s->end.call, &s->end);
                cool_down(s, 0);
            }
        }
        break;
    case COOLDOWN:
        if (now >= s->until) {
            s->state = IDLE;
            s->nd = 0;
            s->digits[0] = 0;
            sm2_dtmf_init(&s->dtmf);
            s->tone_on = s->dialtone;
            if (s->tone_on) sm2_tone_start(&s->tone, SM2_TONE_DIAL);
        }
        break;
    }

    if (s->state == CALL && s->have_play) memcpy(blk, s->play, sizeof blk);
    else if (s->tone_on) sm2_tone_add(&s->tone, blk, BLOCK);
    s->have_play = 0;
    playback(s, blk, pending);
}

/* ---- public ---- */

static int yesno(const char *v, int *out)
{
    if (sm2_strcaseeq(v, "yes") || sm2_strcaseeq(v, "on") || sm2_strcaseeq(v, "true") || !strcmp(v, "1")) { *out = 1; return 0; }
    if (sm2_strcaseeq(v, "no") || sm2_strcaseeq(v, "off") || sm2_strcaseeq(v, "false") || !strcmp(v, "0")) { *out = 0; return 0; }
    return -1;
}

static int db(const sm2_cfg *cfg, const char *sec, const char *key, float *out, char *err, int errlen)
{
    const char *v = sm2_cfg_get(cfg, sec, key, "0");
    char *end;
    double d = strtod(v, &end);
    if (end == v || *end || d < -40 || d > 40) {
        snprintf(err, (size_t)errlen, "[%s] %s: a number of dB from -40 to 40", sec, key);
        return -1;
    }
    *out = (float)pow(10.0, d / 20.0);
    return 0;
}

sm2_sound *sm2_sound_new(sm2_exchange *x, const char *name, const sm2_cfg *cfg,
                         const char *section, char *err, int errlen)
{
    sm2_sound *s;
    sm2_answerer a;
    int bad = 0;
    long hangup, latency;
    char why[200];

    if (!name[0] || strlen(name) > 60) { snprintf(err, (size_t)errlen, "[%s]: bad name", section); return NULL; }
    s = (sm2_sound *)calloc(1, sizeof *s);
    if (!s) abort();
    s->x = x;
    s->loop = sm2_exchange_loop(x);
    snprintf(s->name, sizeof s->name, "sound:%s", name);
    s->end.ops = &END_OPS;
    s->end.name = s->name;
    s->end.max_rings = 0;
    s->end.analog = 1;
    snprintf(s->target, sizeof s->target, "%s", sm2_cfg_get(cfg, section, "target", ""));
    if (yesno(sm2_cfg_get(cfg, section, "dialtone", "yes"), &s->dialtone)) {
        snprintf(err, (size_t)errlen, "[%s] dialtone: use yes or no", section);
        goto fail;
    }
    if (db(cfg, section, "gain_in", &s->gain_in, err, errlen) || db(cfg, section, "gain_out", &s->gain_out, err, errlen))
        goto fail;
    hangup = sm2_cfg_get_int(cfg, section, "hangup", 10, &bad);
    if (bad || hangup < 0 || hangup > 3600) { snprintf(err, (size_t)errlen, "[%s] hangup: seconds, 0 to 3600", section); goto fail; }
    latency = sm2_cfg_get_int(cfg, section, "latency", 60, &bad);
    if (bad || latency < 20 || latency > 500) { snprintf(err, (size_t)errlen, "[%s] latency: ms, 20 to 500", section); goto fail; }
    s->hangup_ms = (int)hangup * 1000;
    s->latency = (int)latency;

    s->dev = g_open(sm2_cfg_get(cfg, section, "playback", "default"), sm2_cfg_get(cfg, section, "capture", "default"),
                    s->latency, &s->ops, why, sizeof why);
    if (!s->dev) { snprintf(err, (size_t)errlen, "[%s]: %s", section, why); goto fail; }
    s->rs = sm2_resamp_new();
    sm2_dtmf_init(&s->dtmf);
    {   /* the card starts with the latency queued: silence */
        float z[BLOCK];
        int k;
        memset(z, 0, sizeof z);
        for (k = 0; k < s->latency * 8; k += BLOCK) s->ops->write(s->dev, z, BLOCK);
        s->written = k;
    }
    s->state = COOLDOWN;                 /* dial tone a moment after start */
    s->until = sm2_loop_now(s->loop);

    memset(&a, 0, sizeof a);
    a.offer = offer;
    a.ctx = s;
    a.state = line_state_word;
    a.detail = "sound card";
    if (sm2_exchange_add_port(x, s->name, &a)) {
        snprintf(err, (size_t)errlen, "[%s]: the name %s is taken", section, s->name);
        s->ops->close(s->dev);
        sm2_resamp_free(s->rs);
        goto fail;
    }
    s->ticker = sm2_loop_add_ticker(s->loop, 20, tick, s);
    LOGI(s->name, "a phone line on the sound card, %d ms each way%s%s", s->latency,
         s->target[0] ? ", calls go to " : "", s->target);
    return s;
fail:
    free(s);
    return NULL;
}

void sm2_sound_free(sm2_sound *s)
{
    if (!s) return;
    if (s->end.call) sm2_call_leave(s->end.call, &s->end);
    sm2_loop_remove_ticker(s->loop, s->ticker);
    sm2_exchange_remove_port(s->x, s->name);
    s->ops->close(s->dev);
    sm2_resamp_free(s->rs);
    free(s);
}

void sm2_sound_clock(const sm2_sound *s, double *cap_ppm, double *play_ppm, int *queued, int *slips)
{
    if (cap_ppm) *cap_ppm = dll_ppm(&s->capclk);
    if (play_ppm) *play_ppm = dll_ppm(&s->playclk);
    if (queued) *queued = (int)floor(s->have + 0.5);
    if (slips) *slips = s->slips;
}
