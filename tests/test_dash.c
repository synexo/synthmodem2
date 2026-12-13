/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The operator dashboard, in virtual time, with a port in a call to the echo
 * line:
 *   - the page and GET /api/status, which shows the call, the port and the
 *     echo pool in use;
 *   - hanging the call up from the dashboard (the port sees NO CARRIER), and
 *     the header a hang-up must carry;
 *   - with no password, requests that do not name this machine are refused;
 *   - with a password, the browser must give it;
 *   - listening beyond this machine needs a password.
 */
#include <stdlib.h>
#include <string.h>
#include "dash.h"
#include "log.h"
#include "loop.h"
#include "net.h"
#include "phonebook.h"
#include "port.h"
#include "test.h"
#include "harness.h"

typedef struct {
    sm2_loop *loop;
    sm2_sock s;
    char got[65536];
    int ngot, closed;
} client_t;

static void cl_read(void *ctx, sm2_sock s)
{
    client_t *c = (client_t *)ctx;
    char buf[4096];
    int n = sm2_sock_read(s, buf, sizeof buf);
    if (n < 0 && sm2_sock_would_block()) return;
    if (n <= 0) { sm2_loop_unwatch(c->loop, s); sm2_sock_close(s); c->closed = 1; return; }
    if (c->ngot + n > (int)sizeof c->got - 1) n = (int)sizeof c->got - 1 - c->ngot;
    memcpy(c->got + c->ngot, buf, (size_t)n);
    c->ngot += n;
    c->got[c->ngot] = 0;
}

static int cl_closed(void *ctx) { return ((client_t *)ctx)->closed; }

/* Send one request and run until the server has answered and closed. */
static const char *http(harness *h, sm2_loop *loop, int port, const char *req)
{
    static client_t c;
    char err[200];
    int refused, i;
    memset(&c, 0, sizeof c);
    c.loop = loop;
    c.s = sm2_tcp_connect_start("127.0.0.1", port, err, sizeof err);
    if (c.s == SM2_BAD_SOCK) return "";
    for (i = 0; i < 200 && sm2_tcp_connect_result(c.s, &refused, err, sizeof err) != 0; i++) sm2_sleep_ms(5);
    sm2_sleep_ms(10);
    sm2_sock_write(c.s, req, (int)strlen(req));
    sm2_loop_watch(loop, c.s, cl_read, &c);
    if (!run_cond(h, cl_closed, &c, 5)) {
        sm2_loop_unwatch(loop, c.s);
        sm2_sock_close(c.s);
        fprintf(stderr, "no answer to:\n%s\ngot:\n%s\n", req, c.got);
    }
    return c.got;
}

static int status_is(const char *resp, const char *code)
{
    return !strncmp(resp, "HTTP/1.1 ", 9) && !strncmp(resp + 9, code, 3);
}

int main(void)
{
    static harness h;
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_exchange *x;
    sm2_loop *loop;
    sm2_port *port;
    sm2_dash *d;
    char err[300], url[300], req[512];
    const char *r;
    int dp, pw, id;
    char *json;

    sm2_plat_init();
    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);
    loop = sm2_loop_new(1);

    CHECK(sm2_cfg_load_string(c, "[phonebook]\n5551234 = echo\n"
                                 "[port audio]\n"
                                 "[dashboard]\nlisten = 127.0.0.1:0\n", "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    CHECK(pb != NULL);
    if (!pb) return TEST_DONE();
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    CHECK(x != NULL);
    if (!x) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    port = sm2_port_new(x, "audio", c, "port audio", err, sizeof err);
    CHECK(port != NULL);
    if (!port) return TEST_DONE();
    h_attach(&h, loop, port);

    d = sm2_dash_new(x, c, err, sizeof err);
    CHECK(d != NULL);
    if (!d) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    dp = sm2_dash_port(d);
    CHECK(dp > 0);
    CHECK(strstr(sm2_dash_url(d), "http://127.0.0.1:") != NULL);

    /* idle: the page, and a status with no calls */
    r = http(&h, loop, dp, "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n");
    CHECK(status_is(r, "200"));
    CHECK(strstr(r, "Content-Security-Policy") != NULL);
    CHECK(strstr(r, "<html") != NULL);
    r = http(&h, loop, dp, "GET /api/status HTTP/1.1\r\nHost: 127.0.0.1:8080\r\n\r\n");
    CHECK(status_is(r, "200"));
    CHECK(strstr(r, "\"calls\":[]") != NULL);
    CHECK(strstr(r, "\"name\":\"audio\"") != NULL);

    /* a call to the echo line */
    CHECK(run_until(&h, "AT+MS=V22B\r", "OK", 2));
    CHECK(run_until(&h, "ATDT5551234\r", "CONNECT 2400", 40));
    r = http(&h, loop, dp, "GET /api/status HTTP/1.1\r\nHost: localhost\r\n\r\n");
    CHECK(status_is(r, "200"));
    CHECK(strstr(r, "\"number\":\"5551234\"") != NULL);
    CHECK(strstr(r, "\"state\":\"online\"") != NULL);
    CHECK(strstr(r, "\"name\":\"echo\",\"nodes\":4,\"busy\":1") != NULL);
    json = sm2_dash_json(x, 0);
    CHECK(json != NULL && strstr(json, "\"id\":") != NULL);
    id = json ? atoi(strstr(json, "\"id\":") + 5) : 0;
    free(json);
    CHECK(id > 0);

    /* a hang-up needs the header, a known call, and POST */
    snprintf(req, sizeof req, "POST /api/hangup?id=%d HTTP/1.1\r\nHost: localhost\r\nContent-Length: 0\r\n\r\n", id);
    CHECK(status_is(http(&h, loop, dp, req), "403"));
    snprintf(req, sizeof req, "GET /api/hangup?id=%d HTTP/1.1\r\nHost: localhost\r\n\r\n", id);
    CHECK(status_is(http(&h, loop, dp, req), "405"));
    CHECK(status_is(http(&h, loop, dp, "POST /api/hangup?id=9999 HTTP/1.1\r\nHost: localhost\r\n"
                                       "X-Synthmodem: 1\r\nContent-Length: 0\r\n\r\n"), "404"));
    CHECK(status_is(http(&h, loop, dp, "POST /api/hangup?xid=1 HTTP/1.1\r\nHost: localhost\r\n"
                                       "X-Synthmodem: 1\r\nContent-Length: 0\r\n\r\n"), "400"));
    h_clear(&h);
    snprintf(req, sizeof req, "POST /api/hangup?id=%d HTTP/1.1\r\nHost: localhost\r\nX-Synthmodem: 1\r\n"
                              "Content-Length: 0\r\n\r\n", id);
    r = http(&h, loop, dp, req);
    CHECK(status_is(r, "200") && strstr(r, "{\"ok\":true}"));
    CHECK(strstr(h.seen, "NO CARRIER") || run_until(&h, NULL, "NO CARRIER", 10));
    CHECK(!sm2_port_offhook(port));
    r = http(&h, loop, dp, "GET /api/status HTTP/1.1\r\nHost: localhost\r\n\r\n");
    CHECK(strstr(r, "\"calls\":[]") != NULL);

    /* no password: only requests that name this machine */
    CHECK(status_is(http(&h, loop, dp, "GET /api/status HTTP/1.1\r\nHost: evil.example\r\n\r\n"), "403"));
    CHECK(status_is(http(&h, loop, dp, "GET /api/status HTTP/1.1\r\n\r\n"), "403"));
    CHECK(status_is(http(&h, loop, dp, "GET /nothing HTTP/1.1\r\nHost: localhost\r\n\r\n"), "404"));
    CHECK(status_is(http(&h, loop, dp, "garbage\r\n\r\n"), "400"));
    sm2_dash_free(d);

    /* with a password */
    sm2_cfg_set(c, "dashboard", "password", "open sesame");
    d = sm2_dash_new(x, c, err, sizeof err);
    CHECK(d != NULL);
    if (d) {
        dp = sm2_dash_port(d);
        r = http(&h, loop, dp, "GET /api/status HTTP/1.1\r\nHost: localhost\r\n\r\n");
        CHECK(status_is(r, "401") && strstr(r, "WWW-Authenticate: Basic"));
        /* user:open sesame */
        CHECK(status_is(http(&h, loop, dp, "GET /api/status HTTP/1.1\r\nHost: localhost\r\n"
                                           "Authorization: Basic dXNlcjpvcGVuIHNlc2FtZQ==\r\n\r\n"), "200"));
        /* user:wrong */
        CHECK(status_is(http(&h, loop, dp, "GET /api/status HTTP/1.1\r\nHost: localhost\r\n"
                                           "Authorization: Basic dXNlcjp3cm9uZw==\r\n\r\n"), "401"));
        /* with a password, any Host is fine */
        CHECK(status_is(http(&h, loop, dp, "GET /api/status HTTP/1.1\r\nHost: modem.lan\r\n"
                                           "Authorization: Basic dXNlcjpvcGVuIHNlc2FtZQ==\r\n\r\n"), "200"));
        sm2_dash_free(d);
    }

    /* listening beyond this machine needs a password */
    CHECK(sm2_dash_check(c, url, sizeof url, &pw, err, sizeof err) == 0 && pw);
    sm2_cfg_set(c, "dashboard", "password", "");
    sm2_cfg_set(c, "dashboard", "listen", "0.0.0.0:8080");
    CHECK(sm2_dash_check(c, url, sizeof url, &pw, err, sizeof err) != 0);
    CHECK(sm2_dash_new(x, c, err, sizeof err) == NULL && err[0]);
    sm2_cfg_set(c, "dashboard", "listen", "9090");
    CHECK(sm2_dash_check(c, url, sizeof url, &pw, err, sizeof err) == 0 && !pw);
    CHECK(strstr(url, "127.0.0.1:9090") != NULL);
    sm2_cfg_set(c, "dashboard", "listen", "nonsense:port");
    CHECK(sm2_dash_check(c, url, sizeof url, &pw, err, sizeof err) != 0);

    sm2_port_free(port);
    sm2_exchange_free(x);
    sm2_loop_free(loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);
    sm2_plat_done();
    return TEST_DONE();
}
