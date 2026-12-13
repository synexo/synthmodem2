/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * DTE sides: a TCP DTE (as DOSBox's nullmodem connects) gets AT replies and
 * raises and drops DTR as clients come and go; a second client is turned
 * away.  On POSIX, a pseudo-terminal behind a symlink does the same, and a
 * pty's slave stands in for a serial port: AT&K sets its flow control, ATW0
 * reports the locked rate, and a burst bigger than the modem's queue waits
 * in the device rather than being lost.
 */
#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#  define _XOPEN_SOURCE 700
#  define _DEFAULT_SOURCE        /* CRTSCTS and cfmakeraw on glibc */
#  define _DARWIN_C_SOURCE       /* and on macOS */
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
#  include <termios.h>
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

#ifndef _WIN32
/* run the loop a little and read what the DTE side got */
static int pump(client_t *c, int fd, char *got, int *n, int cap)
{
    int r;
    cl_wait(c, "\x01never", 20);
    r = (int)read(fd, got + *n, (size_t)(cap - 1 - *n));
    if (r > 0) { *n += r; got[*n] = 0; }
    return r;
}
static int pump_for(client_t *c, int fd, char *got, int *n, int cap, const char *want, int tries)
{
    while (tries-- > 0 && !strstr(got, want)) pump(c, fd, got, n, cap);
    return strstr(got, want) != NULL;
}
#endif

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
    /* ---- a pty slave as the serial port ---- */
    {
        static char got[16384];
        static char burst[6000];
        char spec[300];
        struct termios t;
        const char *slave;
        int m = posix_openpt(O_RDWR | O_NOCTTY), n = 0, sent = 0, i, echoed = 0;
        CHECK(m >= 0 && grantpt(m) == 0 && unlockpt(m) == 0 && (slave = ptsname(m)) != NULL);
        fcntl(m, F_SETFL, fcntl(m, F_GETFL, 0) | O_NONBLOCK);
        sm2_cfg_load_string(cfg, "[port ser]\nbaud = 19200\n", "t2", err, sizeof err);
        port = sm2_port_new(x, "ser", cfg, "port ser", err, sizeof err);
        snprintf(spec, sizeof spec, "serial:%s", slave);
        d = sm2_dte_open(loop, port, spec, cfg, "port ser", err, sizeof err);
        CHECK(d != NULL);
        if (d) {
            /* a raw master side: no echo or line editing between the test and the modem */
            if (tcgetattr(m, &t) == 0) { cfmakeraw(&t); }
            pump(&a, m, got, &n, sizeof got);
            CHECK(tcgetattr(m, &t) == 0 && (t.c_cflag & CRTSCTS) && !(t.c_iflag & IXON));   /* factory &K3 */
            CHECK(write(m, "AT&K4\r", 6) == 6);
            CHECK(pump_for(&a, m, got, &n, sizeof got, "OK", 50));
            pump(&a, m, got, &n, sizeof got);
            CHECK(tcgetattr(m, &t) == 0 && !(t.c_cflag & CRTSCTS) && (t.c_iflag & IXON) && (t.c_iflag & IXOFF));
            n = 0; got[0] = 0;
            CHECK(write(m, "AT&K0W0+MS=V22B\r", 16) == 16);
            CHECK(pump_for(&a, m, got, &n, sizeof got, "OK", 50));
            pump(&a, m, got, &n, sizeof got);
            CHECK(tcgetattr(m, &t) == 0 && !(t.c_cflag & CRTSCTS) && !(t.c_iflag & IXON));
            /* W0: CONNECT gives the locked serial rate, not the line rate */
            n = 0; got[0] = 0;
            CHECK(write(m, "ATDT1\r", 6) == 6);
            CHECK(pump_for(&a, m, got, &n, sizeof got, "CONNECT 19200", 2500));
            /* a burst bigger than the modem's queue: none of it is lost */
            {   /* not compressible, so it really is more than the queue */
                unsigned long r = 12345;
                for (i = 0; i < (int)sizeof burst; i++) { r = r * 1103515245UL + 12345UL; burst[i] = (char)((r >> 16) & 0xff); }
            }
            n = 0; got[0] = 0;
            for (i = 0; i < 6000 && echoed < (int)sizeof burst; i++) {
                if (sent < (int)sizeof burst) {
                    int w = (int)write(m, burst + sent, sizeof burst - (size_t)sent);
                    if (w > 0) sent += w;
                }
                pump(&a, m, got, &n, sizeof got);
                echoed = n;
            }
            CHECK(sent == (int)sizeof burst);
            CHECK(echoed == (int)sizeof burst);
            CHECK(n >= (int)sizeof burst && memcmp(got, burst, sizeof burst) == 0);
            if (echoed != (int)sizeof burst) fprintf(stderr, "sent %d, echoed %d\n", sent, echoed);
            sm2_dte_free(d);
        } else fprintf(stderr, "%s\n", err);
        sm2_port_free(port);
        if (m >= 0) close(m);
    }
#endif

    sm2_exchange_free(x);
    sm2_loop_free(loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(cfg);
    sm2_plat_done();
    return TEST_DONE();
}
