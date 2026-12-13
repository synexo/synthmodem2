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
    ma_device_info *play = NULL;
    ma_uint32 nplay = 0, i;
    if (ma_context_init(NULL, 0, NULL, &ctx) != MA_SUCCESS) return -1;
    if (ma_context_get_devices(&ctx, &play, &nplay, NULL, NULL) != MA_SUCCESS) { ma_context_uninit(&ctx); return -1; }
    fprintf(f, "sound output (%s):\n", ma_get_backend_name(ctx.backend));
    for (i = 0; i < nplay; i++) fprintf(f, "  %s%s\n", play[i].name, play[i].isDefault ? "  (default)" : "");
    if (!nplay) fprintf(f, "  none\n");
    ma_context_uninit(&ctx);
    return (int)nplay;
}
