/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The speaker's mixer (see audio.h).
 */
#include <stdlib.h>
#include <string.h>
#include "audio.h"

#define BLOCK 160
#define MAX_GAP 25            /* blocks of silence sent between sounds; longer gaps are skipped */

struct sm2_audio {
    sm2_audiodev *dev;        /* NULL: capture */
    float acc[BLOCK];
    long long cur;            /* the block being mixed, -1 none */
    long long last_sent;
    float *cap;
    long ncap, capcap;
};

static sm2_audio *new_audio(void)
{
    sm2_audio *a = (sm2_audio *)calloc(1, sizeof *a);
    if (!a) abort();
    a->cur = -1;
    a->last_sent = -1;
    return a;
}

sm2_audio *sm2_audio_open(const char *device, int latency_ms, char *err, int errlen)
{
    sm2_audiodev *d = sm2_audiodev_open(device, latency_ms, err, errlen);
    sm2_audio *a;
    if (!d) return NULL;
    a = new_audio();
    a->dev = d;
    return a;
}

sm2_audio *sm2_audio_capture(void) { return new_audio(); }

void sm2_audio_free(sm2_audio *a)
{
    if (!a) return;
    sm2_audiodev_close(a->dev);
    free(a->cap);
    free(a);
}

static void out(sm2_audio *a, const float *s, int n)
{
    if (a->dev) { sm2_audiodev_write(a->dev, s, n); return; }
    if (a->ncap + n > a->capcap) {
        a->capcap = (a->ncap + n) * 2;
        a->cap = (float *)realloc(a->cap, (size_t)a->capcap * sizeof(float));
        if (!a->cap) abort();
    }
    memcpy(a->cap + a->ncap, s, (size_t)n * sizeof(float));
    a->ncap += n;
}

/* Send the block being mixed, after the silence since the last one. */
static void send_cur(sm2_audio *a)
{
    int i;
    if (a->cur < 0) return;
    if (a->last_sent >= 0 && a->cur - a->last_sent > 1 && a->cur - a->last_sent <= MAX_GAP) {
        static const float zero[BLOCK];
        long long k;
        for (k = a->last_sent + 1; k < a->cur; k++) out(a, zero, BLOCK);
    }
    for (i = 0; i < BLOCK; i++) {
        if (a->acc[i] > 1.0f) a->acc[i] = 1.0f;
        else if (a->acc[i] < -1.0f) a->acc[i] = -1.0f;
    }
    out(a, a->acc, BLOCK);
    a->last_sent = a->cur;
    a->cur = -1;
}

void sm2_audio_mix(sm2_audio *a, long long blk, const float *in, int n, float gain)
{
    int i;
    if (!a || gain <= 0 || blk <= a->last_sent) return;
    if (blk != a->cur) {
        if (a->cur >= 0 && blk < a->cur) return;
        send_cur(a);
        a->cur = blk;
        memset(a->acc, 0, sizeof a->acc);
    }
    if (n > BLOCK) n = BLOCK;
    for (i = 0; i < n; i++) a->acc[i] += in[i] * gain;
}

void sm2_audio_flush(sm2_audio *a, long long blk)
{
    if (a && a->cur >= 0 && blk > a->cur) send_cur(a);
}

const float *sm2_audio_captured(const sm2_audio *a, long *n)
{
    *n = a->ncap;
    return a->cap;
}
