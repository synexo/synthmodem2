/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A playout buffer for modem audio that arrives in packets (RTP): fixed
 * depth, placed by timestamp, on a clock that follows the far end's.
 *
 * A modem cannot take what a voice jitter buffer does: no packet-loss
 * concealment, and the stream's timing must never jump.  So audio missing
 * when its turn comes plays as silence, a packet after its turn is dropped,
 * and the buffer's depth holds steady.  The far machine's sample clock
 * differs from ours by up to a few hundred parts per million, which would
 * empty or overflow any fixed buffer within minutes; a slow control loop on
 * the depth sets how fast the stream is played, and a windowed-sinc
 * interpolator plays it at that rate.  While the clocks agree it plays the
 * samples unchanged.  After a burst past the ceiling it drops back to its
 * depth (a slip); run dry with packets arriving late, it waits for its
 * depth again (a reprime).
 *
 * Pure: no time is read; every call is one step of the caller's clock.
 */
#ifndef SM2_JBUF_H
#define SM2_JBUF_H

typedef struct sm2_jbuf sm2_jbuf;

typedef struct {
    long packets, late, gaps, gap_samples, slips, reprimes, resyncs;
    double ppm;            /* the playout's correction now */
    int level;             /* samples held ahead of the playout */
} sm2_jbuf_stats;

/* depth: samples held before playing (the latency added); max: the ceiling. */
sm2_jbuf *sm2_jbuf_new(int depth, int max);
void      sm2_jbuf_free(sm2_jbuf *j);
/* n samples that start at stream time ts (wraps at 2^32).  since: how many
 * samples of our clock had passed since the last get when they arrived, or
 * -1 when unknown.  Arrival times make the clock tracking far steadier. */
void      sm2_jbuf_put(sm2_jbuf *j, unsigned long ts, const float *s, int n, int since);
/* The next n samples on our clock; silence before the first fill. */
void      sm2_jbuf_get(sm2_jbuf *j, float *out, int n);
void      sm2_jbuf_stats_of(const sm2_jbuf *j, sm2_jbuf_stats *st);

/* The interpolator on its own: the value frac (0 to 1) past x[0], from
 * x[1 - SM2_INTERP_HALF] to x[SM2_INTERP_HALF].  For resampling a stream we
 * make (resamp.h), and a sound card's capture (sound.c). */
#define SM2_INTERP_HALF 32
float     sm2_interp(const float *x, double frac);

#endif
