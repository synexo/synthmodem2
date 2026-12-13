/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * SIP messages, SDP and digest (see sipmsg.h).
 */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "md5.h"
#include "plat.h"
#include "sipmsg.h"

static int ieq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

static int ieqn(const char *a, const char *b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return 0;
        if (!a[i]) return 1;
    }
    return 1;
}

static char *trim(char *s)
{
    char *e;
    while (*s == ' ' || *s == '\t') s++;
    e = s + strlen(s);
    while (e > s && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) *--e = 0;
    return s;
}

static const char *expand(const char *n)
{
    static const char *const map[][2] = {
        { "i", "Call-ID" }, { "m", "Contact" }, { "e", "Content-Encoding" }, { "l", "Content-Length" },
        { "c", "Content-Type" }, { "f", "From" }, { "s", "Subject" }, { "k", "Supported" },
        { "t", "To" }, { "v", "Via" }, { "o", "Event" }, { "r", "Refer-To" }
    };
    size_t i;
    if (n[0] && !n[1])
        for (i = 0; i < sizeof map / sizeof map[0]; i++)
            if (tolower((unsigned char)n[0]) == map[i][0][0]) return map[i][1];
    return n;
}

/* Headers whose values may come as a comma-separated list. */
static int is_list(const char *n)
{
    return ieq(n, "Via") || ieq(n, "Route") || ieq(n, "Record-Route") || ieq(n, "Contact");
}

static void add_hdr(sip_msg *m, const char *name, char *value)
{
    if (!is_list(name)) {
        if (m->nh < SIP_MAX_HDRS) { m->name[m->nh] = name; m->value[m->nh++] = trim(value); }
        return;
    }
    for (;;) {                          /* split on commas outside quotes and <> */
        char *p = value;
        int q = 0, a = 0;
        for (; *p; p++) {
            if (*p == '"' && (p == value || p[-1] != '\\')) q = !q;
            else if (!q && *p == '<') a = 1;
            else if (!q && *p == '>') a = 0;
            else if (!q && !a && *p == ',') break;
        }
        if (*p) *p++ = 0;
        else p = NULL;
        value = trim(value);
        if (*value && m->nh < SIP_MAX_HDRS) { m->name[m->nh] = name; m->value[m->nh++] = value; }
        if (!p) break;
        value = p;
    }
}

int sip_parse(sip_msg *m, const char *data, int n)
{
    char *t = m->text, *body, *line, *next, *sp;
    const char *cl;
    int i;
    m->request = m->code = m->nh = m->blen = 0;            /* text is not cleared: it is overwritten */
    m->method = m->uri = m->reason = m->body = NULL;
    if (n <= 0 || n > SIP_MAX_MSG) return -1;
    memcpy(t, data, (size_t)n);
    t[n] = 0;
    body = strstr(t, "\r\n\r\n");
    if (body) { *body = 0; body += 4; }
    else if ((body = strstr(t, "\n\n")) != NULL) { *body = 0; body += 2; }
    else body = t + strlen(t);
    /* unfold continuation lines */
    {
        int w = 0;
        for (i = 0; t[i]; ) {
            int k = i;
            if (t[k] == '\r') k++;
            if (t[k] == '\n' && (t[k + 1] == ' ' || t[k + 1] == '\t')) {   /* a fold: one space */
                k++;
                while (t[k] == ' ' || t[k] == '\t') k++;
                while (w && (t[w - 1] == ' ' || t[w - 1] == '\t')) w--;
                t[w++] = ' ';
                i = k;
                continue;
            }
            t[w++] = t[i++];
        }
        t[w] = 0;
    }
    line = t;
    next = strchr(line, '\n');
    if (next) *next++ = 0;
    line = trim(line);
    if (!strncmp(line, "SIP/2.0 ", 8)) {
        m->code = atoi(line + 8);
        if (m->code < 100 || m->code > 699) return -1;
        sp = strchr(line + 8, ' ');
        m->reason = sp ? trim(sp + 1) : "";
    } else {
        char *u, *v;
        sp = strchr(line, ' ');
        if (!sp) return -1;
        *sp = 0;
        u = sp + 1;
        v = strrchr(u, ' ');
        if (!v || strncmp(v + 1, "SIP/2.0", 7)) return -1;
        *v = 0;
        m->request = 1;
        m->method = line;
        m->uri = trim(u);
        if (!m->method[0] || !m->uri[0]) return -1;
    }
    while (next && *next) {
        char *colon;
        line = next;
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        colon = strchr(line, ':');
        if (!colon) continue;
        *colon = 0;
        add_hdr(m, expand(trim(line)), colon + 1);
    }
    m->body = body;
    m->blen = (int)(t + n - body);
    if (m->blen < 0) m->blen = 0;
    cl = sip_get(m, "Content-Length");
    if (cl) {
        int l = atoi(cl);
        if (l >= 0 && l < m->blen) m->blen = l;
    }
    return 0;
}

const char *sip_get_n(const sip_msg *m, const char *name, int n)
{
    int i;
    for (i = 0; i < m->nh; i++)
        if (ieq(m->name[i], name) && n-- == 0) return m->value[i];
    return NULL;
}

const char *sip_get(const sip_msg *m, const char *name) { return sip_get_n(m, name, 0); }

int sip_count(const sip_msg *m, const char *name)
{
    int i, n = 0;
    for (i = 0; i < m->nh; i++)
        if (ieq(m->name[i], name)) n++;
    return n;
}

unsigned long sip_cseq(const sip_msg *m, char *method, int len)
{
    const char *v = sip_get(m, "CSeq");
    char *end;
    unsigned long n;
    if (method && len) method[0] = 0;
    if (!v) return 0;
    n = strtoul(v, &end, 10);
    while (*end == ' ' || *end == '\t') end++;
    if (method) snprintf(method, (size_t)len, "%s", end);
    return n;
}

int sip_param(const char *v, const char *name, char *out, int len)
{
    const char *p = v;
    int q = 0, a = 0;
    size_t nl = strlen(name);
    if (out && len) out[0] = 0;
    for (; *p; p++) {
        if (*p == '"') q = !q;
        else if (!q && *p == '<') a = 1;
        else if (!q && *p == '>') a = 0;
        else if (!q && !a && *p == ';') {
            const char *s = p + 1;
            while (*s == ' ') s++;
            if (ieqn(s, name, nl) && (s[nl] == '=' || s[nl] == ';' || s[nl] == 0 || s[nl] == ' ')) {
                const char *val = s + nl, *e;
                int n;
                while (*val == ' ') val++;
                if (*val != '=') return 1;
                val++;
                while (*val == ' ') val++;
                if (*val == '"') { val++; e = strchr(val, '"'); if (!e) e = val + strlen(val); }
                else { e = val; while (*e && *e != ';' && *e != ' ' && *e != ',') e++; }
                n = (int)(e - val);
                if (out && len) { if (n >= len) n = len - 1; memcpy(out, val, (size_t)n); out[n] = 0; }
                return 1;
            }
        }
    }
    return 0;
}

void sip_uri_of(const char *v, char *out, int len)
{
    const char *a = strchr(v, '<'), *e;
    int n;
    if (a) {
        a++;
        e = strchr(a, '>');
        if (!e) e = a + strlen(a);
    } else {
        a = v;
        while (*a == ' ') a++;
        e = a;
        while (*e && *e != ';' && *e != ' ') e++;
    }
    n = (int)(e - a);
    if (n >= len) n = len - 1;
    memcpy(out, a, (size_t)n);
    out[n] = 0;
}

int sip_uri_parse(const char *uri, sip_uri *u)
{
    const char *p = uri, *at, *hend, *e;
    int n;
    memset(u, 0, sizeof *u);
    if (ieqn(p, "sip:", 4)) p += 4;
    else if (ieqn(p, "sips:", 5)) p += 5;
    else return -1;
    e = p + strcspn(p, ";?>");
    at = memchr(p, '@', (size_t)(e - p));
    if (at) {
        const char *pw = memchr(p, ':', (size_t)(at - p));
        n = (int)((pw ? pw : at) - p);
        if (n >= (int)sizeof u->user) return -1;
        memcpy(u->user, p, (size_t)n);
        u->user[n] = 0;
        p = at + 1;
    }
    if (*p == '[') {
        hend = strchr(p, ']');
        if (!hend || hend > e) return -1;
        n = (int)(hend - p - 1);
        if (n <= 0 || n >= (int)sizeof u->host) return -1;
        memcpy(u->host, p + 1, (size_t)n);
        u->host[n] = 0;
        p = hend + 1;
    } else {
        hend = p;
        while (hend < e && *hend != ':') hend++;
        n = (int)(hend - p);
        if (n <= 0 || n >= (int)sizeof u->host) return -1;
        memcpy(u->host, p, (size_t)n);
        u->host[n] = 0;
        p = hend;
    }
    if (p < e && *p == ':') {
        u->port = atoi(p + 1);
        if (u->port <= 0 || u->port > 65535) return -1;
    }
    if (*e == ';') {
        const char *pe = e + strcspn(e, "?>");
        n = (int)(pe - e);
        if (n >= (int)sizeof u->params) n = (int)sizeof u->params - 1;
        memcpy(u->params, e, (size_t)n);
        u->params[n] = 0;
    }
    return 0;
}

void sip_token(char *out, int len)
{
    static unsigned long long s;
    static const char hex[] = "0123456789abcdef";
    int i;
    if (!s) s = (unsigned long long)sm2_now_ms() * 6364136223846793005ULL ^ (unsigned long long)(size_t)out ^ (unsigned long long)rand();
    for (i = 0; i < len - 1; i++) {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        out[i] = hex[(s >> 20) & 15];
    }
    out[len - 1] = 0;
}

/* ---- building ---- */

void sip_buf_init(sip_buf *b, char *p, int cap)
{
    b->p = p;
    b->cap = cap;
    b->len = 0;
    b->over = 0;
    if (cap) p[0] = 0;
}

void sip_add(sip_buf *b, const char *fmt, ...)
{
    va_list ap;
    int n;
    if (b->over) return;
    va_start(ap, fmt);
    n = vsnprintf(b->p + b->len, (size_t)(b->cap - b->len), fmt, ap);
    va_end(ap);
    if (n < 0 || n >= b->cap - b->len) { b->over = 1; b->p[b->len] = 0; return; }
    b->len += n;
}

/* ---- SDP ---- */

int sip_sdp_parse(const char *body, int len, sip_sdp *s)
{
    char text[SIP_MAX_MSG + 1], *line, *next, sess_addr[64] = "";
    int in_audio = 0, seen_audio = 0, i;
    memset(s, 0, sizeof *s);
    if (len <= 0) return -1;
    if (len > SIP_MAX_MSG) len = SIP_MAX_MSG;
    memcpy(text, body, (size_t)len);
    text[len] = 0;
    for (line = text; line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        line = trim(line);
        if (line[0] == 'm' && line[1] == '=') {
            in_audio = 0;
            if (!seen_audio && !strncmp(line + 2, "audio ", 6)) {
                char *f = line + 8, *tok;
                in_audio = seen_audio = 1;
                s->port = atoi(f);
                tok = strchr(f, ' ');                    /* the profile */
                if (tok) tok = strchr(tok + 1, ' ');     /* the formats */
                while (tok && *tok) {
                    int pt;
                    while (*tok == ' ') tok++;
                    if (!*tok) break;
                    pt = atoi(tok);
                    if (pt == 0) s->pcmu = 1;
                    if (pt == 8) s->pcma = 1;
                    tok = strchr(tok, ' ');
                }
            }
        } else if (line[0] == 'c' && line[1] == '=') {
            char *a = strstr(line, "IP4 ");
            if (a) {
                a = trim(a + 4);
                for (i = 0; a[i] && a[i] != '/' && a[i] != ' '; i++) {}
                a[i] = 0;
                snprintf(in_audio ? s->addr : sess_addr, sizeof s->addr, "%s", a);
            }
        } else if (in_audio && !strncmp(line, "a=rtpmap:", 9)) {
            char *n = strchr(line, ' ');
            if (n && ieqn(n + 1, "PCMU/8000", 9)) s->pcmu = 1;
            if (n && ieqn(n + 1, "PCMA/8000", 9)) s->pcma = 1;
        }
    }
    if (!s->addr[0]) snprintf(s->addr, sizeof s->addr, "%s", sess_addr);
    return seen_audio ? 0 : -1;
}

void sip_sdp_build(sip_buf *b, const char *addr, int port, int law, unsigned long session)
{
    sip_add(b, "v=0\r\no=synthmodem2 %lu %lu IN IP4 %s\r\ns=synthmodem2\r\nc=IN IP4 %s\r\nt=0 0\r\n",
            session, session, addr, addr);
    if (law < 0) sip_add(b, "m=audio %d RTP/AVP 0 8\r\na=rtpmap:0 PCMU/8000\r\na=rtpmap:8 PCMA/8000\r\n", port);
    else sip_add(b, "m=audio %d RTP/AVP %d\r\na=rtpmap:%d %s/8000\r\n", port, law, law, law == 8 ? "PCMA" : "PCMU");
    sip_add(b, "a=ptime:20\r\na=sendrecv\r\n");
}

/* ---- digest ---- */

static void dparam(const char *v, const char *name, char *out, int len)
{
    const char *p = v;
    size_t nl = strlen(name);
    out[0] = 0;
    while (*p) {
        while (*p == ' ' || *p == ',' || *p == '\t') p++;
        if (ieqn(p, name, nl) && (p[nl] == '=' || p[nl] == ' ')) {
            const char *val = p + nl, *e;
            int n;
            while (*val == ' ') val++;
            if (*val == '=') val++;
            while (*val == ' ') val++;
            if (*val == '"') { val++; e = strchr(val, '"'); if (!e) e = val + strlen(val); }
            else { e = val; while (*e && *e != ',' && *e != ' ') e++; }
            n = (int)(e - val);
            if (n >= len) n = len - 1;
            memcpy(out, val, (size_t)n);
            out[n] = 0;
            return;
        }
        /* skip this parameter */
        while (*p && *p != ',' && *p != '"') p++;
        if (*p == '"') { p++; while (*p && *p != '"') p++; if (*p) p++; while (*p && *p != ',') p++; }
    }
}

int sip_challenge_parse(const char *v, sip_challenge *c)
{
    char st[16];
    memset(c, 0, sizeof *c);
    while (*v == ' ') v++;
    if (!ieqn(v, "Digest", 6)) return -1;
    v += 6;
    dparam(v, "realm", c->realm, sizeof c->realm);
    dparam(v, "nonce", c->nonce, sizeof c->nonce);
    dparam(v, "opaque", c->opaque, sizeof c->opaque);
    dparam(v, "algorithm", c->algorithm, sizeof c->algorithm);
    dparam(v, "qop", c->qop, sizeof c->qop);
    dparam(v, "stale", st, sizeof st);
    c->stale = ieq(st, "true");
    if (!c->nonce[0]) return -1;
    if (c->algorithm[0] && !ieq(c->algorithm, "MD5") && !ieq(c->algorithm, "MD5-sess")) return -1;
    if (c->qop[0]) {                    /* we answer qop=auth, or none */
        char q[64], *t;
        int ok = 0;
        snprintf(q, sizeof q, "%s", c->qop);
        for (t = strtok(q, ", "); t; t = strtok(NULL, ", "))
            if (ieq(t, "auth")) ok = 1;
        if (!ok) return -1;
    }
    return 0;
}

void sip_authorize(const sip_challenge *c, const char *method, const char *uri,
                   const char *user, const char *pass, unsigned nc, const char *cnonce,
                   char *out, int len)
{
    char a1[600], ha1[33], a2[400], ha2[33], r[800], resp[33], ncs[9];
    sip_buf b;
    snprintf(a1, sizeof a1, "%s:%s:%s", user, c->realm, pass);
    sm2_md5_hex(a1, ha1);
    if (ieq(c->algorithm, "MD5-sess")) {
        snprintf(a1, sizeof a1, "%s:%s:%s", ha1, c->nonce, cnonce);
        sm2_md5_hex(a1, ha1);
    }
    snprintf(a2, sizeof a2, "%s:%s", method, uri);
    sm2_md5_hex(a2, ha2);
    snprintf(ncs, sizeof ncs, "%08x", nc);
    if (c->qop[0]) snprintf(r, sizeof r, "%s:%s:%s:%s:auth:%s", ha1, c->nonce, ncs, cnonce, ha2);
    else snprintf(r, sizeof r, "%s:%s:%s", ha1, c->nonce, ha2);
    sm2_md5_hex(r, resp);
    sip_buf_init(&b, out, len);
    sip_add(&b, "Digest username=\"%s\", realm=\"%s\", nonce=\"%s\", uri=\"%s\", response=\"%s\"",
            user, c->realm, c->nonce, uri, resp);
    if (c->algorithm[0]) sip_add(&b, ", algorithm=%s", c->algorithm);
    if (c->opaque[0]) sip_add(&b, ", opaque=\"%s\"", c->opaque);
    if (c->qop[0]) sip_add(&b, ", qop=auth, nc=%s, cnonce=\"%s\"", ncs, cnonce);
}
