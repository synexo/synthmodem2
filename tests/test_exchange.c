/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The exchange, in virtual time, with nothing outside the process:
 *   - two ports call the echo at once, and both connect;
 *   - with the echo's pool full, the next caller hears BUSY;
 *   - one port calls another: two emulated modems, data both ways;
 *   - a hunt group rings its first free port, then the next, then is busy;
 *   - a data call (bypass) between two ports;
 *   - a port nobody answers rings out;
 *   - a tap sees every block and the call's events;
 *   - AT&W keeps the stored profiles in a file a new port reads.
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

static harness H[4];

static int seen(int i, const char *s) { return strstr(H[i].seen, s) != NULL; }

typedef struct { int a, b; const char *sa, *sb; } both_t;
static int both_seen(void *ctx)
{
    both_t *w = (both_t *)ctx;
    return seen(w->a, w->sa) && seen(w->b, w->sb);
}
/* Run until harness a has seen sa and b has seen sb. */
static int run_both(int a, const char *sa, int b, const char *sb, int secs)
{
    both_t w;
    w.a = a; w.b = b; w.sa = sa; w.sb = sb;
    if (run_cond(&H[a], both_seen, &w, secs)) return 1;
    fprintf(stderr, "wanted \"%s\" and \"%s\", saw:\n[%s]\n[%s]\n", sa, sb, H[a].seen, H[b].seen);
    return 0;
}
static void type(int i, const char *s) { sm2_port_from_dte(H[i].port, (const unsigned char *)s, (int)strlen(s)); }

/* ---- a tap that counts ---- */
typedef struct { int blocks[2], rings, answered, ended, freed; float peak; } counts_t;
static counts_t counts;
static void t_audio(void *ctx, sm2_call *c, sm2_dir dir, float *buf, int n)
{
    counts_t *k = (counts_t *)ctx;
    int i;
    (void)c;
    k->blocks[dir]++;
    for (i = 0; i < n; i++) if (buf[i] > k->peak) k->peak = buf[i];
}
static void t_event(void *ctx, sm2_call *c, sm2_tap_event ev)
{
    counts_t *k = (counts_t *)ctx;
    (void)c;
    if (ev == SM2_TAP_RING) k->rings++;
    else if (ev == SM2_TAP_ANSWERED) k->answered++;
    else k->ended++;
}
static void t_free(void *ctx) { ((counts_t *)ctx)->freed++; }
static int tap_on;
static void add_tap(void *ctx, sm2_call *c)
{
    sm2_tap t;
    (void)ctx;
    if (!tap_on) return;
    t.audio = t_audio; t.event = t_event; t.free = t_free; t.ctx = &counts;
    sm2_call_add_tap(c, &t);
}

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

int main(void)
{
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_exchange *x;
    sm2_loop *loop;
    sm2_port *a, *b, *d, *e;
    char err[300], prof[128];
    FILE *f;

    sm2_plat_init();
    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);
    snprintf(prof, sizeof prof, "sm2test-profile.txt");
    remove(prof);
    CHECK(sm2_cfg_load_string(c,
        "[phonebook]\n"
        "1 = echo\n"
        "2 = port:b\n"
        "3 = hunt:bbs\n"
        "[service echo]\nnodes = 2\n"
        "[hunt bbs]\nports = n1, n2\n"
        "[port a]\ninit = +MS=V22B\n"
        "[port b]\ninit = +MS=V22B\nrings = 2\n"
        "[port n1]\ninit = S0=1+MS=V22B\n"
        "[port n2]\ninit = S0=1+MS=V22B\n"
        "[port da]\nbypass = yes\nspeed = 9600\n"
        "[port db]\nbypass = yes\ninit = S0=1\n"
        "[port ca]\nbypass = yes\ncaller_number = +1 555 1234\ncaller_name = ALICE\n"
        "[port cb]\nbypass = yes\ninit = +VCID=1\n"
        "[port cw]\nbypass = yes\ncaller_number = P\n"
        "[port cx]\ncaller_number = alice\n"
        "[port cy]\ncaller_name = \"quoted\"\n", "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    loop = sm2_loop_new(1);
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    CHECK(x != NULL);
    if (!x) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    sm2_exchange_on_call(x, add_tap, NULL);

    /* ---- two calls to the echo at once; the pool of two is then full ---- */
    a = mkport(x, c, 0, "a");
    b = mkport(x, c, 1, "b");
    d = mkport(x, c, 2, "n1");
    h_clear(&H[0]); h_clear(&H[1]); h_clear(&H[2]);
    type(0, "ATDT1\r");
    type(1, "ATDT1\r");
    CHECK(sm2_exchange_ncalls(x) == 0);           /* both dialling: tone and DTMF first */
    CHECK(run_both(0, "CONNECT 2400", 1, "CONNECT 2400", 40));
    CHECK(sm2_exchange_ncalls(x) == 2);
    type(2, "ATDT1\r");
    CHECK(run_until(&H[2], NULL, "BUSY", 5));
    type(0, "first");
    type(1, "second");
    CHECK(run_both(0, "first", 1, "second", 10));
    CHECK(!seen(0, "second") && !seen(1, "first"));
    wait_ms(&H[0], 1200);
    type(0, "+++"); type(1, "+++");
    wait_ms(&H[0], 1200);
    type(0, "ATH\r"); type(1, "ATH\r");
    wait_ms(&H[0], 200);
    CHECK(!sm2_port_offhook(a) && !sm2_port_offhook(b));
    wait_ms(&H[0], 100);
    CHECK(sm2_exchange_ncalls(x) == 0);

    /* ---- port to port: a calls b; both modems are emulated ---- */
    tap_on = 1;
    h_clear(&H[0]); h_clear(&H[1]);
    type(0, "ATDT2\r");
    CHECK(run_until(&H[1], NULL, "RING", 5));
    CHECK(counts.rings == 1);
    type(1, "ATA\r");
    CHECK(run_both(0, "CONNECT 2400", 1, "CONNECT 2400", 40));
    CHECK(counts.answered == 1);
    type(0, "from a");
    type(1, "from b");
    CHECK(run_both(0, "from b", 1, "from a", 10));
    CHECK(counts.blocks[SM2_TO_ANSWERER] > 100 && counts.blocks[SM2_TO_CALLER] > 100);
    CHECK(counts.peak > 0.01f);                     /* the tap heard modem audio */
    /* a third port calling b while it is in use hears BUSY */
    type(2, "ATDT2\r");
    CHECK(run_until(&H[2], NULL, "BUSY", 5));
    h_clear(&H[1]);
    wait_ms(&H[0], 1200);
    type(0, "+++");
    wait_ms(&H[0], 1200);
    type(0, "ATH\r");
    CHECK(run_until(&H[1], NULL, "NO CARRIER", 30));
    CHECK(!sm2_port_offhook(b));
    wait_ms(&H[0], 100);
    CHECK(counts.ended >= 2 && counts.freed >= 2);
    tap_on = 0;

    /* ---- b rings out: rings = 2 ---- */
    h_clear(&H[0]); h_clear(&H[1]);
    type(0, "ATS7=60DT2\r");
    CHECK(run_until(&H[0], NULL, "NO CARRIER", 20));
    CHECK(strstr(H[1].seen, "RING") != NULL);
    CHECK(!sm2_port_offhook(a) && !sm2_port_offhook(b));
    sm2_port_free(b);

    /* ---- a hunt group: n1, then n2, then busy ---- */
    e = mkport(x, c, 3, "n2");
    b = mkport(x, c, 1, "b");
    h_clear(&H[0]); h_clear(&H[1]); h_clear(&H[2]); h_clear(&H[3]);
    type(0, "ATDT3\r");
    type(1, "ATDT3\r");
    CHECK(run_both(2, "CONNECT 2400", 3, "CONNECT 2400", 40));
    CHECK(run_both(0, "CONNECT 2400", 1, "CONNECT 2400", 10));
    sm2_port_free(d);                                /* n1 goes: its caller hears NO CARRIER */
    CHECK(run_until(&H[0], NULL, "NO CARRIER", 10));
    h_clear(&H[0]);
    type(0, "ATDT3\r");                              /* n2 is busy, n1 is gone */
    CHECK(run_until(&H[0], NULL, "BUSY", 5));
    sm2_port_free(e);
    CHECK(run_until(&H[1], NULL, "NO CARRIER", 10));

    /* ---- a data call between two bypass ports ---- */
    d = mkport(x, c, 2, "da");
    e = mkport(x, c, 3, "db");
    h_clear(&H[2]); h_clear(&H[3]);
    type(2, "ATDTport:db\r");
    CHECK(run_both(2, "CONNECT 9600", 3, "CONNECT 38400", 5));
    type(2, "fast");
    type(3, "quick");
    CHECK(run_both(2, "quick", 3, "fast", 5));
    sm2_port_free(e);
    CHECK(run_until(&H[2], NULL, "NO CARRIER", 5));
    sm2_port_free(d);

    /* ---- caller ID: between the first and second ring, under +VCID ---- */
    d = mkport(x, c, 2, "ca");
    e = mkport(x, c, 3, "cb");
    h_clear(&H[2]); h_clear(&H[3]);
    type(2, "ATDTport:cb\r");
    CHECK(run_until(&H[3], NULL, "NAME = ALICE", 5));
    CHECK(strstr(H[3].seen, "RING\r\n\r\nDATE = ") != NULL);
    CHECK(strstr(H[3].seen, "NMBR = +15551234\r\nNAME = ALICE\r\n") != NULL);
    CHECK(run_until(&H[3], NULL, "RING", 8));        /* and the rings go on */
    CHECK(run_until(&H[3], "ATA\r", "CONNECT", 5));
    wait_ms(&H[3], 100);
    CHECK(seen(2, "CONNECT"));
    sm2_port_free(d);
    CHECK(run_until(&H[3], NULL, "NO CARRIER", 5));
    d = mkport(x, c, 2, "cw");                      /* withheld */
    h_clear(&H[3]);
    type(2, "ATDTport:cb\r");
    CHECK(run_until(&H[3], NULL, "NMBR = P", 5));
    CHECK(strstr(H[3].seen, "NAME") == NULL);
    sm2_port_free(d);                               /* it gave up while ringing */
    wait_ms(&H[3], 100);
    CHECK(run_until(&H[3], "AT+VCID=0\r", "OK", 2));     /* off: the rings alone */
    d = mkport(x, c, 2, "ca");
    h_clear(&H[3]);
    type(2, "ATDTport:cb\r");
    CHECK(run_until(&H[3], NULL, "RING", 5));
    wait_ms(&H[3], 3500);
    CHECK(strstr(H[3].seen, "NMBR") == NULL);
    sm2_port_free(d);
    sm2_port_free(e);
    CHECK(sm2_port_new(x, "cx", c, "port cx", err, sizeof err) == NULL && strstr(err, "caller_number"));
    CHECK(sm2_port_new(x, "cy", c, "port cy", err, sizeof err) == NULL && strstr(err, "caller_name"));

    /* ---- stored profiles kept in a file ---- */
    sm2_cfg_set(c, "port p", "profile", prof);
    d = mkport(x, c, 2, "p");
    CHECK(run_until(&H[2], "ATS0=3S30=9M2&W1&Y1\r", "OK", 2));
    sm2_port_free(d);
    f = fopen(prof, "r");
    CHECK(f != NULL);
    if (f) fclose(f);
    d = mkport(x, c, 2, "p");
    CHECK(run_until(&H[2], "ATS0?\r", "003", 2));
    CHECK(run_until(&H[2], "ATS30?\r", "009", 2));
    CHECK(run_until(&H[2], "ATZ0\r", "OK", 2));
    CHECK(run_until(&H[2], "ATS0?\r", "000", 2));
    sm2_port_free(d);
    remove(prof);

    sm2_port_free(a);
    sm2_port_free(b);
    sm2_exchange_free(x);
    sm2_loop_free(loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);
    sm2_plat_done();
    return TEST_DONE();
}
