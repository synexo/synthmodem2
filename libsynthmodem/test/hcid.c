/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * Caller ID through the AT layer: +VCID and #CID, the text form and the
 * MDMF message, withheld numbers, and the setting kept in a profile.
 */
#include <stdio.h>
#include <string.h>
#include "synthmdm.h"

static char dte[2048];
static int ndte, fails;

static void to_dte(void *ctx, const sm_u8 *d, sm_i32 n)
{
    (void)ctx;
    if (ndte + n < (int)sizeof dte) { memcpy(dte + ndte, d, (size_t)n); ndte += (int)n; dte[ndte] = 0; }
}
static void check(int ok, const char *what)
{
    if (!ok) { printf("FAIL: %s\n  dte: [%s]\n", what, dte); fails++; }
}
static int on_dial(void *ctx, const char *number) { (void)ctx; (void)number; return SM_LINE_RINGING; }
static void clear(void) { ndte = 0; dte[0] = 0; }
static void type(sm_hayes *h, const char *s) { sm_hayes_from_dte(h, (const sm_u8 *)s, (sm_i32)strlen(s)); }

int main(void)
{
    sm_hayes_io io;
    sm_hayes *h;
    char prof[SM_HAYES_PROFILE_MAX];

    memset(&io, 0, sizeof io);
    io.to_dte = to_dte;
    io.dial = on_dial;
    h = sm_hayes_new(&io, NULL);

    /* off by default: a ring, and nothing more */
    clear();
    sm_hayes_ring(h);
    sm_hayes_caller_id(h, "5551234", "JOHN DOE", 12, 13, 19, 45);
    check(strstr(dte, "RING") && !strstr(dte, "NMBR"), "no caller ID until it is asked for");
    type(h, "ATH\r");

    /* the text form */
    type(h, "AT+VCID=1\r");
    clear();
    type(h, "AT+VCID?\r");
    check(strstr(dte, "+VCID: 1") != NULL, "+VCID? reads it back");
    clear();
    sm_hayes_ring(h);
    sm_hayes_caller_id(h, "5551234", "JOHN DOE", 12, 13, 19, 45);
    check(strstr(dte, "RING\r\n\r\nDATE = 1213\r\nTIME = 1945\r\nNMBR = 5551234\r\nNAME = JOHN DOE\r\n") != NULL,
          "the Rockwell text form");
    clear();
    sm_hayes_caller_id(h, "", NULL, 1, 2, 3, 4);
    check(strstr(dte, "NMBR = O\r\n") && !strstr(dte, "NAME"), "no number is O, no name no line");
    clear();
    sm_hayes_caller_id(h, "P", "P", 1, 2, 3, 4);
    check(strstr(dte, "NMBR = P\r\nNAME = P\r\n") != NULL, "withheld");
    clear();
    sm_hayes_caller_id(h, "555\r\n1234", "A VERY LONG NAME INDEED", 1, 2, 3, 4);
    check(strstr(dte, "NMBR = 5551234\r\n") && strstr(dte, "NAME = A VERY LONG NAM\r\n"), "cleaned and cut to 15");

    /* the MDMF message, checksum included: 80 len 01 08 MMDDHHMM 02 n number 07 n name sum */
    type(h, "AT#CID=2\r");
    clear();
    sm_hayes_caller_id(h, "5551234", "JOE", 12, 13, 19, 45);
    check(strstr(dte, "\r\n801801083132313331393435020735353531323334070" "34A4F45") != NULL, "MDMF hex");
    {
        /* the checksum makes the whole message sum to 0 mod 256 */
        const char *p = strstr(dte, "8018");
        unsigned sum = 0;
        int k;
        for (k = 0; p && p[k] && p[k + 1] && p[k] != '\r'; k += 2) {
            unsigned v = 0;
            sscanf(p + k, "%2x", &v);
            sum += v;
        }
        check(p && (sum & 0xFF) == 0, "MDMF checksum");
    }
    clear();
    sm_hayes_caller_id(h, "P", "O", 12, 13, 19, 45);
    check(strstr(dte, "04015008014F") != NULL, "absence parameters 04 and 08");
    clear();
    type(h, "AT#CID?\r");
    check(strstr(dte, "#CID: 2") != NULL, "#CID? reads it back");
    clear();
    type(h, "AT+VCID=3\r");
    check(strstr(dte, "ERROR") != NULL, "+VCID=3 is an error");

    /* kept in a profile, and only when set */
    type(h, "AT+VCID=1\r");
    sm_hayes_profile_get(h, -1, prof, sizeof prof);
    check(strstr(prof, ";+VCID=1") != NULL, "in the active profile's text");
    type(h, "AT&W0\r");
    type(h, "AT&F\r");
    sm_hayes_profile_get(h, -1, prof, sizeof prof);
    check(strstr(prof, "VCID") == NULL, "factory: off, and not in the text");
    type(h, "ATZ0\r");
    clear();
    type(h, "AT+VCID?\r");
    check(strstr(dte, "+VCID: 1") != NULL, "ATZ brings it back");

    /* off hook: nothing */
    type(h, "ATDT5550000\r");
    check(sm_hayes_offhook(h), "dialling is off hook");
    clear();
    sm_hayes_caller_id(h, "5551234", NULL, 12, 13, 19, 45);
    check(!strstr(dte, "NMBR"), "nothing off hook");

    sm_hayes_free(h);
    if (fails) { printf("hcid: %d failed\n", fails); return 1; }
    printf("hcid: all passed\n");
    return 0;
}
