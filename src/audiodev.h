/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The sound device under the speaker: 8 kHz mono float samples written from
 * the loop thread, played from the device's own thread through a ring
 * buffer.  audio_ma.c implements it with miniaudio; audio_none.c, for a
 * build without sound, refuses to open.
 */
#ifndef SM2_AUDIODEV_H
#define SM2_AUDIODEV_H

#include <stdio.h>

typedef struct sm2_audiodev sm2_audiodev;

/* device: "default", or part of a playback device's name (case ignored).
 * latency_ms: how much audio to hold before playing.  NULL with err. */
sm2_audiodev *sm2_audiodev_open(const char *device, int latency_ms, char *err, int errlen);
void          sm2_audiodev_close(sm2_audiodev *d);
/* Queue samples to play; what does not fit is dropped. */
void          sm2_audiodev_write(sm2_audiodev *d, const float *s, int n);
/* The playback devices, one a line; -1 when there is no sound system. */
int           sm2_audiodev_list(FILE *f);

#endif
