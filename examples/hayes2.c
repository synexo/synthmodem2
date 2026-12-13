/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * hayes2: two AT-command modems in one process, with the application doing
 * what a telephone exchange would: ringing the called modem, telling the
 * caller when it answered, carrying the audio between them.  Modem B is set
 * to auto-answer (ATS0=1); modem A dials it, then each side sends a line.
 * The DTE output of both is printed, so the run reads like two terminals.
 *
 *   hayes2 [CARRIER]        CARRIER: an AT+MS name, e.g. V34 (default), V22B, V90
 */
#include <stdio.h>
#include <string.h>
#include "synthmdm.h"

typedef struct port { char name; sm_hayes *h; struct port *other; char seen[4096]; int nseen; } port;
static port P[2];
static int ringing = -1, line_up;

/* ---- the sm_hayes_io callbacks: the "exchange" ---- */
static int on_dial(void *ctx, const char *number)
{
    port *p = (port *)ctx;
    printf("\n{%c dials %s}", p->name, number);
    ringing = (int)(p->other - P);
    sm_hayes_ring(p->other->h);          /* first ring now; the main loop repeats it */
    return SM_LINE_RINGING;              /* we call sm_hayes_line_up() when B answers */
}

static int on_answer(void *ctx)
{
    port *p = (port *)ctx;
    if (ringing == (int)(p - P)) { ringing = -1; line_up = 1; sm_hayes_line_up(p->other->h); }
    return 1;
}

static void on_hangup(void *ctx)
{
    port *p = (port *)ctx;
    if (line_up) { line_up = 0; sm_hayes_line_dropped(p->other->h); }
    if (ringing == (int)(p->other - P)) { ringing = -1; sm_hayes_line_dropped(p->other->h); }
}

static void to_dte(void *ctx, const sm_u8 *d, sm_i32 n)
{
    port *p = (port *)ctx;
    sm_i32 i;
    for (i = 0; i < n; i++) {
        if (d[i] == '\r') continue;
        if (d[i] == '\n') { printf("\n"); continue; }
        if (p->nseen == 0 || p->seen[p->nseen - 1] == '\n') printf("[%c] ", p->name);
        putchar(d[i]);
        if (p->nseen < (int)sizeof p->seen - 1) p->seen[p->nseen++] = (char)d[i];
    }
    if (n && p->nseen < (int)sizeof p->seen - 1 && d[n - 1] == '\n') p->seen[p->nseen++] = '\n';
    p->seen[p->nseen] = 0;
}

/* type at a modem; its screen is cleared first, so run_until sees only what follows */
static void type(port *p, const char *s)
{
    p->nseen = 0; p->seen[0] = 0;
    sm_hayes_from_dte(p->h, (const sm_u8 *)s, (sm_i32)strlen(s));
}

/* one 20 ms block of line time for both modems */
static void step(long *ms)
{
    static float out[2][SM_BLOCK], in[SM_BLOCK];
    int k, i;
    if (ringing >= 0 && *ms % 6000 == 0) sm_hayes_ring(P[ringing].h);   /* a ring every 6 s */
    for (k = 0; k < 2; k++) {
        if (sm_hayes_offhook(P[k].h)) sm_hayes_tx(P[k].h, out[k], SM_BLOCK);
        else { memset(out[k], 0, sizeof out[k]); sm_hayes_tick(P[k].h, 20); }   /* on hook: just time */
    }
    for (k = 0; k < 2; k++) if (sm_hayes_offhook(P[k].h)) {
        for (i = 0; i < SM_BLOCK; i++) in[i] = line_up ? out[1 - k][i] : 0.0f;
        sm_hayes_rx(P[k].h, in, SM_BLOCK);
    }
    *ms += 20;
}

static int run_until(port *p, const char *text, long *ms, long limit_ms)
{
    long end = *ms + limit_ms;
    while (*ms < end) { if (strstr(p->seen, text)) return 1; step(ms); }
    return 0;
}

int main(int argc, char **argv)
{
    sm_hayes_io io;
    char cmd[64];
    long ms = 0;
    int ok;
    memset(&io, 0, sizeof io);
    io.dial = on_dial; io.answer = on_answer; io.hangup = on_hangup; io.to_dte = to_dte;
    P[0].name = 'A'; P[1].name = 'B';
    P[0].other = &P[1]; P[1].other = &P[0];
    P[0].h = sm_hayes_new(&io, &P[0]);
    P[1].h = sm_hayes_new(&io, &P[1]);

    sprintf(cmd, "AT+MS=%.20s\r", argc > 1 ? argv[1] : "V34");
    type(&P[1], "ATS0=1\r");                     /* B answers on the first ring */
    type(&P[0], cmd);                            /* A picks the carrier ...      */
    type(&P[0], "ATDT5551234\r");                /* ... and dials                */

    ok = run_until(&P[0], "CONNECT", &ms, 60000) && run_until(&P[1], "CONNECT", &ms, 5000);
    if (ok) {
        type(&P[0], "hello from A\r\n");         /* online: bytes go down the line */
        type(&P[1], "hello from B\r\n");
        ok = run_until(&P[1], "hello from A", &ms, 10000) && run_until(&P[0], "hello from B", &ms, 10000);
    }
    if (ok) {                                    /* escape, hang up: B sees NO CARRIER */
        long t;
        for (t = 0; t < 1200; t += 20) step(&ms);
        type(&P[0], "+++");
        ok = run_until(&P[0], "OK", &ms, 5000);
        type(&P[0], "ATH\r");
        ok = ok && run_until(&P[1], "NO CARRIER", &ms, 10000);
    }
    printf("\n%s after %.2f s of line time\n", ok ? "done" : "FAILED", ms / 1000.0);
    sm_hayes_free(P[0].h);
    sm_hayes_free(P[1].h);
    return ok ? 0 : 1;
}
