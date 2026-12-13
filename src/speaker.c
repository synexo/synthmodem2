/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The speaker (see speaker.h).
 */
#include <stdlib.h>
#include <string.h>
#include "log.h"
#include "speaker.h"

struct sm2_speaker {
    sm2_exchange *x;
    sm2_loop *loop;          /* kept: the exchange may be freed first */
    sm2_audio *a;
    int ticker;
    int all;
    float volume;
};

struct sm2_speaker_tap {
    sm2_speaker *s;
    sm2_speaker_gate gate;   /* NULL: detached */
    void *ctx;
};

static void flush_tick(void *ctx, long long now)
{
    sm2_speaker *s = (sm2_speaker *)ctx;
    (void)now;
    sm2_audio_flush(s->a, sm2_exchange_block(s->x));
}

static float whole(void *ctx) { return ((sm2_speaker *)ctx)->volume; }

static void on_call(void *ctx, sm2_call *c)
{
    sm2_speaker *s = (sm2_speaker *)ctx;
    sm2_speaker_attach(s, c, whole, s);
}

static sm2_speaker *make(sm2_exchange *x, sm2_audio *a, int all, float volume)
{
    sm2_speaker *s = (sm2_speaker *)calloc(1, sizeof *s);
    if (!s) abort();
    s->x = x;
    s->loop = sm2_exchange_loop(x);
    s->a = a;
    s->all = all;
    s->volume = volume;
    s->ticker = sm2_loop_add_ticker(s->loop, 20, flush_tick, s);
    if (all) sm2_exchange_on_call(x, on_call, s);
    return s;
}

sm2_speaker *sm2_speaker_with(sm2_exchange *x, sm2_audio *a, int all_calls) { return make(x, a, all_calls, 1.0f); }

sm2_speaker *sm2_speaker_new(sm2_exchange *x, const sm2_cfg *cfg, int virtual_time, char *err, int errlen)
{
    const char *dev = "default", *calls = "ports";
    long vol = 60, lat = 100;
    int bad = 0;
    sm2_audio *a;
    char why[200];
    err[0] = 0;
    if (cfg) {
        dev = sm2_cfg_get(cfg, "speaker", "device", "default");
        calls = sm2_cfg_get(cfg, "speaker", "calls", "ports");
        vol = sm2_cfg_get_int(cfg, "speaker", "volume", 60, &bad);
        if (bad || vol < 0 || vol > 100) { snprintf(err, (size_t)errlen, "[speaker] volume: 0 to 100"); return NULL; }
        lat = sm2_cfg_get_int(cfg, "speaker", "latency", 100, &bad);
        if (bad || lat < 20 || lat > 500) { snprintf(err, (size_t)errlen, "[speaker] latency: 20 to 500 ms"); return NULL; }
    }
    if (!sm2_strcaseeq(calls, "ports") && !sm2_strcaseeq(calls, "all")) {
        snprintf(err, (size_t)errlen, "[speaker] calls: ports or all");
        return NULL;
    }
    if (sm2_strcaseeq(dev, "none") || vol == 0) return NULL;
    if (virtual_time) { LOGI("speaker", "off in virtual time"); return NULL; }
    a = sm2_audio_open(dev, (int)lat, why, sizeof why);
    if (!a) {
        LOGW("speaker", "%s; no speaker (set [speaker] device = none to stop this warning)", why);
        return NULL;
    }
    LOGI("speaker", "on (%s), %s", dev, sm2_strcaseeq(calls, "all") ? "every call" : "each port by ATM");
    return make(x, a, sm2_strcaseeq(calls, "all"), (float)vol / 100.0f);
}

void sm2_speaker_free(sm2_speaker *s)
{
    if (!s) return;
    sm2_loop_remove_ticker(s->loop, s->ticker);
    sm2_audio_free(s->a);
    free(s);
}

int   sm2_speaker_for_ports(const sm2_speaker *s) { return s && !s->all; }
float sm2_speaker_volume(const sm2_speaker *s) { return s ? s->volume : 0; }

static void t_audio(void *ctx, sm2_call *c, sm2_dir dir, float *buf, int n)
{
    sm2_speaker_tap *t = (sm2_speaker_tap *)ctx;
    float g;
    (void)c; (void)dir;
    if (!t->gate || (g = t->gate(t->ctx)) <= 0) return;
    sm2_audio_mix(t->s->a, sm2_exchange_block(t->s->x), buf, n, g);   /* both ways: the line, as a modem hears it */
}

sm2_speaker_tap *sm2_speaker_attach(sm2_speaker *s, sm2_call *c, sm2_speaker_gate gate, void *ctx)
{
    sm2_speaker_tap *t;
    sm2_tap tap;
    if (!s || !c) return NULL;
    t = (sm2_speaker_tap *)calloc(1, sizeof *t);
    if (!t) abort();
    t->s = s;
    t->gate = gate;
    t->ctx = ctx;
    memset(&tap, 0, sizeof tap);
    tap.audio = t_audio;
    tap.free = free;
    tap.ctx = t;
    if (sm2_call_add_tap(c, &tap)) { free(t); return NULL; }
    return t;
}

void sm2_speaker_detach(sm2_speaker_tap *t) { if (t) t->gate = NULL; }

void sm2_speaker_local(sm2_speaker *s, const float *buf, int n, float gain)
{
    if (s) sm2_audio_mix(s->a, sm2_exchange_block(s->x), buf, n, gain);
}
