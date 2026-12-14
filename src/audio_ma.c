/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The sound device (audiodev.h) on miniaudio, which loads the platform's
 * sound system when it runs: WASAPI and friends on Windows, PulseAudio or
 * ALSA on Linux.  Built without warnings, as third-party code.
 */
#define MINIAUDIO_IMPLEMENTATION
#define MA_NO_DECODING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_NODE_GRAPH
#define MA_NO_ENGINE
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include "miniaudio.h"
#include "audiodev.h"
#if defined(__linux__)
#  include <dlfcn.h>
#endif

/* ALSA prints its own complaints to stderr when a machine has no sound card,
 * a screenful on a console someone is typing at.  The device failing to open
 * is reported once, as a warning; quiet ALSA's own messages.  miniaudio loads
 * the same library at run time, so this sets its handler. */
#if defined(__linux__)
static void alsa_quiet(const char *file, int line, const char *fn, int err, const char *fmt, ...)
{
    (void)file; (void)line; (void)fn; (void)err; (void)fmt;
}
#endif

static void quiet_alsa(void)
{
#if defined(__linux__)
    static int done;
    void *lib;
    typedef void (*handler)(const char *, int, const char *, int, const char *, ...);
    int (*set)(handler);
    if (done) return;
    done = 1;
    lib = dlopen("libasound.so.2", RTLD_NOW);
    if (!lib) return;
    *(void **)&set = dlsym(lib, "snd_lib_error_set_handler");
    if (set) set(alsa_quiet);
    /* the library stays loaded, so the handler stays set */
#endif
}

#define RATE 8000
#define RING_MS 1000

struct sm2_audiodev {
    ma_context ctx;
    ma_device dev;
    ma_pcm_rb rb;
    ma_uint32 prime, high;   /* start playing at prime frames queued; skip ahead above high */
    int playing;
};

/* The device's thread.  It waits for prime frames before it starts, so a
 * call's first blocks do not stutter, and drops audio when the queue grows
 * past high, which keeps the delay bounded when the loop's clock and the
 * sound card's drift apart. */
static void pull(ma_device *dev, void *out, const void *in, ma_uint32 frames)
{
    sm2_audiodev *d = (sm2_audiodev *)dev->pUserData;
    float *o = (float *)out;
    ma_uint32 avail = ma_pcm_rb_available_read(&d->rb), done = 0;
    (void)in;
    if (!d->playing && avail >= d->prime) d->playing = 1;
    if (d->playing && avail > d->high) { ma_pcm_rb_seek_read(&d->rb, avail - d->prime); avail = d->prime; }
    while (d->playing && done < frames) {
        ma_uint32 n = frames - done;
        void *p;
        if (ma_pcm_rb_acquire_read(&d->rb, &n, &p) != MA_SUCCESS || n == 0) break;
        memcpy(o + done, p, n * sizeof(float));
        ma_pcm_rb_commit_read(&d->rb, n);
        done += n;
    }
    if (done < frames) {
        memset(o + done, 0, (frames - done) * sizeof(float));
        if (d->playing && done < frames) d->playing = 0;    /* ran dry: prime again */
    }
}

static int name_has(const char *name, const char *want)
{
    size_t n = strlen(want), i, j;
    for (i = 0; name[i]; i++) {
        for (j = 0; j < n && name[i + j] && tolower((unsigned char)name[i + j]) == tolower((unsigned char)want[j]); j++) {}
        if (j == n) return 1;
    }
    return n == 0;
}

sm2_audiodev *sm2_audiodev_open(const char *device, int latency_ms, char *err, int errlen)
{
    sm2_audiodev *d = (sm2_audiodev *)calloc(1, sizeof *d);
    ma_device_config cfg;
    ma_device_info *play = NULL;
    ma_uint32 nplay = 0, i;
    ma_device_id *id = NULL;
    if (!d) abort();
    if (latency_ms < 20) latency_ms = 20;
    if (latency_ms > 500) latency_ms = 500;
    quiet_alsa();
    if (ma_context_init(NULL, 0, NULL, &d->ctx) != MA_SUCCESS) {
        snprintf(err, (size_t)errlen, "no sound system found");
        free(d);
        return NULL;
    }
    if (device && device[0] && strcmp(device, "default")) {
        if (ma_context_get_devices(&d->ctx, &play, &nplay, NULL, NULL) == MA_SUCCESS)
            for (i = 0; i < nplay && !id; i++)
                if (name_has(play[i].name, device)) id = &play[i].id;
        if (!id) {
            snprintf(err, (size_t)errlen, "no playback device matches \"%s\" (see --list-audio)", device);
            ma_context_uninit(&d->ctx);
            free(d);
            return NULL;
        }
    }
    ma_pcm_rb_init(ma_format_f32, 1, RATE * RING_MS / 1000, NULL, NULL, &d->rb);
    d->prime = (ma_uint32)(RATE * latency_ms / 1000);
    d->high = d->prime * 3;
    cfg = ma_device_config_init(ma_device_type_playback);
    cfg.playback.pDeviceID = id;
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 1;
    cfg.sampleRate = RATE;
    cfg.dataCallback = pull;
    cfg.pUserData = d;
    if (ma_device_init(&d->ctx, &cfg, &d->dev) != MA_SUCCESS || ma_device_start(&d->dev) != MA_SUCCESS) {
        snprintf(err, (size_t)errlen, "cannot open the sound device");
        ma_pcm_rb_uninit(&d->rb);
        ma_context_uninit(&d->ctx);
        free(d);
        return NULL;
    }
    return d;
}

void sm2_audiodev_close(sm2_audiodev *d)
{
    if (!d) return;
    ma_device_uninit(&d->dev);
    ma_pcm_rb_uninit(&d->rb);
    ma_context_uninit(&d->ctx);
    free(d);
}

void sm2_audiodev_write(sm2_audiodev *d, const float *s, int n)
{
    while (n > 0) {
        ma_uint32 k = (ma_uint32)n;
        void *p;
        if (ma_pcm_rb_acquire_write(&d->rb, &k, &p) != MA_SUCCESS || k == 0) return;   /* full: drop */
        memcpy(p, s, k * sizeof(float));
        ma_pcm_rb_commit_write(&d->rb, k);
        s += k;
        n -= (int)k;
    }
}

int sm2_audiodev_list(FILE *f)
{
    ma_context ctx;
    ma_device_info *play = NULL, *cap = NULL;
    ma_uint32 nplay = 0, ncap = 0, i;
    quiet_alsa();
    if (ma_context_init(NULL, 0, NULL, &ctx) != MA_SUCCESS) return -1;
    if (ma_context_get_devices(&ctx, &play, &nplay, &cap, &ncap) != MA_SUCCESS) { ma_context_uninit(&ctx); return -1; }
    fprintf(f, "sound output (%s):\n", ma_get_backend_name(ctx.backend));
    for (i = 0; i < nplay; i++) fprintf(f, "  %s%s\n", play[i].name, play[i].isDefault ? "  (default)" : "");
    if (!nplay) fprintf(f, "  none\n");
    fprintf(f, "sound input:\n");
    for (i = 0; i < ncap; i++) fprintf(f, "  %s%s\n", cap[i].name, cap[i].isDefault ? "  (default)" : "");
    if (!ncap) fprintf(f, "  none\n");
    ma_context_uninit(&ctx);
    return (int)(nplay + ncap);
}

/* ---- a sound card as a phone line ---- */

struct sm2_duplex {
    ma_context ctx;
    ma_device dev;
    ma_pcm_rb cap, play;
    ma_timer timer;
    ma_spinlock lock;          /* what the callback last saw, read together */
    ma_uint64 captured;        /* frames the card has captured (kept or not) */
    double cb_time;            /* when the callback last ran, in seconds */
    int ran;
};

/* The device's thread: keep what it captured and play what is queued
 * (silence when nothing is).  It notes when it ran, so the line can tell
 * where the card's clock stands between callbacks. */
static void duplex_cb(ma_device *dev, void *out, const void *in, ma_uint32 frames)
{
    sm2_duplex *d = (sm2_duplex *)dev->pUserData;
    const float *src = (const float *)in;
    float *o = (float *)out;
    ma_uint32 left = frames, done = 0;
    while (in && left > 0) {
        ma_uint32 n = left;
        void *p;
        if (ma_pcm_rb_acquire_write(&d->cap, &n, &p) != MA_SUCCESS || n == 0) break;   /* full: drop */
        memcpy(p, src, n * sizeof(float));
        ma_pcm_rb_commit_write(&d->cap, n);
        src += n;
        left -= n;
    }
    while (done < frames) {
        ma_uint32 n = frames - done;
        void *p;
        if (ma_pcm_rb_acquire_read(&d->play, &n, &p) != MA_SUCCESS || n == 0) break;
        memcpy(o + done, p, n * sizeof(float));
        ma_pcm_rb_commit_read(&d->play, n);
        done += n;
    }
    if (done < frames) memset(o + done, 0, (frames - done) * sizeof(float));
    ma_spinlock_lock(&d->lock);
    d->captured += frames;
    d->cb_time = ma_timer_get_time_in_seconds(&d->timer);
    d->ran = 1;
    ma_spinlock_unlock(&d->lock);
}

static ma_device_id *find_dev(ma_device_info *list, ma_uint32 n, const char *want)
{
    ma_uint32 i;
    for (i = 0; i < n; i++)
        if (name_has(list[i].name, want)) return &list[i].id;
    return NULL;
}

sm2_duplex *sm2_duplex_open(const char *playback, const char *capture, int latency_ms, char *err, int errlen)
{
    sm2_duplex *d = (sm2_duplex *)calloc(1, sizeof *d);
    ma_device_config cfg;
    ma_device_info *play = NULL, *cap = NULL;
    ma_uint32 nplay = 0, ncap = 0;
    ma_device_id *pid = NULL, *cid = NULL;
    if (!d) abort();
    if (latency_ms < 20) latency_ms = 20;
    if (latency_ms > 500) latency_ms = 500;
    quiet_alsa();
    if (ma_context_init(NULL, 0, NULL, &d->ctx) != MA_SUCCESS) {
        snprintf(err, (size_t)errlen, "no sound system found");
        free(d);
        return NULL;
    }
    if (ma_context_get_devices(&d->ctx, &play, &nplay, &cap, &ncap) != MA_SUCCESS) nplay = ncap = 0;
    if (playback && playback[0] && strcmp(playback, "default") && !(pid = find_dev(play, nplay, playback))) {
        snprintf(err, (size_t)errlen, "no playback device matches \"%s\" (see --list-audio)", playback);
        goto fail;
    }
    if (capture && capture[0] && strcmp(capture, "default") && !(cid = find_dev(cap, ncap, capture))) {
        snprintf(err, (size_t)errlen, "no capture device matches \"%s\" (see --list-audio)", capture);
        goto fail;
    }
    ma_pcm_rb_init(ma_format_f32, 1, RATE * RING_MS / 1000, NULL, NULL, &d->cap);
    ma_pcm_rb_init(ma_format_f32, 1, RATE * RING_MS / 1000, NULL, NULL, &d->play);
    ma_timer_init(&d->timer);
    cfg = ma_device_config_init(ma_device_type_duplex);
    cfg.playback.pDeviceID = pid;
    cfg.playback.format = ma_format_f32;
    cfg.playback.channels = 1;
    cfg.capture.pDeviceID = cid;
    cfg.capture.format = ma_format_f32;
    cfg.capture.channels = 1;
    cfg.sampleRate = RATE;
    cfg.periodSizeInMilliseconds = (ma_uint32)(latency_ms / 3 > 5 ? latency_ms / 3 : 5);
    cfg.dataCallback = duplex_cb;
    cfg.pUserData = d;
    if (ma_device_init(&d->ctx, &cfg, &d->dev) != MA_SUCCESS || ma_device_start(&d->dev) != MA_SUCCESS) {
        snprintf(err, (size_t)errlen, "cannot open the sound device for capture and playback");
        ma_pcm_rb_uninit(&d->cap);
        ma_pcm_rb_uninit(&d->play);
        goto fail;
    }
    return d;
fail:
    ma_context_uninit(&d->ctx);
    free(d);
    return NULL;
}

void sm2_duplex_close(sm2_duplex *d)
{
    if (!d) return;
    ma_device_uninit(&d->dev);
    ma_pcm_rb_uninit(&d->cap);
    ma_pcm_rb_uninit(&d->play);
    ma_context_uninit(&d->ctx);
    free(d);
}

int sm2_duplex_read(sm2_duplex *d, float *out, int n)
{
    int got = 0;
    while (got < n) {
        ma_uint32 k = (ma_uint32)(n - got);
        void *p;
        if (ma_pcm_rb_acquire_read(&d->cap, &k, &p) != MA_SUCCESS || k == 0) break;
        memcpy(out + got, p, k * sizeof(float));
        ma_pcm_rb_commit_read(&d->cap, k);
        got += (int)k;
    }
    return got;
}

void sm2_duplex_write(sm2_duplex *d, const float *s, int n)
{
    while (n > 0) {
        ma_uint32 k = (ma_uint32)n;
        void *p;
        if (ma_pcm_rb_acquire_write(&d->play, &k, &p) != MA_SUCCESS || k == 0) return;
        memcpy(p, s, k * sizeof(float));
        ma_pcm_rb_commit_write(&d->play, k);
        s += k;
        n -= (int)k;
    }
}

void sm2_duplex_clock(sm2_duplex *d, double *frames, double *pending)
{
    double now, dt, ran_for;
    ma_uint64 cap;
    int ran;
    ma_uint32 queued;
    ma_spinlock_lock(&d->lock);
    now = ma_timer_get_time_in_seconds(&d->timer);
    cap = d->captured;
    dt = now - d->cb_time;
    ran = d->ran;
    queued = ma_pcm_rb_available_read(&d->play);
    ma_spinlock_unlock(&d->lock);
    if (!ran || dt < 0) dt = 0;
    if (dt > 0.2) dt = 0.2;                   /* a stalled card does not run on */
    ran_for = dt * RATE;
    *frames = (double)cap + ran_for;
    *pending = (double)queued - ran_for;
    if (*pending < 0) *pending = 0;
}
