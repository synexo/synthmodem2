/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Profiles in the AT layer: the speaker settings, two stored profiles
 * (&W0/&W1, Z0/Z1), &Y and a plain ATZ, &V, the text an application keeps
 * between runs, the profile_saved callback, &K flow control, and what W0 to
 * W2 report on a connection against a locked serial rate.
 */
#include <stdio.h>
#include <string.h>
#include "synthmdm.h"

static char dte[8192];
static int ndte, saves, fails;

static void to_dte(void *ctx, const sm_u8 *d, sm_i32 n)
{
    (void)ctx;
    if (ndte + n < (int)sizeof dte) { memcpy(dte + ndte, d, (size_t)n); ndte += (int)n; dte[ndte] = 0; }
}
static void saved(void *ctx) { (void)ctx; saves++; }
static int dial(void *ctx, const char *n) { (void)ctx; (void)n; return SM_LINE_RINGING; }
static void check(int ok, const char *what)
{
    if (!ok) { printf("FAIL: %s\n  dte: [%s]\n", what, dte); fails++; }
}
static void clear(void) { ndte = 0; dte[0] = 0; }
static void type(sm_hayes *h, const char *s) { clear(); sm_hayes_from_dte(h, (const sm_u8 *)s, (sm_i32)strlen(s)); }
static int reg(sm_hayes *h, int r)
{
    char c[16]; int v = -1; const char *p;
    sprintf(c, "ATS%d?\r", r);
    type(h, c);
    for (p = dte; *p; p++) if (*p >= '0' && *p <= '9') { sscanf(p, "%d", &v); break; }
    /* skip the echoed command */
    p = strstr(dte, "?\r");
    if (p) { p += 2; while (*p && (*p < '0' || *p > '9')) p++; sscanf(p, "%d", &v); }
    return v;
}

int main(void)
{
    sm_hayes_io io;
    sm_hayes *h, *h2;
    char t0[SM_HAYES_PROFILE_MAX], t1[SM_HAYES_PROFILE_MAX];
    int m, l;

    memset(&io, 0, sizeof io);
    io.to_dte = to_dte;
    io.profile_saved = saved;
    h = sm_hayes_new(&io, NULL);

    /* the speaker */
    sm_hayes_speaker(h, &m, &l);
    check(m == 1 && l == 2, "factory speaker M1 L2");
    type(h, "ATM2L3\r");
    check(strstr(dte, "OK") != NULL, "ATM2L3 OK");
    sm_hayes_speaker(h, &m, &l);
    check(m == 2 && l == 3, "speaker M2 L3");
    type(h, "ATM4\r");
    check(strstr(dte, "ERROR") != NULL, "ATM4 is an error");

    /* two stored profiles */
    type(h, "ATS0=2S30=7&W0\r");
    check(strstr(dte, "OK") != NULL && saves == 1, "&W0 saves");
    type(h, "ATS0=5M0&W1\r");
    check(saves == 2, "&W1 saves");
    type(h, "ATZ0\r");
    check(reg(h, 0) == 2 && reg(h, 30) == 7, "Z0 loads profile 0");
    sm_hayes_speaker(h, &m, &l);
    check(m == 2, "profile 0 kept M2");
    type(h, "ATZ1\r");
    check(reg(h, 0) == 5, "Z1 loads profile 1");
    sm_hayes_speaker(h, &m, &l);
    check(m == 0, "profile 1 kept M0");
    type(h, "ATZ2\r");
    check(strstr(dte, "ERROR") != NULL, "Z2 is an error");

    /* &Y picks what a plain ATZ and power-on load */
    type(h, "AT&Y1\r");
    check(saves == 3 && sm_hayes_power_on(h) == 1, "&Y1");
    type(h, "ATS0=9\r");
    type(h, "ATZ\r");
    check(reg(h, 0) == 5, "ATZ loads the &Y profile");
    type(h, "AT&Y0Z\r");
    check(reg(h, 0) == 2, "&Y0 then ATZ");

    /* &V shows the active and both stored profiles */
    type(h, "AT&V\r");
    check(strstr(dte, "ACTIVE PROFILE:") && strstr(dte, "STORED PROFILE 0 (&Y0):") &&
          strstr(dte, "STORED PROFILE 1:") && strstr(dte, "S30:007") && strstr(dte, "OK"), "&V");

    /* the text an application keeps, read back into another modem */
    check(sm_hayes_profile_get(h, 0, t0, sizeof t0) == 0, "get profile 0");
    check(sm_hayes_profile_get(h, 1, t1, sizeof t1) == 0, "get profile 1");
    check(strstr(t0, "S0=2") && strstr(t0, "S30=7") && strstr(t0, "M2") && !strstr(t0, "S2="), "profile 0 text");
    check(sm_hayes_profile_get(h, 0, t0, 8) == -1, "a short buffer is refused");
    sm_hayes_profile_get(h, 0, t0, sizeof t0);
    h2 = sm_hayes_new(&io, NULL);
    check(sm_hayes_profile_set(h2, 0, t0) == 0 && sm_hayes_profile_set(h2, 1, t1) == 0, "set profiles");
    sm_hayes_set_power_on(h2, 1);
    sm_hayes_reset(h2);
    check(reg(h2, 0) == 5, "reset loads the power-on profile");
    type(h2, "ATZ0\r");
    check(reg(h2, 0) == 2 && reg(h2, 30) == 7, "profile 0 came across");
    check(sm_hayes_profile_set(h2, 0, "S0=1DT555") == -1, "a profile cannot dial");
    check(sm_hayes_profile_set(h2, 0, "Q9") == -1, "a bad profile is refused");
    check(sm_hayes_profile_set(h2, 0, "ATE0") == 0, "a leading AT is fine");
    clear();
    sm_hayes_profile_set(h2, 0, "E0V0");
    check(ndte == 0, "loading says nothing to the DTE");

    /* &K flow control, kept in a profile */
    sm_hayes_reset(h2);
    type(h2, "AT&F\r");
    check(sm_hayes_flow(h2) == 3, "factory &K3");
    type(h2, "AT&K4\r");
    check(strstr(dte, "OK") && sm_hayes_flow(h2) == 4, "&K4");
    type(h2, "AT&K2\r");
    check(strstr(dte, "ERROR") && sm_hayes_flow(h2) == 4, "&K2 is an error");
    type(h2, "AT&K0&W0\r");
    sm_hayes_profile_get(h2, 0, t0, sizeof t0);
    check(strstr(t0, "&K0") != NULL, "&K in the profile text");
    type(h2, "AT&K3Z0\r");
    check(sm_hayes_flow(h2) == 0, "&K comes back with the profile");

    /* S registers for the application */
    type(h2, "AT&FS11=70S8=3\r");
    check(sm_hayes_sreg(h2, 11) == 70 && sm_hayes_sreg(h2, 8) == 3, "sm_hayes_sreg reads S8 and S11");
    check(sm_hayes_sreg(h2, 99) == -1 && sm_hayes_sreg(h2, -1) == -1, "no such register");

    /* W: what CONNECT reports, with and without a locked serial rate */
    sm_hayes_free(h2);
    io.dial = dial;
    h2 = sm_hayes_new(&io, NULL);
    type(h2, "ATDT1\r");
    clear(); sm_hayes_data_up(h2, 2400);
    check(strstr(dte, "CONNECT 2400") != NULL, "W2 with no locked rate: the line rate");
    sm_hayes_dtr(h2, 0); sm_hayes_dtr(h2, 1);
    sm_hayes_set_dte_rate(h2, 38400);
    type(h2, "ATW0DT1\r");
    clear(); sm_hayes_data_up(h2, 2400);
    check(strstr(dte, "CONNECT 38400") != NULL, "W0: the serial rate");
    sm_hayes_dtr(h2, 0); sm_hayes_dtr(h2, 1);
    type(h2, "ATW1DT1\r");
    clear(); sm_hayes_data_up(h2, 2400);
    check(strstr(dte, "CARRIER 2400") && strstr(dte, "PROTOCOL: NONE") && strstr(dte, "CONNECT 38400"), "W1: carrier, protocol, serial rate");
    sm_hayes_dtr(h2, 0); sm_hayes_dtr(h2, 1);
    type(h2, "ATW2DT1\r");
    clear(); sm_hayes_data_up(h2, 2400);
    check(strstr(dte, "CONNECT 2400") && !strstr(dte, "CARRIER"), "W2: the line rate");
    sm_hayes_dtr(h2, 0); sm_hayes_dtr(h2, 1);
    type(h2, "ATW3\r");
    check(strstr(dte, "ERROR") != NULL, "W3 is an error");

    sm_hayes_free(h2);
    sm_hayes_free(h);
    if (!fails) printf("hprof: all passed\n");
    return fails != 0;
}
