/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Peer lines: exchanges, as separate instances would be, on one loop in
 * virtual time, joined by real TCP connections on this machine.  A's
 * phonebook sends numbers to several B machines; each B's peer line rings
 * its own target, whatever number A dialled, as a phone line would:
 *   - a B with no target answers with the gateway's menu;
 *   - a port on A dials the B whose line rings the echo;
 *   - the far side's busy pool comes back as BUSY;
 *   - a port on A calls a BBS port on B: data both ways, B hangs up;
 *   - a B whose target leads nowhere, and a B that is not there: NO CARRIER;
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

enum { B_ECHO, B_BBS, B_QUIET, B_NOWHERE, B_MENU, NB };
static sm2_exchange *XB[NB];
static sm2_cfg *CB[NB];
static sm2_phonebook *PB[NB];

/* One machine B: a peer line on a port of its own that rings target. */
static int mkb(sm2_loop *loop, int i, const char *target, const char *rest)
{
    char conf[512], err[300];
    snprintf(conf, sizeof conf, "[peer]\nlisten = 127.0.0.1:0\n%s%s%s", target ? "target = " : "",
             target ? target : "", target ? "\n" : "");
    snprintf(conf + strlen(conf), sizeof conf - strlen(conf), "%s", rest);
    CB[i] = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(CB[i], conf, "b", err, sizeof err) == 0);
    PB[i] = sm2_phonebook_new(CB[i], err, sizeof err);
    XB[i] = sm2_exchange_new(loop, PB[i], CB[i], err, sizeof err);
    if (!XB[i]) { fprintf(stderr, "%s\n", err); exit(1); }
    return sm2_exchange_peer_port(XB[i]);
}

static int idle(sm2_exchange *xa)
{
    int i;
    wait_ms(&H[0], 300);
    if (sm2_exchange_ncalls(xa)) return 0;
    for (i = 0; i < NB; i++)
        if (sm2_exchange_ncalls(XB[i])) return 0;
    return 1;
}

int main(void)
{
    sm2_cfg *ca = sm2_cfg_new();
    sm2_phonebook *pa;
    sm2_exchange *xa;
    sm2_loop *loop;
    sm2_port *a, *a2, *da, *bbs, *quiet;
    char err[300], conf[1024];
    int port[NB], i;

    sm2_plat_init();
    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);
    loop = sm2_loop_new(1);

    /* ---- the B machines: each peer line rings one thing ---- */
    port[B_ECHO] = mkb(loop, B_ECHO, "echo", "[service echo]\nnodes = 1\n");
    port[B_BBS] = mkb(loop, B_BBS, "port:bbs", "[port bbs]\ninit = S0=1+MS=V22B\n");
    port[B_QUIET] = mkb(loop, B_QUIET, "port:quiet", "[port quiet]\ninit = +VCID=1;+MS=V22B\n");
    port[B_NOWHERE] = mkb(loop, B_NOWHERE, "port:nobody", "");
    port[B_MENU] = mkb(loop, B_MENU, NULL, "");
    for (i = 0; i < NB; i++) CHECK(port[i] > 0);

    /* ---- machine A: its numbers go to the B machines ---- */
    snprintf(conf, sizeof conf,
        "[phonebook]\n"
        "5551234 = peer:127.0.0.1:%d\n"
        "2 = peer:127.0.0.1:%d\n"
        "3 = peer:127.0.0.1:%d\n"
        "4 = peer:127.0.0.1:1\n"
        "6 = peer:127.0.0.1:%d\n"
        "0 = peer:127.0.0.1:%d\n"
        "[port a]\ninit = +MS=V22B\n"
        "[port a2]\ninit = +MS=V22B\ncaller_number = 5550199\ncaller_name = OTHER MACHINE\n"
        "[port da]\nbypass = yes\n",
        port[B_ECHO], port[B_BBS], port[B_NOWHERE], port[B_QUIET], port[B_MENU]);
    CHECK(sm2_cfg_load_string(ca, conf, "a", err, sizeof err) == 0);
    pa = sm2_phonebook_new(ca, err, sizeof err);
    xa = sm2_exchange_new(loop, pa, ca, err, sizeof err);
    CHECK(xa != NULL);
    if (!xa) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    CHECK(sm2_exchange_peer_port(xa) == -1);

    a = mkport(xa, ca, 0, "a");
    a2 = mkport(xa, ca, 1, "a2");
    bbs = mkport(XB[B_BBS], CB[B_BBS], 2, "bbs");
    da = mkport(xa, ca, 3, "da");
    quiet = mkport(XB[B_QUIET], CB[B_QUIET], 4, "quiet");

    /* ---- a line with no target: the gateway's menu, whatever was dialled ---- */
    CHECK(run_until(&H[0], "ATDT0\r", "CONNECT 2400", 40));
    CHECK(run_until(&H[0], NULL, "CONNECT> ", 15));
    CHECK(sm2_exchange_ncalls(XB[B_MENU]) == 1);
    type(0, "quit\r");
    CHECK(run_until(&H[0], NULL, "NO CARRIER", 15));
    CHECK(idle(xa));

    /* ---- A's port calls B's echo, across the line ---- */
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 2400", 40));
    CHECK(sm2_exchange_ncalls(xa) == 1 && sm2_exchange_ncalls(XB[B_ECHO]) == 1);
    type(0, "over the wire");
    CHECK(run_until(&H[0], NULL, "over the wire", 10));
    /* B's echo pool (one node) is in use: the next caller hears BUSY */
    CHECK(run_until(&H[1], "ATDT5551234\r", "BUSY", 15));
    hang_up(0);
    CHECK(idle(xa));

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
    CHECK(idle(xa));

    /* ---- caller ID across the line ---- */
    h_clear(&H[1]); h_clear(&H[4]);
    type(1, "ATDT6\r");
    CHECK(run_until(&H[4], NULL, "NAME = ", 20));
    CHECK(seen(4, "NMBR = 5550199\r\nNAME = OTHER MACHINE\r\n"));
    type(4, "ATA\r");
    CHECK(run_both(1, "CONNECT 2400", 4, "CONNECT 2400", 40));
    hang_up(1);
    CHECK(idle(xa));
    CHECK(run_until(&H[4], "ATH\r", "OK", 5));

    /* ---- numbers that go nowhere ---- */
    CHECK(run_until(&H[0], "ATDT3\r", "NO CARRIER", 15));        /* that B rings a port it lacks */
    CHECK(run_until(&H[0], "ATDT4\r", "NO CARRIER", 15));        /* nobody on port 1 */
    CHECK(run_until(&H[3], "ATDT5551234\r", "NO CARRIER", 5));   /* bypass: no audio to carry */
    CHECK(idle(xa));

    /* ---- faster modems across the line's delay ---- */
    CHECK(run_until(&H[0], "AT+MS=V90\r", "OK", 2));
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 5", 40));   /* V.90 downstream */
    type(0, "digital line");
    CHECK(run_until(&H[0], NULL, "digital line", 10));
    hang_up(0);
    CHECK(idle(xa));
    CHECK(run_until(&H[0], "AT+MS=V34\r", "OK", 2));
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 3", 40));   /* 31200 or 33600 */
    type(0, "at full speed");
    CHECK(run_until(&H[0], NULL, "at full speed", 10));
    hang_up(0);
    CHECK(idle(xa));
    CHECK(run_until(&H[0], "AT+MS=V32B\r", "OK", 2));
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 14400", 40));
    type(0, "quickly now");
    CHECK(run_until(&H[0], NULL, "quickly now", 10));
    hang_up(0);
    CHECK(idle(xa));

    sm2_port_free(a);
    sm2_port_free(a2);
    sm2_port_free(da);
    sm2_port_free(bbs);
    sm2_port_free(quiet);
    sm2_exchange_free(xa);
    for (i = 0; i < NB; i++) sm2_exchange_free(XB[i]);
    sm2_loop_free(loop);
    sm2_phonebook_free(pa);
    for (i = 0; i < NB; i++) { sm2_phonebook_free(PB[i]); sm2_cfg_free(CB[i]); }
    sm2_cfg_free(ca);
    sm2_plat_done();
    return TEST_DONE();
}
