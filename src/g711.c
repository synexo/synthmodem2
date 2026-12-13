/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * G.711 (see g711.h), after the reference algorithms of ITU-T G.711.
 */
#include "g711.h"

static int to_lin(float v)
{
    float s = v * 32768.0f;
    if (s > 32767.0f) return 32767;
    if (s < -32768.0f) return -32768;
    return (int)(s < 0 ? s - 0.5f : s + 0.5f);
}

static unsigned char ulaw_enc(int pcm)
{
    int mask, seg, v;
    pcm >>= 2;                           /* 14-bit */
    if (pcm < 0) { pcm = -pcm; mask = 0x7f; } else mask = 0xff;
    if (pcm > 8159) pcm = 8159;
    pcm += 33;
    for (seg = 0, v = pcm >> 6; v; v >>= 1) seg++;
    if (seg > 7) seg = 7;
    return (unsigned char)(((seg << 4) | ((pcm >> (seg + 1)) & 0xf)) ^ mask);
}

static int ulaw_dec(unsigned char c)
{
    int t;
    c = (unsigned char)~c;
    t = ((c & 0x0f) << 3) + 0x84;
    t <<= (c & 0x70) >> 4;
    return (c & 0x80) ? 0x84 - t : t - 0x84;
}

static unsigned char alaw_enc(int pcm)
{
    int mask, seg, v;
    unsigned char a;
    pcm >>= 3;                           /* 13-bit */
    if (pcm >= 0) mask = 0xd5; else { mask = 0x55; pcm = -pcm - 1; }
    if (pcm > 4095) pcm = 4095;
    for (seg = 0, v = pcm >> 5; v; v >>= 1) seg++;
    if (seg > 7) seg = 7;
    a = (unsigned char)(seg << 4);
    a |= (unsigned char)(seg < 2 ? (pcm >> 1) & 0xf : (pcm >> seg) & 0xf);
    return (unsigned char)(a ^ mask);
}

static int alaw_dec(unsigned char c)
{
    int t, seg;
    c ^= 0x55;
    t = (c & 0x0f) << 4;
    seg = (c & 0x70) >> 4;
    if (seg == 0) t += 8;
    else if (seg == 1) t += 0x108;
    else { t += 0x108; t <<= seg - 1; }
    return (c & 0x80) ? t : -t;
}

unsigned char sm2_g711_encode(sm2_law law, float v)
{
    return law == SM2_PCMA ? alaw_enc(to_lin(v)) : ulaw_enc(to_lin(v));
}

float sm2_g711_decode(sm2_law law, unsigned char c)
{
    return (float)(law == SM2_PCMA ? alaw_dec(c) : ulaw_dec(c)) / 32768.0f;
}

unsigned char sm2_g711_silence(sm2_law law) { return law == SM2_PCMA ? 0xd5 : 0xff; }
