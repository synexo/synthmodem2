/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A worse phone line: what an audio call's modems hear when [line] asks for
 * it.  Each way gets the same treatment, on its own noise:
 *
 *   loss = DB          the line's loss (0 to 40 dB)
 *   noise = DBM0       white noise at this level (-90 to 0 dBm0), or off
 *   band = yes         the telephone band only: 300 to 3400 Hz
 *   echo = DB          the far end's echo, this far below the talker (6 to 60 dB)
 *   echo_delay = MS    how late the echo comes back (20 to 500 ms, default 30)
 *   hits = N           impulse hits a minute: short bursts that cost errors
 *
 * 0 dBm0 is G.711's reference level, 3.17 dB below its full-scale sine.
 * The impairment is the first tap on a call, so the speaker and recordings
 * hear the line as the modems do.
 */
#ifndef SM2_IMPAIR_H
#define SM2_IMPAIR_H

#include "config.h"

typedef struct {
    double loss;          /* dB */
    int noise_on;
    double noise;         /* dBm0 */
    int band;
    int echo_on;
    double echo;          /* dB below the talker */
    int echo_delay;       /* ms */
    double hits;          /* a minute */
} sm2_impair_cfg;

/* [line]: 0, or -1 with err. */
int  sm2_impair_read_cfg(const sm2_cfg *cfg, sm2_impair_cfg *ic, char *err, int errlen);
/* Whether it changes anything at all. */
int  sm2_impair_active(const sm2_impair_cfg *ic);
/* One line, for logs and --check: "10 dB loss, noise at -40 dBm0, ...". */
void sm2_impair_describe(const sm2_impair_cfg *ic, char *out, int len);

/* The line of one call, both ways.  seed: anything that differs per call. */
typedef struct sm2_impair sm2_impair;
sm2_impair *sm2_impair_new(const sm2_impair_cfg *ic, unsigned long seed);
void        sm2_impair_free(sm2_impair *im);
/* One block going one way (dir 0 to the answerer, 1 to the caller), in place.
 * Blocks go both ways in turn, as the exchange sends them. */
void        sm2_impair_run(sm2_impair *im, int dir, float *buf, int n);

#endif
