/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Peer lines: two exchanges, as two instances would be, on one loop in
 * virtual time, joined by a real TCP connection on this machine:
 *   - a port on A dials a number A sends to B, where the echo answers;
 *   - the far side's busy pool comes back as BUSY;
 *   - a port on A calls a BBS port on B: data both ways, B hangs up;
 *   - a number B does not know, and a B that is not there: NO CARRIER;
 *   - a bypass port cannot use a peer line;
 *   - faster modems (V.90, V.34, V.32bis) train across the line's delay.
 */
#include <stdlib.h>
#include <string.h>
#include "exchange.h"
#include "log.h"
#include "loop.h"
#include "phonebook.h"
#include "port.h"
#include "test.h"
#include "harness.h"

static harness H[5];

static int seen(int i, const char *s) { return strstr(H[i].seen, s) != NULL; }

typedef struct { int a, b; const char *sa, *sb; } both_t;
static int both_seen(void *ctx)
{
    both_t *w = (both_t *)ctx;
    return seen(w->a, w->sa) && seen(w->b, w->sb);
}
static int run_both(int a, const char *sa, int b, const char *sb, int secs)
{
    both_t w;
    w.a = a; w.b = b; w.sa = sa; w.sb = sb;
    if (run_cond(&H[a], both_seen, &w, secs)) return 1;
    fprintf(stderr, "wanted \"%s\" and \"%s\", saw:\n[%s]\n[%s]\n", sa, sb, H[a].seen, H[b].seen);
    return 0;
}
static void type(int i, const char *s) { sm2_port_from_dte(H[i].port, (const unsigned char *)s, (int)strlen(s)); }

static sm2_port *mkport(sm2_exchange *x, sm2_cfg *c, int i, const char *name)
{
    char err[300], sec[80];
    sm2_port *p;
    snprintf(sec, sizeof sec, "port %s", name);
    p = sm2_port_new(x, name, c, sec, err, sizeof err);
    if (!p) { fprintf(stderr, "%s\n", err); exit(1); }
    memset(&H[i], 0, sizeof H[i]);
    h_attach(&H[i], sm2_exchange_loop(x), p);
    sm2_port_init(p);
    return p;
}

static void hang_up(int i)
{
    wait_ms(&H[i], 1200);
    type(i, "+++");
    wait_ms(&H[i], 1200);
    CHECK(run_until(&H[i], "ATH\r", "OK", 5));
}

static int idle(sm2_exchange *xa, sm2_exchange *xb)
{
    wait_ms(&H[0], 300);
    return sm2_exchange_ncalls(xa) == 0 && sm2_exchange_ncalls(xb) == 0;
}

int main(void)
{
    sm2_cfg *ca = sm2_cfg_new(), *cb = sm2_cfg_new();
    sm2_phonebook *pa, *pb;
    sm2_exchange *xa, *xb;
    sm2_loop *loop;
    sm2_port *a, *a2, *da, *bbs, *quiet;
    char err[300], conf[1024];
    int port;

    sm2_plat_init();
    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);
    loop = sm2_loop_new(1);

    /* ---- machine B: takes peer calls ---- */
    CHECK(sm2_cfg_load_string(cb,
        "[peer]\nlisten = 127.0.0.1:0\n"
        "[service echo]\nnodes = 1\n"
        "[phonebook]\n5551234 = echo\n2 = port:bbs\n6 = port:quiet\n"
        "[port bbs]\ninit = S0=1+MS=V22B\n"
        "[port quiet]\ninit = +VCID=1;+MS=V22B\n", "b", err, sizeof err) == 0);
    pb = sm2_phonebook_new(cb, err, sizeof err);
    xb = sm2_exchange_new(loop, pb, cb, err, sizeof err);
    CHECK(xb != NULL);
    if (!xb) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    port = sm2_exchange_peer_port(xb);
    CHECK(port > 0);

    /* ---- machine A: its numbers go to B ---- */
    snprintf(conf, sizeof conf,
        "[phonebook]\n"
        "5551234 = peer:127.0.0.1:%d\n"
        "2 = peer:127.0.0.1:%d\n"
        "3 = peer:127.0.0.1:%d\n"
        "4 = peer:127.0.0.1:1\n"
        "6 = peer:127.0.0.1:%d\n"
        "[port a]\ninit = +MS=V22B\n"
        "[port a2]\ninit = +MS=V22B\ncaller_number = 5550199\ncaller_name = OTHER MACHINE\n"
        "[port da]\nbypass = yes\n", port, port, port, port);
    CHECK(sm2_cfg_load_string(ca, conf, "a", err, sizeof err) == 0);
    pa = sm2_phonebook_new(ca, err, sizeof err);
    xa = sm2_exchange_new(loop, pa, ca, err, sizeof err);
    CHECK(xa != NULL);
    if (!xa) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    CHECK(sm2_exchange_peer_port(xa) == -1);

    a = mkport(xa, ca, 0, "a");
    a2 = mkport(xa, ca, 1, "a2");
    bbs = mkport(xb, cb, 2, "bbs");
    da = mkport(xa, ca, 3, "da");
    quiet = mkport(xb, cb, 4, "quiet");

    /* ---- A's port calls B's echo, across the line ---- */
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 2400", 40));
    CHECK(sm2_exchange_ncalls(xa) == 1 && sm2_exchange_ncalls(xb) == 1);
    type(0, "over the wire");
    CHECK(run_until(&H[0], NULL, "over the wire", 10));
    /* B's echo pool (one node) is in use: the next caller hears BUSY */
    CHECK(run_until(&H[1], "ATDT5551234\r", "BUSY", 15));
    hang_up(0);
    CHECK(idle(xa, xb));

    /* ---- port to port across the line; B's end hangs up ---- */
    h_clear(&H[0]); h_clear(&H[2]);
    type(0, "ATDT2\r");
    CHECK(run_both(0, "CONNECT 2400", 2, "CONNECT 2400", 40));
    CHECK(seen(2, "RING"));
    type(0, "from a");
    type(2, "from the bbs");
    CHECK(run_both(0, "from the bbs", 2, "from a", 10));
    h_clear(&H[0]);
    hang_up(2);
    CHECK(run_until(&H[0], NULL, "NO CARRIER", 30));
    CHECK(!sm2_port_offhook(a));
    CHECK(idle(xa, xb));

    /* ---- caller ID across the line ---- */
    h_clear(&H[1]); h_clear(&H[4]);
    type(1, "ATDT6\r");
    CHECK(run_until(&H[4], NULL, "NAME = ", 20));
    CHECK(seen(4, "NMBR = 5550199\r\nNAME = OTHER MACHINE\r\n"));
    type(4, "ATA\r");
    CHECK(run_both(1, "CONNECT 2400", 4, "CONNECT 2400", 40));
    hang_up(1);
    CHECK(idle(xa, xb));
    CHECK(run_until(&H[4], "ATH\r", "OK", 5));

    /* ---- numbers that go nowhere ---- */
    CHECK(run_until(&H[0], "ATDT3\r", "NO CARRIER", 15));        /* B does not know 3 */
    CHECK(run_until(&H[0], "ATDT4\r", "NO CARRIER", 15));        /* nobody on port 1 */
    CHECK(run_until(&H[3], "ATDT5551234\r", "NO CARRIER", 5));   /* bypass: no audio to carry */
    CHECK(idle(xa, xb));

    /* ---- faster modems across the line's delay ---- */
    CHECK(run_until(&H[0], "AT+MS=V90\r", "OK", 2));
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 5", 40));   /* V.90 downstream */
    type(0, "digital line");
    CHECK(run_until(&H[0], NULL, "digital line", 10));
    hang_up(0);
    CHECK(idle(xa, xb));
    CHECK(run_until(&H[0], "AT+MS=V34\r", "OK", 2));
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 3", 40));   /* 31200 or 33600 */
    type(0, "at full speed");
    CHECK(run_until(&H[0], NULL, "at full speed", 10));
    hang_up(0);
    CHECK(idle(xa, xb));
    CHECK(run_until(&H[0], "AT+MS=V32B\r", "OK", 2));
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 14400", 40));
    type(0, "quickly now");
    CHECK(run_until(&H[0], NULL, "quickly now", 10));
    hang_up(0);
    CHECK(idle(xa, xb));

    sm2_port_free(a);
    sm2_port_free(a2);
    sm2_port_free(da);
    sm2_port_free(bbs);
    sm2_port_free(quiet);
    sm2_exchange_free(xa);
    sm2_exchange_free(xb);
    sm2_loop_free(loop);
    sm2_phonebook_free(pa);
    sm2_phonebook_free(pb);
    sm2_cfg_free(ca);
    sm2_cfg_free(cb);
    sm2_plat_done();
    return TEST_DONE();
}
