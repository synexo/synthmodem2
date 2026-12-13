/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * TCP services through a modem port, in virtual time, against a small
 * telnet BBS inside the test:
 *   - dialling a telnet host: the port's modem trains against the gateway's
 *     far-end modem, then the banner, telnet negotiation, 0xFF escaping,
 *     and the host hanging up;
 *   - a refused connection gives BUSY;
 *   - the same call with bypass on: a data call, no audio;
 *   - a caller from the network rings the port, ATA answers with modem
 *     audio, data both ways, a second caller hears BUSY;
 *   - the same with bypass and auto-answer;
 *   - a multi-node BBS: a listener whose callers hunt over two ports, two
 *     callers at once, each answered by its own node.
 */
#include <stdlib.h>
#include <string.h>
#include "conn.h"
#include "log.h"
#include "loop.h"
#include "net.h"
#include "phonebook.h"
#include "port.h"
#include "test.h"
#include "harness.h"

/* ---- the BBS: raw sockets, so the test sees the telnet bytes as sent ---- */

typedef struct {
    sm2_loop *loop;
    sm2_sock l, s;
    unsigned char got[8192];
    int ngot;
    int echo;
} bbs_t;

static bbs_t bbs;

static void bbs_read(void *ctx, sm2_sock s)
{
    bbs_t *b = (bbs_t *)ctx;
    unsigned char buf[1024];
    int n = sm2_sock_read(s, buf, sizeof buf), i, k = 0;
    unsigned char e[1024];
    if (n < 0 && sm2_sock_would_block()) return;
    if (n <= 0) { sm2_loop_unwatch(b->loop, s); sm2_sock_close(s); b->s = SM2_BAD_SOCK; return; }
    if (b->ngot + n < (int)sizeof b->got) { memcpy(b->got + b->ngot, buf, (size_t)n); b->ngot += n; }
    if (!b->echo) return;
    /* echo printable payload only, so negotiation replies are not bounced */
    for (i = 0; i < n; i++)
        if (buf[i] >= 32 && buf[i] < 127) e[k++] = buf[i];
    if (k) sm2_sock_write(s, e, k);
}

static void bbs_accept(void *ctx, sm2_sock l)
{
    static const unsigned char HELLO[] = {
        255, 253, 24,          /* DO TTYPE */
        255, 251, 1,           /* WILL ECHO */
        255, 251, 3,           /* WILL SGA */
        255, 250, 24, 1, 255, 240,   /* SB TTYPE SEND SE */
        'W', 'E', 'L', 'C', 'O', 'M', 'E', '\r', '\n'
    };
    bbs_t *b = (bbs_t *)ctx;
    sm2_sock s = sm2_tcp_accept(l, NULL, 0);
    if (s == SM2_BAD_SOCK) return;
    b->s = s;
    b->ngot = 0;
    sm2_sock_write(s, HELLO, (int)sizeof HELLO);
    sm2_loop_watch(b->loop, s, bbs_read, b);
}

static int bbs_has(const void *pat, int n)
{
    int i;
    for (i = 0; i + n <= bbs.ngot; i++)
        if (!memcmp(bbs.got + i, pat, (size_t)n)) return 1;
    return 0;
}

static int bbs_has_str(void *s) { return bbs_has(s, (int)strlen((const char *)s)); }
static int bbs_gone(void *u) { (void)u; return bbs.s == SM2_BAD_SOCK; }

static void bbs_hangup(void)
{
    if (bbs.s == SM2_BAD_SOCK) return;
    sm2_loop_unwatch(bbs.loop, bbs.s);
    sm2_sock_close(bbs.s);
    bbs.s = SM2_BAD_SOCK;
}

/* ---- a caller from the network ---- */

typedef struct {
    sm2_loop *loop;
    sm2_sock s;
    char got[8192];
    int ngot, closed;
} caller_t;

static void caller_read(void *ctx, sm2_sock s)
{
    caller_t *c = (caller_t *)ctx;
    char buf[1024];
    int n = sm2_sock_read(s, buf, sizeof buf), i;
    if (n < 0 && sm2_sock_would_block()) return;
    if (n <= 0) { sm2_loop_unwatch(c->loop, s); c->closed = 1; return; }
    for (i = 0; i < n && c->ngot < (int)sizeof c->got - 1; i++)
        if (buf[i]) c->got[c->ngot++] = buf[i];     /* keep NULs out of the string */
    c->got[c->ngot] = 0;
}

static int caller_call(caller_t *c, sm2_loop *loop, int port)
{
    char err[200];
    int refused;
    memset(c, 0, sizeof *c);
    c->loop = loop;
    c->s = sm2_tcp_connect_start("127.0.0.1", port, err, sizeof err);
    if (c->s == SM2_BAD_SOCK) return -1;
    /* loopback: wait for the connect in real time */
    {
        int i;
        for (i = 0; i < 200; i++) {
            if (sm2_tcp_connect_result(c->s, &refused, err, sizeof err) == 0) {
                char probe;
                /* a pending connect also reports no error; send nothing yet,
                 * but give the stack a moment */
                (void)probe;
                break;
            }
            sm2_sleep_ms(5);
        }
    }
    sm2_sleep_ms(20);
    sm2_loop_watch(loop, c->s, caller_read, c);
    return 0;
}

static void caller_say(caller_t *c, const char *s) { sm2_sock_write(c->s, s, (int)strlen(s)); }
static int caller_has(void *ctx) { caller_t *c = (caller_t *)ctx; return strstr(c->got, (const char *)"yo") != NULL; }
static int caller_closed(void *ctx) { return ((caller_t *)ctx)->closed; }
static void caller_hangup(caller_t *c)
{
    if (!c->closed) sm2_loop_unwatch(c->loop, c->s);
    sm2_sock_close(c->s);
    c->closed = 1;
}

/* ---- the tests ---- */

int main(void)
{
    static harness h, hb;
    static caller_t c1, c2;
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_exchange *x;
    sm2_loop *loop;
    sm2_port *port, *bport, *lport;
    char err[300], cfgtext[800], dial[64];
    int bbs_port, dead_port, lport_no;
    sm2_sock tmp;
    static const unsigned char WILL_TTYPE[] = { 255, 251, 24 };
    static const unsigned char TTYPE_IS[] = { 255, 250, 24, 0, 'A', 'N', 'S', 'I', 255, 240 };
    static const unsigned char DO_ECHO[] = { 255, 253, 1 };
    static const unsigned char FF2[] = { 'x', 255, 255, 'y' };

    sm2_plat_init();
    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);
    loop = sm2_loop_new(1);

    /* the BBS, and a port where nothing listens */
    bbs.loop = loop;
    bbs.s = SM2_BAD_SOCK;
    bbs.echo = 1;
    bbs.l = sm2_tcp_listen("127.0.0.1", 0, err, sizeof err);
    CHECK(bbs.l != SM2_BAD_SOCK);
    if (bbs.l == SM2_BAD_SOCK) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    bbs_port = sm2_sock_local_port(bbs.l);
    sm2_loop_watch(loop, bbs.l, bbs_accept, &bbs);
    tmp = sm2_tcp_listen("127.0.0.1", 0, err, sizeof err);
    dead_port = sm2_sock_local_port(tmp);
    sm2_sock_close(tmp);

    snprintf(cfgtext, sizeof cfgtext,
             "[phonebook]\n"
             "1 = telnet:127.0.0.1:%d\n"
             "2 = telnet:127.0.0.1:%d\n"
             "[port audio]\n"
             "[port bypass]\nbypass = yes\nspeed = 19200\n"
             "[port line]\nlisten = 127.0.0.1:0\n"
             "[hunt nodes]\nports = node1 node2\n"
             "[listen bbs]\naddress = 127.0.0.1:0\ntarget = hunt:nodes\n"
             "[port node1]\ninit = S0=1+MS=V22B\n"
             "[port node2]\ninit = S0=1+MS=V22B\n"
             "[listen pipe]\naddress = 127.0.0.1:0\ntarget = port:node3\nmode = raw\n"
             "[port node3]\ninit = S0=1+MS=V22B\n", bbs_port, dead_port);
    CHECK(sm2_cfg_load_string(c, cfgtext, "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    CHECK(pb != NULL);
    if (!pb) return TEST_DONE();
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    CHECK(x != NULL);
    if (!x) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }

    /* ---- dial a telnet BBS through the gateway modem ---- */
    port = sm2_port_new(x, "audio", c, "port audio", err, sizeof err);
    CHECK(port != NULL);
    h_attach(&h, loop, port);
    CHECK(run_until(&h, "AT+MS=V22B\r", "OK", 2));
    CHECK(run_until(&h, "ATDT1\r", "CONNECT 2400", 40));
    CHECK(strstr(h.seen, "WELCOME") || run_until(&h, NULL, "WELCOME", 10));
    CHECK(run_cond(&h, bbs_has_str, (void *)"ANSI", 5));
    CHECK(bbs_has(WILL_TTYPE, 3));          /* we agreed to send the terminal type */
    CHECK(bbs_has(TTYPE_IS, 10));           /* and sent it */
    CHECK(bbs_has(DO_ECHO, 3));             /* the host echoes */
    CHECK(run_until(&h, "ping", "ping", 10));
    CHECK(run_cond(&h, bbs_has_str, (void *)"ping", 5));
    sm2_port_from_dte(port, (const unsigned char *)"x\xffy", 3);
    CHECK(run_cond(&h, bbs_has_str, (void *)"y", 10) && bbs_has(FF2, 4));   /* 0xFF doubled */
    h_clear(&h);
    bbs_hangup();
    CHECK(run_until(&h, NULL, "NO CARRIER", 30));
    CHECK(!sm2_port_offhook(port));

    /* refused */
    CHECK(run_until(&h, "ATDT2\r", "BUSY", 10));
    CHECK(!sm2_port_offhook(port));
    /* a name that does not resolve */
    CHECK(run_until(&h, "ATDTtelnet:no-such-host.invalid\r", "NO CARRIER", 30));
    sm2_port_free(port);

    /* ---- bypass: a data call ---- */
    bport = sm2_port_new(x, "bypass", c, "port bypass", err, sizeof err);
    CHECK(bport != NULL);
    h_attach(&hb, loop, bport);
    CHECK(run_until(&hb, "ATDT1\r", "CONNECT 19200", 5));
    CHECK(strstr(hb.seen, "WELCOME") || run_until(&hb, NULL, "WELCOME", 5));
    CHECK(run_until(&hb, "pong", "pong", 5));
    wait_ms(&hb, 1200);
    CHECK(run_until(&hb, "+++", "OK", 5));
    CHECK(run_until(&hb, "ATH\r", "OK", 5));
    CHECK(run_cond(&hb, bbs_gone, NULL, 5));
    CHECK(run_until(&hb, "ATDT2\r", "BUSY", 5));
    sm2_port_free(bport);

    /* ---- a caller rings the port; answered with modem audio ---- */
    lport = sm2_port_new(x, "line", c, "port line", err, sizeof err);
    CHECK(lport != NULL);
    if (!lport) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    lport_no = sm2_port_listen_port(lport);
    CHECK(lport_no > 0);
    h_attach(&h, loop, lport);
    CHECK(run_until(&h, "AT+MS=V22B\r", "OK", 2));
    h_clear(&h);
    CHECK(caller_call(&c1, loop, lport_no) == 0);
    CHECK(run_until(&h, NULL, "RING", 5));
    CHECK(run_until(&h, "ATA\r", "CONNECT 2400", 40));
    caller_say(&c1, "hi there");
    CHECK(run_until(&h, NULL, "hi there", 10));
    sm2_port_from_dte(lport, (const unsigned char *)"yo", 2);
    CHECK(run_cond(&h, caller_has, &c1, 10));
    /* a second caller while the line is in use */
    CHECK(caller_call(&c2, loop, lport_no) == 0);
    CHECK(run_cond(&h, caller_closed, &c2, 5));
    CHECK(strstr(c2.got, "BUSY") != NULL);
    caller_hangup(&c2);
    h_clear(&h);
    caller_hangup(&c1);
    CHECK(run_until(&h, NULL, "NO CARRIER", 30));
    CHECK(!sm2_port_offhook(lport));

    /* a caller who gives up while it rings; caller ID shows its address */
    CHECK(run_until(&h, "AT+VCID=1\r", "OK", 2));
    CHECK(caller_call(&c1, loop, lport_no) == 0);
    CHECK(run_until(&h, NULL, "RING", 5));
    CHECK(run_until(&h, NULL, "NAME = 127.0.0.1", 5));
    CHECK(strstr(h.seen, "NMBR = O\r\n") != NULL);
    caller_hangup(&c1);
    wait_ms(&h, 500);
    CHECK(run_until(&h, "ATA\r", "NO CARRIER", 5));
    sm2_port_free(lport);

    /* ---- bypass with auto-answer ---- */
    sm2_cfg_set(c, "port line2", "listen", "127.0.0.1:0");
    sm2_cfg_set(c, "port line2", "bypass", "yes");
    sm2_cfg_set(c, "port line2", "init", "S0=1");
    lport = sm2_port_new(x, "line2", c, "port line2", err, sizeof err);
    CHECK(lport != NULL);
    h_attach(&h, loop, lport);
    h_clear(&h);
    sm2_port_init(lport);
    CHECK(strstr(h.seen, "OK") != NULL);
    CHECK(caller_call(&c1, loop, sm2_port_listen_port(lport)) == 0);
    CHECK(run_until(&h, NULL, "CONNECT 38400", 5));
    caller_say(&c1, "quick");
    CHECK(run_until(&h, NULL, "quick", 5));
    sm2_port_from_dte(lport, (const unsigned char *)"yo", 2);
    CHECK(run_cond(&h, caller_has, &c1, 5));
    h_clear(&h);
    caller_hangup(&c1);
    CHECK(run_until(&h, NULL, "NO CARRIER", 5));
    sm2_port_free(lport);

    /* ---- a multi-node BBS: two callers at once through one listener ---- */
    {
        static harness n1, n2;
        sm2_port *p1 = sm2_port_new(x, "node1", c, "port node1", err, sizeof err);
        sm2_port *p2 = sm2_port_new(x, "node2", c, "port node2", err, sizeof err);
        int lp = sm2_exchange_listen_port(x, "bbs");
        CHECK(p1 && p2 && lp > 0);
        h_attach(&n1, loop, p1);
        h_attach(&n2, loop, p2);
        sm2_port_init(p1);
        sm2_port_init(p2);
        h_clear(&n1); h_clear(&n2);
        CHECK(caller_call(&c1, loop, lp) == 0);
        CHECK(caller_call(&c2, loop, lp) == 0);
        CHECK(run_until(&n1, NULL, "CONNECT 2400", 40));
        CHECK(strstr(n2.seen, "CONNECT 2400") || run_until(&n2, NULL, "CONNECT 2400", 10));
        CHECK(sm2_exchange_ncalls(x) == 2);
        sm2_port_from_dte(p1, (const unsigned char *)"yo", 2);
        sm2_port_from_dte(p2, (const unsigned char *)"yo", 2);
        CHECK(run_cond(&n1, caller_has, &c1, 10));
        CHECK(run_cond(&n1, caller_has, &c2, 10));
        caller_hangup(&c1);
        caller_hangup(&c2);
        CHECK(run_until(&n1, NULL, "NO CARRIER", 30));
        CHECK(strstr(n2.seen, "NO CARRIER") || run_until(&n2, NULL, "NO CARRIER", 30));
        sm2_port_free(p1);
        sm2_port_free(p2);
    }

    /* ---- a raw listener holds what a program pipes in before the modems connect ---- */
    {
        static harness n3;
        sm2_port *p3 = sm2_port_new(x, "node3", c, "port node3", err, sizeof err);
        int lp = sm2_exchange_listen_port(x, "pipe");
        CHECK(p3 && lp > 0);
        h_attach(&n3, loop, p3);
        sm2_port_init(p3);
        h_clear(&n3);
        CHECK(caller_call(&c1, loop, lp) == 0);
        caller_say(&c1, "piped at once");          /* sent while the call still rings */
        CHECK(run_until(&n3, NULL, "CONNECT 2400", 40));
        CHECK(run_until(&n3, NULL, "piped at once", 10));
        caller_hangup(&c1);
        CHECK(run_until(&n3, NULL, "NO CARRIER", 30));
        sm2_port_free(p3);
    }

    (void)dial;
    sm2_loop_unwatch(loop, bbs.l);
    sm2_sock_close(bbs.l);
    sm2_exchange_free(x);
    sm2_loop_free(loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);
    sm2_plat_done();
    return TEST_DONE();
}
