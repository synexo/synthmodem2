/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A resampler for audio we make on our clock and a device plays on its own:
 * a sound card whose 8 kHz is a few hundred parts per million off ours.  It
 * uses the playout buffer's windowed-sinc interpolator (jbuf.h), and passes
 * the samples through unchanged while the ratio is 1.
 */
#ifndef SM2_RESAMP_H
#define SM2_RESAMP_H

typedef struct sm2_resamp sm2_resamp;

sm2_resamp *sm2_resamp_new(void);
void        sm2_resamp_free(sm2_resamp *r);
/* Take n samples; write the output at ratio (output samples per input, near
 * 1) to out, at most max; returns how many.  Holds back SM2_INTERP_HALF
 * samples (jbuf.h). */
int         sm2_resamp_run(sm2_resamp *r, const float *in, int n, double ratio, float *out, int max);

#endif
