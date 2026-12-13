/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Recording calls (see record.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "log.h"
#include "plat.h"
#include "record.h"

#define BLOCK 160

struct sm2_recorder {
    sm2_exchange *x;
    char dir[400];
    int files;
    char last[512];
};

typedef struct {
    sm2_recorder *r;
    FILE *f;
    int failed;
    long frames;
    short left[BLOCK];        /* the caller's block, waiting for the answerer's */
    int have_left;
} take;

static void put16(unsigned char *p, unsigned v) { p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); }
static void put32(unsigned char *p, unsigned long v) { put16(p, (unsigned)(v & 0xffff)); put16(p + 2, (unsigned)(v >> 16)); }

static void header(FILE *f, long frames)
{
    unsigned char h[44];
    unsigned long data = (unsigned long)frames * 4;
    memcpy(h, "RIFF", 4); put32(h + 4, 36 + data);
    memcpy(h + 8, "WAVEfmt ", 8); put32(h + 16, 16);
    put16(h + 20, 1);         /* PCM */
    put16(h + 22, 2);         /* stereo */
    put32(h + 24, 8000);
    put32(h + 28, 8000 * 4);
    put16(h + 32, 4);
    put16(h + 34, 16);
    memcpy(h + 36, "data", 4); put32(h + 40, data);
    fwrite(h, 1, sizeof h, f);
}

static short pcm(float v)
{
    if (v > 1.0f) v = 1.0f;
    if (v < -1.0f) v = -1.0f;
    return (short)(v * 32767.0f);
}

static void open_take(take *t, sm2_call *c)
{
    char stamp[32];
    time_t now = time(NULL);
    struct tm *tm = localtime(&now);
    strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", tm);
    snprintf(t->r->last, sizeof t->r->last, "%s/call-%s-%d.wav", t->r->dir, stamp, sm2_call_id(c));
    t->f = fopen(t->r->last, "wb");
    if (!t->f) { LOGW("record", "cannot write %s", t->r->last); t->failed = 1; return; }
    header(t->f, 0);
    t->r->files++;
    LOGI("record", "call %d to %s", sm2_call_id(c), t->r->last);
}

static void t_audio(void *ctx, sm2_call *c, sm2_dir dir, float *buf, int n)
{
    take *t = (take *)ctx;
    int i;
    if (t->failed) return;
    if (!t->f) { open_take(t, c); if (!t->f) return; }
    if (n > BLOCK) n = BLOCK;
    if (dir == SM2_TO_ANSWERER) {
        for (i = 0; i < n; i++) t->left[i] = pcm(buf[i]);
        for (; i < BLOCK; i++) t->left[i] = 0;
        t->have_left = 1;
        return;
    }
    for (i = 0; i < n; i++) {
        unsigned char fr[4];
        put16(fr, (unsigned)(unsigned short)(t->have_left ? t->left[i] : 0));
        put16(fr + 2, (unsigned)(unsigned short)pcm(buf[i]));
        fwrite(fr, 1, 4, t->f);
    }
    t->frames += n;
    t->have_left = 0;
}

static void t_free(void *ctx)
{
    take *t = (take *)ctx;
    if (t->f) {
        fseek(t->f, 0, SEEK_SET);
        header(t->f, t->frames);     /* the sizes, now that they are known */
        fclose(t->f);
    }
    free(t);
}

static void on_call(void *ctx, sm2_call *c)
{
    sm2_tap tap;
    take *t = (take *)calloc(1, sizeof *t);
    if (!t) abort();
    t->r = (sm2_recorder *)ctx;
    memset(&tap, 0, sizeof tap);
    tap.audio = t_audio;
    tap.free = t_free;
    tap.ctx = t;
    if (sm2_call_add_tap(c, &tap)) free(t);
}

sm2_recorder *sm2_recorder_new(sm2_exchange *x, const sm2_cfg *cfg, char *err, int errlen)
{
    const char *dir = cfg ? sm2_cfg_get(cfg, "record", "dir", "") : "";
    sm2_recorder *r;
    err[0] = 0;
    if (!dir[0]) return NULL;
    if (sm2_mkdir(dir)) { snprintf(err, (size_t)errlen, "[record] dir: cannot make %s", dir); return NULL; }
    r = (sm2_recorder *)calloc(1, sizeof *r);
    if (!r) abort();
    r->x = x;
    snprintf(r->dir, sizeof r->dir, "%s", dir);
    sm2_exchange_on_call(x, on_call, r);
    LOGI("record", "recording calls to %s", dir);
    return r;
}

void sm2_recorder_free(sm2_recorder *r) { free(r); }
int  sm2_recorder_files(const sm2_recorder *r) { return r ? r->files : 0; }
const char *sm2_recorder_last(const sm2_recorder *r) { return r ? r->last : ""; }
