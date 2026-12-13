/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A DTMF detector: the digits a real modem dials into a sound line.  Goertzel
 * filters on 205-sample frames at 8 kHz; a digit counts once its two tones
 * stand clear of the rest for two frames running, and again only after a
 * gap.
 */
#ifndef SM2_DTMF_H
#define SM2_DTMF_H

typedef struct {
    float buf[205];
    int nbuf;
    char last, held;           /* the last frame's digit; the digit reported */
    int run;
} sm2_dtmf;

void sm2_dtmf_init(sm2_dtmf *d);
/* Feed n samples; the digits found go to out (NUL-terminated), at most len-1. */
int  sm2_dtmf_feed(sm2_dtmf *d, const float *in, int n, char *out, int len);

#endif
