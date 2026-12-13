/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * Data calls through the AT layer: a line that is already a byte stream, so
 * no modem runs.  Dial and answer, payload both ways, the +++ escape, ATO,
 * hang-up from either end, S7, a key that aborts a call being set up (but not
 * the LF after the dial command's CR), and DTR.
 */
#include <stdio.h>
#include <string.h>
#include "synthmdm.h"

static char dte[4096];      /* what the DTE saw */
static int ndte;
static char line[4096];     /* what went down the line */
static int nline;
static int dials, answers, hangups, line_room = 4096;
static int answer_with = SM_LINE_DATA;
static int fails;

static int on_dial(void *ctx, const char *number) { (void)ctx; (void)number; dials++; return SM_LINE_RINGING; }
static int on_answer(void *ctx) { (void)ctx; answers++; return answer_with; }
static void on_hangup(void *ctx) { (void)ctx; hangups++; }
static void to_dte(void *ctx, const sm_u8 *d, sm_i32 n)
{
    (void)ctx;
    if (ndte + n < (int)sizeof dte) { memcpy(dte + ndte, d, (size_t)n); ndte += (int)n; dte[ndte] = 0; }
}
static sm_i32 to_line(void *ctx, const sm_u8 *d, sm_i32 n)
{
    (void)ctx;
    if (n > line_room) n = line_room;
    if (nline + n < (int)sizeof line) { memcpy(line + nline, d, (size_t)n); nline += (int)n; line[nline] = 0; }
    line_room -= (int)n;
    return n;
}

static void check(int ok, const char *what)
{
    if (!ok) { printf("FAIL: %s\n  dte: [%s]\n  line: [%s]\n", what, dte, line); fails++; }
}
static void clear(void) { ndte = nline = 0; dte[0] = line[0] = 0; }
static void type(sm_hayes *h, const char *s) { sm_hayes_from_dte(h, (const sm_u8 *)s, (sm_i32)strlen(s)); }
/* time passes off hook as audio blocks, as an application drives it */
static void run_ms(sm_hayes *h, int ms)
{
    float blk[SM_BLOCK];
    int t;
    for (t = 0; t < ms; t += 20) {
        if (sm_hayes_offhook(h)) { sm_hayes_tx(h, blk, SM_BLOCK); sm_hayes_rx(h, blk, SM_BLOCK); }
        else sm_hayes_tick(h, 20);
    }
}

int main(void)
{
    sm_hayes_io io;
    sm_hayes *h;

    memset(&io, 0, sizeof io);
    io.dial = on_dial; io.answer = on_answer; io.hangup = on_hangup; io.to_dte = to_dte; io.to_line = to_line;
    h = sm_hayes_new(&io, NULL);

    /* dial, and the application connects it */
    type(h, "ATDT bbs.example.com\r");
    check(dials == 1 && sm_hayes_offhook(h) && !sm_hayes_online(h), "dial waits for the line");
    clear();
    sm_hayes_data_up(h, 38400);
    check(strstr(dte, "CONNECT 38400") != NULL, "CONNECT with the given rate");
    check(sm_hayes_online(h) && sm_hayes_data_call(h) && sm_hayes_dcd(h) && !sm_hayes_modem(h), "online, no modem");

    /* payload both ways */
    clear();
    type(h, "hello");
    check(!strcmp(line, "hello"), "DTE payload reaches the line at once");
    sm_hayes_from_line(h, (const sm_u8 *)"welcome", 7);
    check(!strcmp(dte, "welcome"), "line payload reaches the DTE");

    /* a full line: the rest waits in the queue, then drains */
    clear();
    line_room = 3;
    type(h, "abcdef");
    check(!strcmp(line, "abc") && sm_hayes_dte_room(h) < 4096, "queue holds what the line refused");
    line_room = 4096;
    run_ms(h, 20);
    check(!strcmp(line, "abcdef") && sm_hayes_dte_room(h) == 4096, "queue drains");

    /* +++ with guard times, ATO back, then hang up */
    run_ms(h, 1200);
    clear();
    type(h, "+++");
    run_ms(h, 1200);
    check(strstr(dte, "OK") != NULL && !sm_hayes_online(h) && sm_hayes_offhook(h), "escape to command mode");
    clear();
    sm_hayes_from_line(h, (const sm_u8 *)"lost", 4);
    check(ndte == 0, "online command mode discards line data");
    type(h, "ATO1\r");
    check(strstr(dte, "ERROR") != NULL, "ATO1 (retrain) is an error on a data call");
    clear();
    type(h, "ATO\r");
    check(strstr(dte, "CONNECT 38400") != NULL && sm_hayes_online(h), "ATO returns online");
    run_ms(h, 1200);
    type(h, "+++");
    run_ms(h, 1200);
    clear();
    type(h, "ATH\r");
    check(hangups == 1 && !sm_hayes_offhook(h) && !sm_hayes_data_call(h) && strstr(dte, "OK"), "ATH hangs up");

    /* far end hangs up */
    type(h, "ATD1\r");
    sm_hayes_data_up(h, 0);
    check(strstr(dte, "CONNECT\r") != NULL, "rate 0: plain CONNECT");
    clear();
    sm_hayes_line_dropped(h);
    check(strstr(dte, "NO CARRIER") != NULL && hangups == 2 && !sm_hayes_offhook(h), "far end hang-up");

    /* incoming data call: RING, auto-answer, connect */
    clear();
    type(h, "ATS0=1\r");
    sm_hayes_ring(h);
    check(answers == 1 && sm_hayes_offhook(h) && !sm_hayes_online(h) && !sm_hayes_modem(h), "auto-answer a data call");
    sm_hayes_data_up(h, 9600);
    check(strstr(dte, "RING") && strstr(dte, "CONNECT 9600") && sm_hayes_online(h), "answered data call connects");
    sm_hayes_line_dropped(h);

    /* S7: a data call that never connects */
    clear();
    type(h, "ATS7=2D2\r");
    run_ms(h, 2100);
    check(strstr(dte, "NO CARRIER") != NULL && !sm_hayes_offhook(h), "S7 gives up");

    /* the LF after the dial command's CR does not abort it */
    clear();
    type(h, "ATD3\r\n");
    check(sm_hayes_offhook(h) && !strstr(dte, "NO CARRIER"), "LF after CR does not abort");
    sm_hayes_data_up(h, 1200);
    check(strstr(dte, "CONNECT 1200") != NULL && sm_hayes_online(h), "dialled with CR LF connects");
    sm_hayes_line_dropped(h);

    /* a key aborts a call still being set up; sm_hayes_data_up after is ignored */
    clear();
    type(h, "ATD3\r");
    type(h, "x");
    sm_hayes_data_up(h, 1200);
    check(strstr(dte, "NO CARRIER") && !strstr(dte, "CONNECT") && !sm_hayes_offhook(h), "key aborts");

    /* DTR: &D2 hangs up, &D1 goes to command mode, no auto-answer while off */
    clear();
    type(h, "ATD4\r");
    sm_hayes_data_up(h, 2400);
    sm_hayes_dtr(h, 0);
    check(strstr(dte, "NO CARRIER") && !sm_hayes_offhook(h), "&D2: DTR drop hangs up");
    sm_hayes_dtr(h, 1);
    clear();
    type(h, "AT&D1D5\r");
    sm_hayes_data_up(h, 2400);
    sm_hayes_dtr(h, 0);
    check(sm_hayes_offhook(h) && !sm_hayes_online(h) && strstr(dte, "OK"), "&D1: DTR drop to command mode");
    sm_hayes_dtr(h, 1);
    type(h, "ATH&D2\r");
    sm_hayes_dtr(h, 0);
    answers = 0;
    clear();
    sm_hayes_ring(h);
    check(answers == 0 && !sm_hayes_offhook(h) && strstr(dte, "RING"), "no auto-answer with DTR off");
    sm_hayes_dtr(h, 1);
    sm_hayes_line_dropped(h);
    type(h, "ATS0=0\r");

    /* an audio answer still starts the modem */
    answer_with = 1;
    type(h, "ATA\r");
    check(sm_hayes_modem(h) != NULL && !sm_hayes_data_call(h), "audio answer starts the modem");
    type(h, "ATH\r");

    sm_hayes_free(h);
    printf(fails ? "hdata: %d FAILED\n" : "hdata: all passed\n", fails);
    return fails ? 1 : 0;
}
