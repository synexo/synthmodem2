/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The gateway's menu:
 *   - the dialogue alone: line editing, CR LF, HELP, QUIT, what a line asks
 *     for, the allow and block patterns, and [menu] settings;
 *   - whole calls in virtual time: a port dials "menu", gets the banner and
 *     the prompt, types a host, reaches a small BBS, is back at the prompt
 *     when the BBS hangs up and when it presses Ctrl+] on its own, is told
 *     a blocked host is not allowed, and QUIT hangs up;
 *   - a lone Ctrl+] in the middle of other data goes to the host;
 *   - the same menu on a data call (bypass).
 */
#include <stdlib.h>
#include <string.h>
#include "exchange.h"
#include "log.h"
#include "loop.h"
#include "menu.h"
#include "net.h"
#include "phonebook.h"
#include "port.h"
#include "test.h"
#include "harness.h"

/* ---- the dialogue alone ---- */

static int feed(sm2_menu *m, const char *s, char *out, int outlen)
{
    int used = 0, r = sm2_menu_input(m, (const unsigned char *)s, (int)strlen(s), &used);
    int n = sm2_menu_output(m, (unsigned char *)out, outlen - 1);
    out[n] = 0;
    return r;
}

static void dialogue(void)
{
    sm2_menu_cfg mc;
    sm2_menu *m;
    sm2_cfg *c;
    char out[4096], err[300];
    const sm2_target *t;
    int used;

    sm2_menu_cfg_default(&mc);
    m = sm2_menu_new(&mc);
    sm2_menu_start(m, "V32bis", 14400);
    sm2_menu_output(m, (unsigned char *)out, sizeof out - 1);
    CHECK(sm2_menu_pending(m) == 0);
    sm2_menu_start(m, "V32bis", 14400);
    out[sm2_menu_output(m, (unsigned char *)out, sizeof out - 1)] = 0;
    CHECK(strstr(out, "14400 bps (V32bis)") != NULL);
    CHECK(strstr(out, "\r\nCONNECT> ") != NULL);

    /* typed characters are echoed; backspace rubs out */
    CHECK(feed(m, "bbs.exampxy\b\x7f" "le.com", out, sizeof out) == SM2_MENU_NOTHING);
    CHECK(strstr(out, "\b \b") != NULL);
    CHECK(feed(m, "\r\n", out, sizeof out) == SM2_MENU_CONNECT);
    t = sm2_menu_target(m);
    CHECK(t->kind == SM2_T_TELNET && !strcmp(t->host, "bbs.example.com") && t->port == 23);

    /* the LF after a CR is not a second Enter: no second prompt */
    sm2_menu_prompt(m);
    sm2_menu_output(m, (unsigned char *)out, sizeof out - 1);
    CHECK(feed(m, "\n", out, sizeof out) == SM2_MENU_NOTHING && !strstr(out, "CONNECT>"));
    CHECK(feed(m, "\r", out, sizeof out) == SM2_MENU_NOTHING && strstr(out, "CONNECT>"));

    CHECK(feed(m, "Host.Example.com:6400\r", out, sizeof out) == SM2_MENU_CONNECT);
    t = sm2_menu_target(m);
    CHECK(t->kind == SM2_T_TELNET && !strcmp(t->host, "Host.Example.com") && t->port == 6400);
    CHECK(feed(m, "localhost\r", out, sizeof out) == SM2_MENU_CONNECT);
    CHECK(!strcmp(sm2_menu_target(m)->host, "localhost"));
    CHECK(feed(m, "[::1]:2323\r", out, sizeof out) == SM2_MENU_CONNECT);
    CHECK(!strcmp(sm2_menu_target(m)->host, "::1") && sm2_menu_target(m)->port == 2323);
    CHECK(feed(m, "tcp:10.0.0.1:9000\r", out, sizeof out) == SM2_MENU_CONNECT);
    CHECK(sm2_menu_target(m)->kind == SM2_T_TCP);
    CHECK(feed(m, "ssh:joe@shell.example.com\r", out, sizeof out) == SM2_MENU_CONNECT);
    CHECK(sm2_menu_target(m)->kind == SM2_T_SSH && !strcmp(sm2_menu_target(m)->user, "joe"));

    /* not hosts: other kinds of target, spaces, a bad port */
    CHECK(feed(m, "sip:5551234@voip\r", out, sizeof out) == SM2_MENU_NOTHING && strstr(out, "not a host"));
    CHECK(feed(m, "port:other\r", out, sizeof out) == SM2_MENU_NOTHING && strstr(out, "not a host"));
    CHECK(feed(m, "two words\r", out, sizeof out) == SM2_MENU_NOTHING && strstr(out, "not a host"));
    CHECK(feed(m, "host:99999\r", out, sizeof out) == SM2_MENU_NOTHING && strstr(out, "not a host"));
    CHECK(feed(m, "a:b:c\r", out, sizeof out) == SM2_MENU_NOTHING && strstr(out, "not a host"));

    CHECK(feed(m, "help\r", out, sizeof out) == SM2_MENU_NOTHING && strstr(out, "host:port") && strstr(out, "Ctrl+]"));
    CHECK(feed(m, "Quit\r", out, sizeof out) == SM2_MENU_QUIT && strstr(out, "Goodbye"));

    /* bytes after the line that asks for something are left for the caller */
    CHECK(sm2_menu_input(m, (const unsigned char *)"bye\rmore", 8, &used) == SM2_MENU_QUIT && used == 4);
    sm2_menu_free(m);

    /* allow and block */
    sm2_menu_cfg_default(&mc);
    CHECK(sm2_menu_allowed(&mc, "bbs.example.com", 0x5DB8D822UL));
    CHECK(!sm2_menu_allowed(&mc, "metadata", 0xA9FEA9FEUL));          /* 169.254.169.254 */
    snprintf(mc.allow, sizeof mc.allow, "*.example.com, 10.1.0.0/16 telnet.org");
    snprintf(mc.block, sizeof mc.block, "bad.example.com");
    CHECK(sm2_menu_allowed(&mc, "bbs.EXAMPLE.com", 0x01020304UL));
    CHECK(!sm2_menu_allowed(&mc, "example.com", 0x01020304UL));      /* *.domain: its hosts only */
    CHECK(!sm2_menu_allowed(&mc, "bad.example.com", 0x01020304UL));
    CHECK(sm2_menu_allowed(&mc, "inside", 0x0A01FF02UL));             /* 10.1.255.2 */
    CHECK(!sm2_menu_allowed(&mc, "outside", 0x0A02FF02UL));
    CHECK(sm2_menu_allowed(&mc, "Telnet.org", 0x01020304UL));
    CHECK(!sm2_menu_allowed(&mc, "elsewhere.net", 0x01020304UL));

    /* settings */
    c = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(c, "[menu]\nbanner = Hi {bps}\\nthere\nprompt = Where?\nport = 2323\n"
                                 "idle = 0\nescape = no\nblock = 10.0.0.0/8 192.168.0.0/16\n",
                              "t", err, sizeof err) == 0);
    CHECK(sm2_menu_read_cfg(c, &mc, err, sizeof err) == 0);
    CHECK(mc.port == 2323 && mc.idle == 0 && !mc.escape && !strcmp(mc.prompt, "Where?"));
    CHECK(!sm2_menu_allowed(&mc, "lan", 0xC0A80001UL) && sm2_menu_allowed(&mc, "far", 0x08080808UL));
    m = sm2_menu_new(&mc);
    sm2_menu_start(m, "V22bis", 2400);
    out[sm2_menu_output(m, (unsigned char *)out, sizeof out - 1)] = 0;
    CHECK(!strcmp(out, "Hi 2400\r\nthereWhere? "));
    CHECK(feed(m, "somewhere\r", out, sizeof out) == SM2_MENU_CONNECT && sm2_menu_target(m)->port == 2323);
    sm2_menu_free(m);
    sm2_cfg_free(c);

    c = sm2_cfg_new();
    sm2_cfg_load_string(c, "[menu]\nblock = 10.0.0.0/33\n", "t", err, sizeof err);
    CHECK(sm2_menu_read_cfg(c, &mc, err, sizeof err) == -1 && strstr(err, "block"));
    sm2_cfg_free(c);
    c = sm2_cfg_new();
    sm2_cfg_load_string(c, "[menu]\nescape = maybe\n", "t", err, sizeof err);
    CHECK(sm2_menu_read_cfg(c, &mc, err, sizeof err) == -1);
    sm2_cfg_free(c);
    c = sm2_cfg_new();
    sm2_cfg_load_string(c, "[menu]\nport = 0\n", "t", err, sizeof err);
    CHECK(sm2_menu_read_cfg(c, &mc, err, sizeof err) == -1);
    sm2_cfg_free(c);
}

/* ---- a small BBS: a banner, then it echoes what it is sent ---- */

typedef struct {
    sm2_loop *loop;
    sm2_sock l, s;
    char got[8192];
    int ngot, accepted;
} bbs_t;

static bbs_t bbs;

static void bbs_read(void *ctx, sm2_sock s)
{
    bbs_t *b = (bbs_t *)ctx;
    unsigned char buf[1024], e[1024];
    int n = sm2_sock_read(s, buf, sizeof buf), i, k = 0;
    if (n < 0 && sm2_sock_would_block()) return;
    if (n <= 0) { sm2_loop_unwatch(b->loop, s); sm2_sock_close(s); b->s = SM2_BAD_SOCK; return; }
    for (i = 0; i < n; i++) {
        if (buf[i] == 255) { i += buf[i + 1] >= 251 ? 2 : 1; continue; }   /* the client's telnet replies */
        if (b->ngot < (int)sizeof b->got - 1) b->got[b->ngot++] = (char)buf[i];
        if (buf[i] >= 32 && buf[i] < 127) e[k++] = buf[i];
    }
    b->got[b->ngot] = 0;
    if (k) sm2_sock_write(s, e, k);
}

static void bbs_accept(void *ctx, sm2_sock l)
{
    bbs_t *b = (bbs_t *)ctx;
    sm2_sock s = sm2_tcp_accept(l, NULL, 0);
    if (s == SM2_BAD_SOCK) return;
    if (b->s != SM2_BAD_SOCK) { sm2_loop_unwatch(b->loop, b->s); sm2_sock_close(b->s); }
    b->s = s;
    b->ngot = 0;
    b->got[0] = 0;
    b->accepted++;
    sm2_sock_write(s, "WELCOME\r\n", 9);
    sm2_loop_watch(b->loop, s, bbs_read, b);
}

static int bbs_has(void *s) { return strstr(bbs.got, (const char *)s) != NULL; }
static int bbs_gone(void *u) { (void)u; return bbs.s == SM2_BAD_SOCK; }

static void bbs_hangup(void)
{
    if (bbs.s == SM2_BAD_SOCK) return;
    sm2_loop_unwatch(bbs.loop, bbs.s);
    sm2_sock_close(bbs.s);
    bbs.s = SM2_BAD_SOCK;
}

int main(void)
{
    static harness h;
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_exchange *x;
    sm2_loop *loop;
    sm2_port *port;
    char err[300], cfgtext[600], line[64];
    static const unsigned char GS = 0x1D;

    dialogue();

    sm2_plat_init();
    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);
    loop = sm2_loop_new(1);

    bbs.loop = loop;
    bbs.s = SM2_BAD_SOCK;
    bbs.l = sm2_tcp_listen("127.0.0.1", 0, err, sizeof err);
    CHECK(bbs.l != SM2_BAD_SOCK);
    if (bbs.l == SM2_BAD_SOCK) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    sm2_loop_watch(loop, bbs.l, bbs_accept, &bbs);

    snprintf(cfgtext, sizeof cfgtext,
             "[phonebook]\n"
             "1 = menu\n"
             "[menu]\n"
             "block = 127.0.0.2 *.blocked.test\n"
             "idle = 20\n"
             "[port audio]\n"
             "[port bypass]\nbypass = yes\nspeed = 19200\n");
    CHECK(sm2_cfg_load_string(c, cfgtext, "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    CHECK(pb != NULL);
    if (!pb) return TEST_DONE();
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    CHECK(x != NULL);
    if (!x) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }

    /* ---- an audio call: the banner, a host, back, QUIT ---- */
    port = sm2_port_new(x, "audio", c, "port audio", err, sizeof err);
    CHECK(port != NULL);
    if (!port) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    h_attach(&h, loop, port);
    CHECK(run_until(&h, "AT+MS=V22B\r", "OK", 2));
    CHECK(run_until(&h, "ATDT1\r", "CONNECT 2400", 40));
    CHECK(strstr(h.seen, "CONNECT> ") || run_until(&h, NULL, "CONNECT> ", 10));
    CHECK(strstr(h.seen, "2400 bps (V22bis)") != NULL);

    snprintf(line, sizeof line, "127.0.0.1:%d\r", sm2_sock_local_port(bbs.l));
    CHECK(run_until(&h, line, "WELCOME", 15));
    CHECK(strstr(h.seen, "Connected.") != NULL);
    CHECK(strstr(h.seen, "Connected.") < strstr(h.seen, "WELCOME"));   /* the gateway's word first */
    CHECK(run_until(&h, "ping", "ping", 10));
    CHECK(run_cond(&h, bbs_has, (void *)"ping", 5));

    /* the host hangs up: back at the prompt, still connected */
    h_clear(&h);
    bbs_hangup();
    CHECK(run_until(&h, NULL, "CONNECT> ", 15));
    CHECK(strstr(h.seen, "The host hung up.") != NULL && !strstr(h.seen, "NO CARRIER"));

    /* again, and this time Ctrl+] on its own leaves */
    CHECK(run_until(&h, line, "WELCOME", 15));
    wait_ms(&h, 1500);
    sm2_port_from_dte(port, &GS, 1);
    CHECK(run_until(&h, NULL, "CONNECT> ", 10));
    CHECK(strstr(h.seen, "Back at the gateway.") != NULL);
    CHECK(run_cond(&h, bbs_gone, NULL, 5));            /* its connection closed */
    CHECK(!strchr(bbs.got, 0x1D));

    /* a Ctrl+] among other data is the caller's, and goes to the host */
    CHECK(run_until(&h, line, "WELCOME", 15));
    wait_ms(&h, 1500);
    sm2_port_from_dte(port, &GS, 1);
    sm2_port_from_dte(port, (const unsigned char *)"zz", 2);
    CHECK(run_cond(&h, bbs_has, (void *)"\x1dzz", 10));
    wait_ms(&h, 2000);
    CHECK(bbs.s != SM2_BAD_SOCK);
    bbs_hangup();
    CHECK(run_until(&h, NULL, "CONNECT> ", 15));

    /* blocked by name and by address; nothing is dialled */
    bbs.accepted = 0;
    CHECK(run_until(&h, "bbs.blocked.test\r", "not allowed", 10));
    snprintf(line, sizeof line, "127.0.0.2:%d\r", sm2_sock_local_port(bbs.l));
    CHECK(run_until(&h, line, "not allowed", 10));
    CHECK(run_until(&h, "no-such-host.invalid\r", "Cannot find", 10));
    CHECK(bbs.accepted == 0);

    /* QUIT hangs up */
    CHECK(run_until(&h, "quit\r", "NO CARRIER", 15));
    CHECK(strstr(h.seen, "Goodbye.") != NULL);
    CHECK(!sm2_port_offhook(port));

    /* nothing typed for a while hangs up too */
    CHECK(run_until(&h, "AT+MS=V22B\r", "OK", 2));
    CHECK(run_until(&h, "ATDT1\r", "CONNECT> ", 40));
    CHECK(run_until(&h, NULL, "NO CARRIER", 40));
    CHECK(strstr(h.seen, "Goodbye.") != NULL);
    sm2_port_free(port);

    /* ---- a data call (bypass): the same dialogue, no modems ---- */
    port = sm2_port_new(x, "bypass", c, "port bypass", err, sizeof err);
    CHECK(port != NULL);
    if (!port) return TEST_DONE();
    h_attach(&h, loop, port);
    CHECK(run_until(&h, "ATDT1\r", "CONNECT> ", 10));
    CHECK(strstr(h.seen, "(direct)") != NULL);
    snprintf(line, sizeof line, "127.0.0.1:%d\r", sm2_sock_local_port(bbs.l));
    CHECK(run_until(&h, line, "WELCOME", 10));
    CHECK(run_until(&h, "pong", "pong", 5));
    bbs_hangup();
    CHECK(run_until(&h, NULL, "CONNECT> ", 10));
    CHECK(run_until(&h, "bye\r", "NO CARRIER", 10));
    sm2_port_free(port);

    sm2_exchange_free(x);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);
    sm2_loop_unwatch(loop, bbs.l);
    sm2_sock_close(bbs.l);
    sm2_loop_free(loop);
    sm2_plat_done();
    return TEST_DONE();
}
