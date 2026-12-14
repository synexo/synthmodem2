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
#include "harness.h"

int main(void)
{
    static harness h;
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_exchange *x;
    char err[200];

    sm2_log_init(getenv("V") ? SM_LOG_INFO : SM_LOG_WARN);
    sm2_cfg_load_string(c, "[phonebook]\n5551234 = echo\n2 = sip:bbs@nowhere.invalid\n", "t", err, sizeof err);
    pb = sm2_phonebook_new(c, err, sizeof err);
    CHECK(pb != NULL);
    if (!pb) return TEST_DONE();

    h.loop = sm2_loop_new(1);
    x = sm2_exchange_new(h.loop, pb, c, err, sizeof err);
    CHECK(x != NULL);
    if (!x) return TEST_DONE();
    h.port = sm2_port_new(x, "test", c, NULL, err, sizeof err);
    h_attach(&h, h.loop, h.port);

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

    /* A SIP host that does not exist, and a number that is nowhere. */
    CHECK(run_until(&h, "ATDT2\r", "NO", 5));
    CHECK(!sm2_port_offhook(h.port));
    CHECK(run_until(&h, "ATDTnowhere\r", "NO", 5));
    CHECK(!sm2_port_offhook(h.port));

    /* The default rate list: V.90 against the local answering modem. */
    CHECK(run_until(&h, "AT&F\r", "OK", 2));
    CHECK(run_until(&h, "ATDTecho\r", "CONNECT", 40));

    sm2_port_free(h.port);
    sm2_exchange_free(x);
    sm2_loop_free(h.loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);
    return TEST_DONE();
}
