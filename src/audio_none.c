/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The sound devices in a build without sound (SM2_AUDIO=OFF): none opens.
 */
#include "audiodev.h"

sm2_audiodev *sm2_audiodev_open(const char *device, int latency_ms, char *err, int errlen)
{
    (void)device; (void)latency_ms;
    snprintf(err, (size_t)errlen, "this build has no sound output");
    return NULL;
}
void sm2_audiodev_close(sm2_audiodev *d) { (void)d; }
void sm2_audiodev_write(sm2_audiodev *d, const float *s, int n) { (void)d; (void)s; (void)n; }
int  sm2_audiodev_list(FILE *f) { fprintf(f, "this build has no sound output (built with SM2_AUDIO=OFF)\n"); return -1; }

sm2_duplex *sm2_duplex_open(const char *playback, const char *capture, int latency_ms, char *err, int errlen)
{
    (void)playback; (void)capture; (void)latency_ms;
    snprintf(err, (size_t)errlen, "this build has no sound (built with SM2_AUDIO=OFF)");
    return NULL;
}
void sm2_duplex_close(sm2_duplex *d) { (void)d; }
int  sm2_duplex_read(sm2_duplex *d, float *out, int n) { (void)d; (void)out; (void)n; return 0; }
void sm2_duplex_write(sm2_duplex *d, const float *s, int n) { (void)d; (void)s; (void)n; }
void sm2_duplex_clock(sm2_duplex *d, double *frames, double *pending) { (void)d; *frames = 0; *pending = 0; }
