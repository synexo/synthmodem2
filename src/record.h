/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Recording calls to WAV files: 8 kHz, 16-bit stereo, the caller's audio on
 * the left and the answerer's on the right, from the first ring (with its
 * ring-back) to the hang-up.  Data calls carry no audio and are not
 * recorded.  One file a call, named for the time and the call's number:
 *   DIR/call-20261213-061502-7.wav
 *
 * Configuration it reads:
 *   [record]  dir = PATH     record every audio call here (made if missing)
 */
#ifndef SM2_RECORD_H
#define SM2_RECORD_H

#include "config.h"
#include "exchange.h"

typedef struct sm2_recorder sm2_recorder;

/* NULL with err[0] == 0 when [record] gives no dir; NULL with err when the
 * directory cannot be made. */
sm2_recorder *sm2_recorder_new(sm2_exchange *x, const sm2_cfg *cfg, char *err, int errlen);
void          sm2_recorder_free(sm2_recorder *r);
/* Files written so far (for tests and the log). */
int           sm2_recorder_files(const sm2_recorder *r);
/* The last file's name, "" before the first. */
const char   *sm2_recorder_last(const sm2_recorder *r);

#endif
