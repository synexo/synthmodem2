/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The operator dashboard (see dash.h): a small HTTP/1.1 server on the loop,
 * one request per connection.
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "conn.h"
#include "dash.h"
#include "dashpage.h"
#include "log.h"
#include "net.h"
#include "sip.h"
#include "version.h"

#define REQ_MAX     16384     /* a request's head and body */
#define MAX_CLIENTS 32
#define IDLE_MS     10000     /* a client that sends no whole request in this long is dropped */
#define PUMP_MS     20

/* ---- a growing string ---- */

typedef struct { char *s; size_t n, cap; } buf;

static void b_add(buf *b, const char *s, size_t n)
{
    if (b->n + n + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 1024;
        while (cap < b->n + n + 1) cap *= 2;
        b->s = (char *)realloc(b->s, cap);
        if (!b->s) abort();
        b->cap = cap;
    }
    memcpy(b->s + b->n, s, n);
    b->n += n;
    b->s[b->n] = 0;
}

static void b_str(buf *b, const char *s) { b_add(b, s, strlen(s)); }

static void b_printf(buf *b, const char *fmt, ...)
{
    char tmp[512];
    va_list ap;
    int n;
    va_start(ap, fmt);
    n = vsnprintf(tmp, sizeof tmp, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof tmp) n = (int)sizeof tmp - 1;
    b_add(b, tmp, (size_t)n);
}

/* A JSON string, quoted and escaped. */
static void b_json(buf *b, const char *s)
{
    char esc[8];
    b_add(b, "\"", 1);
    for (; s && *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c == '"' || c == '\\') { esc[0] = '\\'; esc[1] = (char)c; b_add(b, esc, 2); }
        else if (c < 0x20 || c == 0x7f) { snprintf(esc, sizeof esc, "\\u%04x", c); b_add(b, esc, 6); }
        else if (c == '<' || c == '>' || c == '&') { snprintf(esc, sizeof esc, "\\u%04x", c); b_add(b, esc, 6); }
        else b_add(b, (const char *)&c, 1);
    }
    b_add(b, "\"", 1);
}

/* ---- the status ---- */

static const char *call_state(const sm2_call *c)
{
    switch (sm2_call_state_of(c)) {
    case SM2_CALL_RINGING: return "ringing";
    case SM2_CALL_UP: return "up";
    default: return "ending";
    }
}

static void end_rate(buf *b, const char *key, sm2_end *e)
{
    const char *mod = "";
    long bps = 0;
    if (e && e->ops->rate) bps = e->ops->rate(e, &mod);
    if (bps <= 0 && strcmp(mod, "data")) mod = "";
    b_printf(b, ",\"%s_mod\":", key);
    b_json(b, mod);
    b_printf(b, ",\"%s_bps\":%ld", key, bps > 0 ? bps : 0L);
}

char *sm2_dash_json(sm2_exchange *x, long long started_ms)
{
    buf b = { NULL, 0, 0 };
    long long now = sm2_loop_now(sm2_exchange_loop(x));
    sm2_call *c;
    sm2_pool_info pools[8];
    sm2_port_info ports[64];
    sm2_hunt_info hunts[64];
    sm2_listener_info ls[64];
    struct sm2_sip *sip = sm2_exchange_sip(x);
    int n, i, k, first;

    b_str(&b, "{\"version\":");
    b_json(&b, SM2_VERSION);
    b_printf(&b, ",\"uptime\":%lld", (now - started_ms) / 1000);

    b_str(&b, ",\"calls\":[");
    for (c = sm2_exchange_calls(x), first = 1; c; c = sm2_call_next(c), first = 0) {
        long long up = sm2_call_answered_at(c);
        if (!first) b_str(&b, ",");
        b_printf(&b, "{\"id\":%d,\"number\":", sm2_call_id(c));
        b_json(&b, sm2_call_number(c));
        b_str(&b, ",\"state\":");
        b_json(&b, call_state(c));
        b_printf(&b, ",\"data\":%s,\"caller\":", sm2_call_is_data(c) ? "true" : "false");
        b_json(&b, sm2_call_caller_name(c));
        b_str(&b, ",\"answerer\":");
        b_json(&b, sm2_call_answerer_name(c));
        b_str(&b, ",\"cid_number\":");
        b_json(&b, sm2_call_cid_number(c));
        b_str(&b, ",\"cid_name\":");
        b_json(&b, sm2_call_cid_name(c));
        b_printf(&b, ",\"seconds\":%lld,\"up_seconds\":%lld", (now - sm2_call_started(c)) / 1000,
                 up ? (now - up) / 1000 : 0LL);
        end_rate(&b, "caller", sm2_call_caller(c));
        end_rate(&b, "answerer", sm2_call_answerer(c));
        b_str(&b, "}");
    }
    b_str(&b, "]");

    b_str(&b, ",\"ports\":[");
    n = sm2_exchange_ports(x, ports, 64);
    for (i = 0; i < n; i++) {
        if (i) b_str(&b, ",");
        b_str(&b, "{\"name\":");
        b_json(&b, ports[i].name);
        b_str(&b, ",\"state\":");
        b_json(&b, ports[i].state);
        b_str(&b, ",\"detail\":");
        b_json(&b, ports[i].detail);
        b_str(&b, "}");
    }
    b_str(&b, "]");

    b_str(&b, ",\"pools\":[");
    n = sm2_exchange_pools(x, pools, 8);
    for (i = 0; i < n; i++) {
        if (i) b_str(&b, ",");
        b_str(&b, "{\"name\":");
        b_json(&b, pools[i].name);
        b_printf(&b, ",\"nodes\":%d,\"busy\":%d}", pools[i].nodes, pools[i].busy);
    }
    b_str(&b, "]");

    b_str(&b, ",\"hunts\":[");
    n = sm2_exchange_hunts(x, hunts, 64);
    for (i = 0; i < n; i++) {
        if (i) b_str(&b, ",");
        b_str(&b, "{\"name\":");
        b_json(&b, hunts[i].name);
        b_str(&b, ",\"members\":[");
        for (k = 0; k < hunts[i].n && k < 16; k++) {
            if (k) b_str(&b, ",");
            b_json(&b, hunts[i].members[k]);
        }
        b_str(&b, "]}");
    }
    b_str(&b, "]");

    b_str(&b, ",\"listeners\":[");
    n = sm2_exchange_listeners(x, ls, 64);
    for (i = 0; i < n; i++) {
        if (i) b_str(&b, ",");
        b_str(&b, "{\"name\":");
        b_json(&b, ls[i].name);
        b_str(&b, ",\"target\":");
        b_json(&b, ls[i].target);
        b_printf(&b, ",\"port\":%d,\"active\":%d,\"max\":%d,\"mode\":\"%s\",\"bypass\":%s}", ls[i].port,
                 ls[i].active, ls[i].max, ls[i].raw ? "raw" : "telnet", ls[i].bypass ? "true" : "false");
    }
    b_str(&b, "]");

    b_str(&b, ",\"sip\":");
    if (!sip) b_str(&b, "null");
    else {
        const char *name, *server;
        int reg, regd;
        b_printf(&b, "{\"port\":%d,\"accounts\":[", sm2_sip_port(sip));
        for (i = 0; sm2_sip_account_info(sip, i, &name, &server, &reg, &regd) == 0; i++) {
            if (i) b_str(&b, ",");
            b_str(&b, "{\"name\":");
            b_json(&b, name);
            b_str(&b, ",\"server\":");
            b_json(&b, server);
            b_printf(&b, ",\"registers\":%s,\"registered\":%s}", reg ? "true" : "false", regd ? "true" : "false");
        }
        b_str(&b, "]}");
    }
    b_str(&b, ",\"peer\":");
    if (sm2_exchange_peer_port(x) < 0) b_str(&b, "null");
    else b_printf(&b, "{\"port\":%d}", sm2_exchange_peer_port(x));
    b_str(&b, "}");
    return b.s;
}

/* ---- settings ---- */

typedef struct {
    char host[256];
    int port;
    char password[128];
} dash_cfg;

static int is_loopback(const char *host)
{
    return !strcmp(host, "localhost") || !strncmp(host, "127.", 4) || !strcmp(host, "::1");
}

static int read_cfg(const sm2_cfg *cfg, dash_cfg *dc, char *err, int errlen)
{
    const char *listen = sm2_cfg_get(cfg, "dashboard", "listen", "127.0.0.1:8080");
    memset(dc, 0, sizeof *dc);
    if (sm2_parse_hostport(listen, dc->host, sizeof dc->host, &dc->port) || dc->port < 0 || dc->port > 65535) {
        snprintf(err, (size_t)errlen, "[dashboard] listen: use [HOST:]PORT");
        return -1;
    }
    if (!dc->host[0]) snprintf(dc->host, sizeof dc->host, "127.0.0.1");   /* a bare port: this machine only */
    snprintf(dc->password, sizeof dc->password, "%s", sm2_cfg_get(cfg, "dashboard", "password", ""));
    if (!is_loopback(dc->host) && !dc->password[0]) {
        snprintf(err, (size_t)errlen,
                 "[dashboard] listen: other machines could reach %s, so set a password", dc->host);
        return -1;
    }
    return 0;
}

static void make_url(const dash_cfg *dc, int port, char *url, int len)
{
    const char *h = dc->host;
    if (!strcmp(h, "0.0.0.0") || !strcmp(h, "::") || !strcmp(h, "*")) h = "localhost";
    snprintf(url, (size_t)len, strchr(h, ':') ? "http://[%s]:%d/" : "http://%s:%d/", h, port);
}

static int has_section(const sm2_cfg *cfg)
{
    int i;
    for (i = 0; i < sm2_cfg_nsections(cfg); i++)
        if (sm2_strcaseeq(sm2_cfg_section(cfg, i), "dashboard")) return 1;
    return 0;
}

int sm2_dash_check(const sm2_cfg *cfg, char *url, int urllen, int *password, char *err, int errlen)
{
    dash_cfg dc;
    if (read_cfg(cfg, &dc, err, errlen)) return -1;
    make_url(&dc, dc.port, url, urllen);
    *password = dc.password[0] != 0;
    return 0;
}

/* ---- the server ---- */

typedef struct client client;

struct sm2_dash {
    sm2_exchange *x;
    sm2_loop *loop;
    dash_cfg cfg;
    sm2_sock sock;
    int ticker;
    long long started;
    char url[300];
    client *clients;
    int nclients;
};

struct client {
    sm2_dash *d;
    sm2_conn *conn;
    char req[REQ_MAX + 1];
    int reqlen, done;
    long long since;
    char *out;                 /* the response, sent as the connection takes it */
    int outlen, outoff;
    client *next;
};

static void client_free(client *c)
{
    sm2_dash *d = c->d;
    client **pp;
    for (pp = &d->clients; *pp; pp = &(*pp)->next)
        if (*pp == c) { *pp = c->next; break; }
    d->nclients--;
    if (c->conn) sm2_conn_close_after_flush(c->conn);
    free(c->out);
    free(c);
}

static void respond(client *c, int code, const char *type, const char *extra, const char *body, size_t len)
{
    buf b = { NULL, 0, 0 };
    const char *what = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 401 ? "Unauthorized"
                     : code == 403 ? "Forbidden" : code == 404 ? "Not Found" : code == 405 ? "Method Not Allowed"
                     : code == 413 ? "Payload Too Large" : "Error";
    b_printf(&b, "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\n", code, what, type,
             (unsigned long)len);
    b_str(&b, "Cache-Control: no-store\r\nConnection: close\r\nX-Content-Type-Options: nosniff\r\n"
              "X-Frame-Options: DENY\r\nReferrer-Policy: no-referrer\r\n"
              "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; "
              "style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'\r\n");
    if (extra) b_str(&b, extra);
    b_str(&b, "\r\n");
    if (len) b_add(&b, body, len);
    c->out = b.s;
    c->outlen = (int)b.n;
    c->outoff = 0;
    c->done = 1;
}

static void respond_text(client *c, int code, const char *extra, const char *text)
{
    respond(c, code, "text/plain; charset=utf-8", extra, text, strlen(text));
}

/* A header's value in the request head, or NULL: copied into out. */
static const char *header(const char *head, const char *name, char *out, int len)
{
    const char *p = strstr(head, "\r\n");
    size_t nl = strlen(name);
    while (p && p[2] && !(p[2] == '\r' && p[3] == '\n')) {
        const char *line = p + 2, *end = strstr(line, "\r\n");
        if (!end) break;
        if ((size_t)(end - line) > nl && line[nl] == ':') {
            size_t i;
            int match = 1;
            for (i = 0; i < nl; i++)
                if (tolower((unsigned char)line[i]) != tolower((unsigned char)name[i])) { match = 0; break; }
            if (match) {
                const char *v = line + nl + 1;
                int n;
                while (*v == ' ' || *v == '\t') v++;
                n = (int)(end - v);
                while (n > 0 && (v[n - 1] == ' ' || v[n - 1] == '\t')) n--;
                if (n >= len) n = len - 1;
                memcpy(out, v, (size_t)n);
                out[n] = 0;
                return out;
            }
        }
        p = end;
    }
    return NULL;
}

static int b64val(int ch)
{
    if (ch >= 'A' && ch <= 'Z') return ch - 'A';
    if (ch >= 'a' && ch <= 'z') return ch - 'a' + 26;
    if (ch >= '0' && ch <= '9') return ch - '0' + 52;
    if (ch == '+') return 62;
    if (ch == '/') return 63;
    return -1;
}

/* Base64 into out (NUL-terminated); -1 if it is not base64 or too long. */
static int b64decode(const char *in, char *out, int len)
{
    unsigned acc = 0;
    int bits = 0, n = 0;
    for (; *in && *in != '='; in++) {
        int v = b64val((unsigned char)*in);
        if (v < 0) return -1;
        acc = ((acc << 6) | (unsigned)v) & 0xffffu;   /* only the last 12 bits are ever read */
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            if (n + 1 >= len) return -1;
            out[n++] = (char)((acc >> bits) & 0xff);
        }
    }
    out[n] = 0;
    return n;
}

/* Compare without stopping at the first difference. */
static int same_secret(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b), i;
    unsigned diff = (unsigned)(la ^ lb);
    for (i = 0; i < la; i++) diff |= (unsigned char)a[i] ^ (unsigned char)b[i % (lb ? lb : 1)];
    return diff == 0 && la == lb;
}

static int authorised(const sm2_dash *d, const char *head)
{
    char h[512], dec[384], *colon;
    if (!d->cfg.password[0]) return 1;
    if (!header(head, "Authorization", h, sizeof h)) return 0;
    if (strncmp(h, "Basic ", 6) && strncmp(h, "basic ", 6)) return 0;
    if (b64decode(h + 6, dec, sizeof dec) < 0) return 0;
    colon = strchr(dec, ':');
    if (!colon) return 0;
    return same_secret(colon + 1, d->cfg.password);
}

/* With no password, only names for this machine: a page on another site
 * that points its own name at 127.0.0.1 is turned away. */
static int host_ok(const sm2_dash *d, const char *head)
{
    char h[300], name[300];
    const char *end;
    size_t n;
    if (d->cfg.password[0]) return 1;
    if (!header(head, "Host", h, sizeof h)) return 0;
    if (h[0] == '[') {
        end = strchr(h, ']');
        if (!end) return 0;
        n = (size_t)(end - h - 1);
        memcpy(name, h + 1, n);
    } else {
        end = strchr(h, ':');
        n = end ? (size_t)(end - h) : strlen(h);
        memcpy(name, h, n);
    }
    name[n] = 0;
    return is_loopback(name);
}

static void handle(client *c)
{
    sm2_dash *d = c->d;
    char method[16], target[512], path[512], cl[32], hdr[64];
    const char *q, *body;
    char *head_end = strstr(c->req, "\r\n\r\n");
    long clen = 0;
    int have_body;

    if (sscanf(c->req, "%15s %511s", method, target) != 2) { respond_text(c, 400, NULL, "bad request\n"); return; }
    if (header(c->req, "Content-Length", cl, sizeof cl)) clen = strtol(cl, NULL, 10);
    if (clen < 0 || clen > REQ_MAX) { respond_text(c, 413, NULL, "too large\n"); return; }
    body = head_end + 4;
    have_body = (int)(c->reqlen - (body - c->req));
    if (have_body < clen) return;                  /* the rest of the body is still coming */
    head_end[2] = 0;                               /* from here, header() reads the head only,
                                                    * its last line still ending in CRLF */

    if (!host_ok(d, c->req)) { respond_text(c, 403, NULL, "address this machine as localhost\n"); return; }
    if (!authorised(d, c->req)) {
        respond_text(c, 401, "WWW-Authenticate: Basic realm=\"synthmodem2\", charset=\"UTF-8\"\r\n",
                     "password needed\n");
        return;
    }
    q = strchr(target, '?');
    snprintf(path, sizeof path, "%.*s", (int)(q ? q - target : (long)strlen(target)), target);

    if (!strcmp(path, "/") || !strcmp(path, "/index.html")) {
        if (strcmp(method, "GET") && strcmp(method, "HEAD")) { respond_text(c, 405, "Allow: GET\r\n", "GET only\n"); return; }
        respond(c, 200, "text/html; charset=utf-8", NULL, SM2_DASH_PAGE, strcmp(method, "HEAD") ? strlen(SM2_DASH_PAGE) : 0);
    } else if (!strcmp(path, "/api/status")) {
        char *json;
        if (strcmp(method, "GET")) { respond_text(c, 405, "Allow: GET\r\n", "GET only\n"); return; }
        json = sm2_dash_json(d->x, d->started);
        respond(c, 200, "application/json", NULL, json, strlen(json));
        free(json);
    } else if (!strcmp(path, "/api/hangup")) {
        const char *idp = q ? strstr(q, "id=") : NULL;
        int id;
        if (strcmp(method, "POST")) { respond_text(c, 405, "Allow: POST\r\n", "POST only\n"); return; }
        if (!header(c->req, "X-Synthmodem", hdr, sizeof hdr)) {
            respond_text(c, 403, NULL, "send the header X-Synthmodem: 1\n");
            return;
        }
        if (!idp || (idp[-1] != '?' && idp[-1] != '&') || (id = atoi(idp + 3)) <= 0) {
            respond_text(c, 400, NULL, "say which call: ?id=N\n");
            return;
        }
        if (sm2_exchange_hangup(d->x, id)) {
            respond(c, 404, "application/json", NULL, "{\"ok\":false}", 12);
            return;
        }
        respond(c, 200, "application/json", NULL, "{\"ok\":true}", 11);
    } else respond_text(c, 404, NULL, "not found\n");
}

static void pump(client *c)
{
    while (c->out && c->outoff < c->outlen) {
        int n = sm2_conn_write(c->conn, (const unsigned char *)c->out + c->outoff, c->outlen - c->outoff);
        if (n <= 0) return;
        c->outoff += n;
    }
    if (c->out && c->outoff >= c->outlen) client_free(c);   /* closes once it has gone */
}

static void on_data(void *ctx, const unsigned char *d, int n)
{
    client *c = (client *)ctx;
    if (c->done) return;
    if (c->reqlen + n > REQ_MAX) {
        respond_text(c, 413, NULL, "too large\n");
        pump(c);
        return;
    }
    memcpy(c->req + c->reqlen, d, (size_t)n);
    c->reqlen += n;
    c->req[c->reqlen] = 0;
    if (!strstr(c->req, "\r\n\r\n")) return;
    handle(c);
    if (c->done) pump(c);
}

static void on_closed(void *ctx)
{
    client *c = (client *)ctx;
    sm2_conn_free(c->conn);
    c->conn = NULL;
    client_free(c);
}

static void on_accept(void *ctx, sm2_sock s)
{
    sm2_dash *d = (sm2_dash *)ctx;
    char peer[128];
    sm2_sock a;
    (void)s;
    while ((a = sm2_tcp_accept(d->sock, peer, sizeof peer)) != SM2_BAD_SOCK) {
        client *c;
        sm2_conn_sink sink;
        if (d->nclients >= MAX_CLIENTS) { sm2_sock_close(a); continue; }
        c = (client *)calloc(1, sizeof *c);
        if (!c) abort();
        c->d = d;
        c->since = sm2_now_ms();
        memset(&sink, 0, sizeof sink);
        sink.data = on_data;
        sink.closed = on_closed;
        sink.ctx = c;
        c->conn = sm2_conn_adopt(d->loop, a, SM2_CONN_RAW, peer, &sink);
        c->next = d->clients;
        d->clients = c;
        d->nclients++;
    }
}

/* Send what a full connection held back, and drop clients that went quiet. */
static void tick(void *ctx, long long now)
{
    sm2_dash *d = (sm2_dash *)ctx;
    client *c = d->clients, *next;
    long long real = sm2_now_ms();
    (void)now;
    for (; c; c = next) {
        next = c->next;
        if (c->done) pump(c);
        else if (real - c->since > IDLE_MS) client_free(c);
    }
}

sm2_dash *sm2_dash_new(sm2_exchange *x, const sm2_cfg *cfg, char *err, int errlen)
{
    sm2_dash *d;
    char why[200];
    err[0] = 0;
    if (!has_section(cfg)) return NULL;
    d = (sm2_dash *)calloc(1, sizeof *d);
    if (!d) abort();
    if (read_cfg(cfg, &d->cfg, err, errlen)) { free(d); return NULL; }
    d->x = x;
    d->loop = sm2_exchange_loop(x);
    d->started = sm2_loop_now(d->loop);
    d->sock = sm2_tcp_listen(d->cfg.host, d->cfg.port, why, sizeof why);
    if (d->sock == SM2_BAD_SOCK) {
        snprintf(err, (size_t)errlen, "[dashboard] listen: %s", why);
        free(d);
        return NULL;
    }
    sm2_loop_watch(d->loop, d->sock, on_accept, d);
    d->ticker = sm2_loop_add_ticker(d->loop, PUMP_MS, tick, d);
    make_url(&d->cfg, sm2_sock_local_port(d->sock), d->url, sizeof d->url);
    LOGI("dashboard", "at %s%s", d->url, d->cfg.password[0] ? " (password)" : "");
    return d;
}

void sm2_dash_free(sm2_dash *d)
{
    if (!d) return;
    while (d->clients) {
        client *c = d->clients;
        if (c->conn) { sm2_conn_free(c->conn); c->conn = NULL; }
        client_free(c);
    }
    sm2_loop_remove_ticker(d->loop, d->ticker);
    sm2_loop_unwatch(d->loop, d->sock);
    sm2_sock_close(d->sock);
    free(d);
}

int sm2_dash_port(const sm2_dash *d) { return d ? sm2_sock_local_port(d->sock) : -1; }
const char *sm2_dash_url(const sm2_dash *d) { return d ? d->url : ""; }
