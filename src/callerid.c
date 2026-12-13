/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Caller ID values (see callerid.h).
 */
#include <ctype.h>
#include <stdio.h>
#include <string.h>
#include "callerid.h"

static int dial_char(int c) { return isdigit(c) || c == '*' || c == '#'; }
static int sep_char(int c) { return c == '-' || c == ' ' || c == '.' || c == '(' || c == ')'; }   /* written for people */

int sm2_cid_number_ok(const char *v)
{
    int n = 0;
    if (!v[0] || !strcmp(v, "P")) return 0;
    while (*v == ' ') v++;
    if (*v == '+') v++;
    for (; *v; v++) {
        if (dial_char((unsigned char)*v)) n++;
        else if (!sep_char((unsigned char)*v)) return -1;
    }
    return n > 0 && n <= SM2_CID_NUMBER_MAX - 1 ? 0 : -1;
}

int sm2_cid_name_ok(const char *v)
{
    int n = 0;
    for (; *v; v++, n++) if ((unsigned char)*v < 0x20 || (unsigned char)*v > 0x7E || *v == '"' || *v == '\\') return -1;
    return n <= SM2_CID_NAME_MAX ? 0 : -1;
}

void sm2_cid_number_from(char *out, int len, const char *v)
{
    int n = 0;
    out[0] = 0;
    if (!v || len < 2) return;
    while (*v == ' ') v++;
    if (*v == '+' && n < len - 1) out[n++] = *v++;
    for (; *v && n < len - 1 && n < SM2_CID_NUMBER_MAX; v++) {
        if (dial_char((unsigned char)*v)) out[n++] = *v;
        else if (sep_char((unsigned char)*v)) continue;
        else { n = 0; break; }                    /* a name, not a number */
    }
    out[n] = 0;
    if (!strcmp(out, "+")) out[0] = 0;
}

void sm2_cid_name_from(char *out, int len, const char *v)
{
    int n = 0;
    out[0] = 0;
    if (!v || len < 2) return;
    while (*v == ' ') v++;
    for (; *v && n < len - 1 && n < SM2_CID_NAME_MAX; v++)
        if ((unsigned char)*v >= 0x20 && (unsigned char)*v <= 0x7E && *v != '"' && *v != '\\') out[n++] = *v;
    while (n && out[n - 1] == ' ') n--;
    out[n] = 0;
}
