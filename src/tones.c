/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Call-progress tones (see tones.h).  Frequencies and cadences are the
 * North American precise tone plan.
 */
#include <ctype.h>
#include <math.h>
#include <string.h>
#include "tones.h"

#define RATE 8000.0
#define AMP  0.08f           /* each component, about -22 dBFS */
#define TWO_PI 6.283185307179586

static float pair(long long pos, double f1, double f2)
{
    double t = (double)pos / RATE;
    return AMP * (float)(sin(TWO_PI * f1 * t) + sin(TWO_PI * f2 * t));
}

void sm2_tone_start(sm2_tone *t, sm2_tone_kind kind) { t->kind = kind; t->pos = 0; }

void sm2_tone_add(sm2_tone *t, float *out, int n)
{
    int i;
    for (i = 0; i < n; i++, t->pos++) {
        long long ms = t->pos * 1000 / 8000;
        switch (t->kind) {
        case SM2_TONE_DIAL:     out[i] += pair(t->pos, 350, 440); break;
        case SM2_TONE_RINGBACK: if (ms % 6000 < 2000) out[i] += pair(t->pos, 440, 480); break;
        case SM2_TONE_BUSY:     if (ms % 1000 < 500) out[i] += pair(t->pos, 480, 620); break;
        default: break;
        }
    }
}

static int dtmf(char c, double *lo, double *hi)
{
    static const char keys[] = "123A456B789C*0#D";
    static const double row[] = { 697, 770, 852, 941 }, col[] = { 1209, 1336, 1477, 1633 };
    const char *k = strchr(keys, toupper((unsigned char)c));
    if (!c || !k) return 0;
    *lo = row[(k - keys) / 4];
    *hi = col[(k - keys) % 4];
    return 1;
}

int sm2_is_phone_number(const char *s)
{
    int digits = 0;
    double a, b;
    for (; *s; s++) {
        if (dtmf(*s, &a, &b) && !isalpha((unsigned char)*s)) digits++;
        else if (strchr(",-()+ ", *s)) continue;    /* a dot means an address */
        else if (strchr("ABCDabcd", *s)) continue;
        else return 0;
    }
    return digits > 0;
}

void sm2_dialer_start(sm2_dialer *d, const char *number, int dial_ms, int tone_ms, int comma_ms)
{
    double a, b;
    memset(d, 0, sizeof *d);
    for (; *number && d->nd < (int)sizeof d->digits - 1; number++)
        if (*number == ',' || dtmf(*number, &a, &b)) d->digits[d->nd++] = *number;
    d->dial_ms = dial_ms;
    d->tone_ms = tone_ms > 0 ? tone_ms : 95;
    d->comma_ms = comma_ms >= 0 ? comma_ms : 2000;
    d->idx = -1;                       /* the dial tone first */
    sm2_tone_start(&d->dial, SM2_TONE_DIAL);
}

int sm2_dialer_run(sm2_dialer *d, float *out, int n)
{
    int i;
    for (i = 0; i < n; i++) {
        long long len;
        out[i] = 0;
        while (d->idx < d->nd) {
            if (d->idx < 0) len = (long long)d->dial_ms * 8;
            else if (d->digits[d->idx] == ',') len = (long long)d->comma_ms * 8;
            else len = (long long)d->tone_ms * 16;      /* tone, then a gap as long */
            if (d->pos < len) break;
            d->idx++;
            d->pos = 0;
        }
        if (d->idx >= d->nd) continue;
        if (d->idx < 0) { sm2_tone_add(&d->dial, &out[i], 1); }
        else if (d->digits[d->idx] != ',' && d->pos < (long long)d->tone_ms * 8) {
            double lo, hi;
            dtmf(d->digits[d->idx], &lo, &hi);
            out[i] = pair(d->pos, lo, hi);
        }
        d->pos++;
    }
    return d->idx < d->nd;
}
