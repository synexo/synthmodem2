/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The speaker's mixer: every call that is being listened to adds its audio
 * to one 20 ms block at a time, and finished blocks go to the sound device
 * (or, for tests, are kept).  Blocks are numbered by the exchange's clock
 * (sm2_exchange_block), so two calls' audio for the same moment lands in
 * the same block even when the loop catches up after a stall.
 */
#ifndef SM2_AUDIO_H
#define SM2_AUDIO_H

#include "audiodev.h"

typedef struct sm2_audio sm2_audio;

/* Play on a sound device (audiodev.h); NULL with err if it cannot open. */
sm2_audio *sm2_audio_open(const char *device, int latency_ms, char *err, int errlen);
/* No device: what would be played is kept, for tests. */
sm2_audio *sm2_audio_capture(void);
void       sm2_audio_free(sm2_audio *a);

/* Add n samples (8 kHz, at most one block) at gain to block blk.  Blocks
 * come in order; a late one is dropped. */
void sm2_audio_mix(sm2_audio *a, long long blk, const float *in, int n, float gain);
/* Every 20 ms with the current block: sends a block nothing more will join. */
void sm2_audio_flush(sm2_audio *a, long long blk);

/* Capture: everything sent so far (silence for the gaps between sounds, up
 * to half a second each). */
const float *sm2_audio_captured(const sm2_audio *a, long *n);

#endif
