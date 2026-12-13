/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Call-progress tones, as a North American phone line plays them: dial
 * tone, ring-back, busy, and the DTMF digits a modem dials with.  8 kHz.
 */
#ifndef SM2_TONES_H
#define SM2_TONES_H

typedef enum { SM2_TONE_SILENCE, SM2_TONE_DIAL, SM2_TONE_RINGBACK, SM2_TONE_BUSY } sm2_tone_kind;

typedef struct {
    sm2_tone_kind kind;
    long long pos;         /* samples since it started: phase and cadence */
} sm2_tone;

void sm2_tone_start(sm2_tone *t, sm2_tone_kind kind);
/* Add the next n samples of the tone to out. */
void sm2_tone_add(sm2_tone *t, float *out, int n);

/* What a modem plays while it dials: dial tone, then each digit as DTMF
 * (a tone of tone_ms and a gap of as long), a comma as a pause of comma_ms
 * (S11 and S8 give them on a Hayes modem). */
typedef struct {
    char digits[64];
    int nd, idx;
    long long pos;         /* samples into the current part */
    int dial_ms, tone_ms, comma_ms;
    sm2_tone dial;
} sm2_dialer;

/* A dial string that looks like a phone number (digits, * # A-D, commas and
 * punctuation).  A host name or address is not dialled with tones. */
int  sm2_is_phone_number(const char *s);
void sm2_dialer_start(sm2_dialer *d, const char *number, int dial_ms, int tone_ms, int comma_ms);
/* Write the next n samples to out; 1 while there is more to dial. */
int  sm2_dialer_run(sm2_dialer *d, float *out, int n);

#endif
