/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * G.711, the phone network's 8-bit companding: mu-law (PCMU, North America
 * and Japan) and A-law (PCMA, elsewhere).  Samples are floats in [-1, 1).
 * Decoding an octet and encoding the result gives the same octet back, so
 * a V.90 modem's PCM codes pass through unharmed.
 */
#ifndef SM2_G711_H
#define SM2_G711_H

typedef enum { SM2_PCMU = 0, SM2_PCMA = 8 } sm2_law;   /* their RTP payload types */

unsigned char sm2_g711_encode(sm2_law law, float v);
float         sm2_g711_decode(sm2_law law, unsigned char c);
/* The octet for silence. */
unsigned char sm2_g711_silence(sm2_law law);

#endif
