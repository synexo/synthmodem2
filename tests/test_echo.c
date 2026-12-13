/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A whole call through a modem port, in virtual time: dial the echo line,
 * get CONNECT, send a line and hear it back, escape, hang up.  Also a number
 * that goes nowhere.
 */
#include <stdlib.h>
#include <string.h>
#include "log.h"
#include "loop.h"
#include "phonebook.h"
#include "port.h"
#include "test.h"

typedef struct {
    sm2_loop *loop;
    sm2_port *port;
    char seen[8192];
    int nseen;
    const char *want;
    long long deadline;
    int found;
} harness;

static void capture(void *ctx, const unsigned char *d, int n)
{
    harness *h = (harness *)ctx;
    int room = (int)sizeof h->seen - 1 - h->nseen;
    if (n > room) n = room;
    memcpy(h->seen + h->nseen, d, (size_t)n);
    h->nseen += n;
    h->seen[h->nseen] = 0;
}

static void watch(void *ctx, long long now)
{
    harness *h = (harness *)ctx;
    if (strstr(h->seen, h->want)) { h->found = 1; sm2_loop_stop(h->loop); }
    else if (now >= h->deadline) sm2_loop_stop(h->loop);
}

/* Type at the modem, then run line time until `want` appears (or `secs` pass). */
static int run_until(harness *h, const char *typed, const char *want, int secs)
{
    int id;
    h->nseen = 0;
    h->seen[0] = 0;
    h->want = want;
    h->found = 0;
    h->deadline = sm2_loop_now(h->loop) + secs * 1000LL;
    if (typed) sm2_port_from_dte(h->port, (const unsigned char *)typed, (int)strlen(typed));
    id = sm2_loop_add_ticker(h->loop, 20, watch, h);
    sm2_loop_run(h->loop);
    sm2_loop_remove_ticker(h->loop, id);
    if (!h->found) fprintf(stderr, "wanted \"%s\", saw:\n%s\n", want, h->seen);
    return h->found;
}

/* Let line time pass with nothing typed (for the escape's guard times). */
static void wait_ms(harness *h, int ms)
{
    int id;
    h->want = "\x01never";
    h->deadline = sm2_loop_now(h->loop) + ms;
    id = sm2_loop_add_ticker(h->loop, 20, watch, h);
    sm2_loop_run(h->loop);
    sm2_loop_remove_ticker(h->loop, id);
}

int main(void)
{
    static harness h;
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_dte_out out;
    char err[200];

    sm2_log_init(getenv("V") ? SM_LOG_INFO : SM_LOG_WARN);
    sm2_cfg_load_string(c, "[phonebook]\n5551234 = echo\n2 = telnet:example.com\n", "t", err, sizeof err);
    pb = sm2_phonebook_new(c, err, sizeof err);
    CHECK(pb != NULL);
    if (!pb) return TEST_DONE();

    h.loop = sm2_loop_new(1);
    h.port = sm2_port_new(h.loop, "test", pb, c, NULL);
    out.write = capture;
    out.ctx = &h;
    sm2_port_set_dte(h.port, &out);

    CHECK(run_until(&h, "AT\r", "OK", 2));

    /* V.22bis keeps the call short in line time; the full rate list works too. */
    CHECK(run_until(&h, "AT+MS=V22B\r", "OK", 2));
    CHECK(run_until(&h, "ATDT 555-1234\r", "CONNECT 2400", 30));
    CHECK(sm2_port_online(h.port));
    CHECK(run_until(&h, "hello over the line\r\n", "hello over the line", 10));

    wait_ms(&h, 1200);                                   /* guard time before +++ */
    CHECK(run_until(&h, "+++", "OK", 5));
    CHECK(!sm2_port_online(h.port) && sm2_port_offhook(h.port));
    CHECK(run_until(&h, "ATH\r", "OK", 5));
    CHECK(!sm2_port_offhook(h.port));

    /* Somewhere we cannot go yet, and somewhere that is nowhere. */
    CHECK(run_until(&h, "ATDT2\r", "NO", 5));
    CHECK(!sm2_port_offhook(h.port));
    CHECK(run_until(&h, "ATDT999\r", "NO", 5));
    CHECK(!sm2_port_offhook(h.port));

    /* The default rate list: V.90 against the local answering modem. */
    CHECK(run_until(&h, "AT&F\r", "OK", 2));
    CHECK(run_until(&h, "ATDTecho\r", "CONNECT", 40));

    sm2_port_free(h.port);
    sm2_loop_free(h.loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);
    return TEST_DONE();
}
