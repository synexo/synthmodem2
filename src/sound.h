/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A sound card as a phone line.  Wire a real modem to the card's output and
 * input (through a line simulator or a telephone hybrid) and the card is
 * that modem's line: it can dial out through the exchange with DTMF, and
 * numbers can ring it.  Every call on it is real modem audio both ways.
 *
 * Configuration, one section a line:
 *   [sound NAME]   playback = default   output device (part of its name)
 *                  capture = default    input device
 *                  target =             what a call from the modem reaches;
 *                                       empty: the digits it dialled
 *                  dialtone = yes       play dial tone while the line is idle
 *                  gain_in = 0          dB added to what the card hears
 *                  gain_out = 0         dB added to what it plays
 *                  hangup = 10          seconds of silence that end a call
 *                                       once the modem was heard (0: never)
 *                  latency = 60         ms of audio held each way
 *
 * Dialling in: the line listens for DTMF while idle, and dials 2 s after the
 * last digit.  Calling it: sound:NAME, or a hunt group with sound:NAME in
 * it.  The line picks up at once, so the modem on it has to answer (ATA,
 * S0, or a line simulator that rings it).
 *
 * The card keeps its own 8 kHz, a few hundred parts per million off ours.
 * A slow tracking loop on where its clock stands gives its rate; what it
 * captures is read, and what it plays is written, at that rate through the
 * windowed-sinc interpolator, so the audio both ways stays continuous and
 * its delay steady.
 */
#ifndef SM2_SOUND_H
#define SM2_SOUND_H

#include "config.h"
#include "exchange.h"

typedef struct sm2_sound sm2_sound;

/* NULL (err says why) on a bad setting or a device that cannot open. */
sm2_sound *sm2_sound_new(sm2_exchange *x, const char *name, const sm2_cfg *cfg,
                         const char *section, char *err, int errlen);
void       sm2_sound_free(sm2_sound *s);

/* How the line follows the card: the card's capture and playback clocks
 * against ours in parts per million, the samples queued to play before the
 * last block went, and how
 * often the capture had to jump (the card stalled or raced). */
void       sm2_sound_clock(const sm2_sound *s, double *cap_ppm, double *play_ppm, int *queued, int *slips);

/* The device under a line; tests give a fake card. */
typedef struct {
    int  (*read)(void *dev, float *out, int n);        /* captured, oldest first */
    void (*write)(void *dev, const float *s, int n);   /* to play */
    /* frames the card has run in all, and samples still queued to play,
     * as of now (see sm2_duplex_clock) */
    void (*clock)(void *dev, double *frames, double *pending);
    void (*close)(void *dev);
} sm2_sound_dev_ops;
typedef void *(*sm2_sound_opener)(const char *playback, const char *capture, int latency_ms,
                                  const sm2_sound_dev_ops **ops, char *err, int errlen);
void       sm2_sound_set_opener(sm2_sound_opener fn);   /* NULL: the real card */

#endif
