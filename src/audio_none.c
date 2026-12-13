/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The sound device in a build without sound (SM2_AUDIO=OFF): none opens.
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
