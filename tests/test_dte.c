/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * DTE sides: a TCP DTE (as DOSBox's nullmodem connects) gets AT replies and
 * raises and drops DTR as clients come and go; a second client is turned
 * away.  On POSIX, a pseudo-terminal behind a symlink does the same.
 */
#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dte.h"
#include "log.h"
#include "loop.h"
#include "net.h"
#include "phonebook.h"
#include "port.h"
#include "test.h"

#ifndef _WIN32
#  include <fcntl.h>
#  include <unistd.h>
#endif

typedef struct {
    sm2_loop *loop;
    sm2_sock s;
    char got[4096];
    int ngot, closed;
    const char *want;
    long long deadline;
} client_t;

static void cl_read(void *ctx, sm2_sock s)
{
    client_t *c = (client_t *)ctx;
    char buf[512];
    int n = sm2_sock_read(s, buf, sizeof buf);
    if (n < 0 && sm2_sock_would_block()) return;
    if (n <= 0) { sm2_loop_unwatch(c->loop, s); c->closed = 1; return; }
    if (c->ngot + n < (int)sizeof c->got) { memcpy(c->got + c->ngot, buf, (size_t)n); c->ngot += n; c->got[c->ngot] = 0; }
}

static void cl_watch(void *ctx, long long now)
{
    client_t *c = (client_t *)ctx;
    if ((c->want && strstr(c->got, c->want)) || (!c->want && c->closed) || now >= c->deadline) sm2_loop_stop(c->loop);
}

static int cl_wait(client_t *c, const char *want, int ms)
{
    int id;
    c->want = want;
    c->deadline = sm2_loop_now(c->loop) + ms;
    id = sm2_loop_add_ticker(c->loop, 20, cl_watch, c);
    sm2_loop_run(c->loop);
    sm2_loop_remove_ticker(c->loop, id);
    if (want && want[0] != 1 && !strstr(c->got, want)) { fprintf(stderr, "wanted \"%s\", got \"%s\"\n", want, c->got); return 0; }
    return want ? 1 : c->closed;
}

static int cl_connect(client_t *c, sm2_loop *loop, int port)
{
    char err[200];
    int refused, i;
    memset(c, 0, sizeof *c);
    c->loop = loop;
    c->s = sm2_tcp_connect_start("127.0.0.1", port, err, sizeof err);
    if (c->s == SM2_BAD_SOCK) return -1;
    for (i = 0; i < 100 && sm2_tcp_connect_result(c->s, &refused, err, sizeof err); i++) sm2_sleep_ms(5);
    sm2_sleep_ms(20);
    sm2_loop_watch(loop, c->s, cl_read, c);
    return 0;
}

static void cl_send(client_t *c, const char *s) { sm2_sock_write(c->s, s, (int)strlen(s)); }

int main(void)
{
    sm2_cfg *cfg = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_loop *loop;
    sm2_port *port;
    sm2_exchange *x;
    sm2_dte *d;
    client_t a, b;
    char err[300];
    int lp;

    sm2_plat_init();
    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);
    loop = sm2_loop_new(1);
    sm2_cfg_load_string(cfg, "[phonebook]\n1 = echo\n", "t", err, sizeof err);
    pb = sm2_phonebook_new(cfg, err, sizeof err);
    x = sm2_exchange_new(loop, pb, cfg, err, sizeof err);

    /* ---- TCP DTE ---- */
    port = sm2_port_new(x, "dosbox", cfg, NULL, err, sizeof err);
    d = sm2_dte_open(loop, port, "tcp:127.0.0.1:0", cfg, NULL, err, sizeof err);
    CHECK(d != NULL);
    if (!d) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    lp = sm2_dte_listen_port(d);
    CHECK(lp > 0);
    CHECK(cl_connect(&a, loop, lp) == 0);
    cl_send(&a, "AT\r");
    CHECK(cl_wait(&a, "OK", 2000));
    /* a second DTE is turned away */
    CHECK(cl_connect(&b, loop, lp) == 0);
    CHECK(cl_wait(&b, NULL, 2000));
    sm2_sock_close(b.s);
    /* a call, then the DTE goes away: DTR drops and the modem hangs up */
    cl_send(&a, "AT+MS=V22B\rATDT1\r");
    CHECK(cl_wait(&a, "CONNECT 2400", 40000));
    CHECK(sm2_port_offhook(port));
    sm2_loop_unwatch(loop, a.s);
    sm2_sock_close(a.s);
    cl_wait(&b, "\x01never", 500);
    CHECK(!sm2_port_offhook(port));
    /* the next DTE is served */
    CHECK(cl_connect(&b, loop, lp) == 0);
    cl_send(&b, "ATI0\r");
    CHECK(cl_wait(&b, "libsynthmodem", 2000));
    sm2_loop_unwatch(loop, b.s);
    sm2_sock_close(b.s);
    sm2_dte_free(d);
    sm2_port_free(port);

#ifndef _WIN32
    {
        char link[64], got[256];
        int fd, n = 0, i;
        snprintf(link, sizeof link, "/tmp/sm2test-%ld", (long)getpid());
        port = sm2_port_new(x, "pty", cfg, NULL, err, sizeof err);
        d = sm2_dte_open(loop, port, (snprintf(got, sizeof got, "pty:%s", link), got), cfg, NULL, err, sizeof err);
        CHECK(d != NULL);
        if (d) {
            fd = open(link, O_RDWR | O_NOCTTY | O_NONBLOCK);
            CHECK(fd >= 0);
            if (fd >= 0) {
                CHECK(write(fd, "AT\r", 3) == 3);
                memset(got, 0, sizeof got);
                for (i = 0; i < 50 && !strstr(got, "OK"); i++) {
                    int r;
                    cl_wait(&a, "\x01never", 20);     /* let the loop run */
                    r = (int)read(fd, got + n, sizeof got - 1 - (size_t)n);
                    if (r > 0) n += r;
                }
                CHECK(strstr(got, "OK") != NULL);
                close(fd);
            }
            sm2_dte_free(d);
            CHECK(access(link, F_OK) != 0);      /* the link is removed */
        } else fprintf(stderr, "%s\n", err);
        sm2_port_free(port);
    }
#endif

    sm2_exchange_free(x);
    sm2_loop_free(loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(cfg);
    sm2_plat_done();
    return TEST_DONE();
}
