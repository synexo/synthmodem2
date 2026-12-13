/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The speaker: listening to calls.  A modem port listens to its own calls
 * as a modem's speaker does, under ATM and ATL (the port decides the gain
 * every block); [speaker] calls = all listens to every audio call instead.
 * Sounds that are not on a call (a port's dialling, the busy tone after
 * BUSY) are played with sm2_speaker_local.  Everything goes to one mixer,
 * so several calls can be heard at once.
 *
 * Configuration it reads:
 *   [speaker]  device = default    "default", part of a device's name, or none
 *              calls = ports       ports: each port by its ATM; all: every call
 *              volume = 60         0 to 100
 *              latency = 100       ms of audio held before playing
 */
#ifndef SM2_SPEAKER_H
#define SM2_SPEAKER_H

#include "audio.h"
#include "call.h"
#include "config.h"
#include "exchange.h"

typedef struct sm2_speaker sm2_speaker;
typedef struct sm2_speaker_tap sm2_speaker_tap;
typedef float (*sm2_speaker_gate)(void *ctx);     /* the gain now, 0 for silent */

/* Reads [speaker] and opens its device.  NULL with err[0] == 0 when the
 * speaker is off (device = none, or virtual time); NULL with err when the
 * settings are wrong.  If the device cannot open, a warning is logged and
 * the speaker is off. */
sm2_speaker *sm2_speaker_new(sm2_exchange *x, const sm2_cfg *cfg, int virtual_time, char *err, int errlen);
/* With a given mixer, for tests: calls = ports, volume 100. */
sm2_speaker *sm2_speaker_with(sm2_exchange *x, sm2_audio *a, int all_calls);
void         sm2_speaker_free(sm2_speaker *s);

/* Whether ports listen to their own calls (calls = ports). */
int   sm2_speaker_for_ports(const sm2_speaker *s);
/* The volume setting as a gain, 0 to 1. */
float sm2_speaker_volume(const sm2_speaker *s);

/* Listen to a call at the gain gate gives each block.  The handle is freed
 * with the call; detach it first if ctx may go away sooner. */
sm2_speaker_tap *sm2_speaker_attach(sm2_speaker *s, sm2_call *c, sm2_speaker_gate gate, void *ctx);
void             sm2_speaker_detach(sm2_speaker_tap *t);
/* A sound that is not on a call, for the current block. */
void  sm2_speaker_local(sm2_speaker *s, const float *buf, int n, float gain);

#endif
