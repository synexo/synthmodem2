/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Where a dialled number goes (see phonebook.h).
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "phonebook.h"

typedef struct { char number[64]; sm2_target t; } pb_entry;

struct sm2_phonebook {
    pb_entry *e;
    int n;
};

static const char *const KIND[] = { "none", "echo", "telnet", "tcp", "sip", "peer", "port", "hunt", "ppp", "slip",
                                    "telnets", "tls", "ssh", "menu" };

const char *sm2_target_kind_name(sm2_target_kind k)
{
    return (unsigned)k < sizeof KIND / sizeof KIND[0] ? KIND[k] : "?";
}

/* Dial strings carry punctuation and pauses that are not part of the number:
 * "555-1234", "(555) 123 4567", "9,5551234".  Strip them when the string is
 * a phone number at all; leave host names alone. */
static void normalise(const char *in, char *out, size_t len)
{
    const char *s;
    size_t n = 0;
    for (s = in; *s; s++)
        if (!strchr("0123456789*#-(), Ww", *s)) break;
    if (*s) {                                    /* not a phone number: trim only */
        while (isspace((unsigned char)*in)) in++;
        for (n = 0; in[n] && n < len - 1; n++) out[n] = in[n];
        while (n && isspace((unsigned char)out[n - 1])) n--;
        out[n] = 0;
        return;
    }
    for (s = in; *s && n < len - 1; s++)
        if (isdigit((unsigned char)*s) || *s == '*' || *s == '#') out[n++] = *s;
    out[n] = 0;
}

static int parse_port(const char *s, int *port)
{
    char *end;
    long v = strtol(s, &end, 10);
    if (end == s || *end || v < 1 || v > 65535) return -1;
    *port = (int)v;
    return 0;
}

/* host[:port], with [v6]:port allowed. */
static int host_port(const char *s, int defport, sm2_target *t, char *err, int errlen)
{
    const char *colon;
    size_t hl;
    t->port = defport;
    if (*s == '[') {
        const char *close = strchr(s, ']');
        if (!close) { snprintf(err, (size_t)errlen, "unclosed [ in \"%s\"", s); return -1; }
        hl = (size_t)(close - s - 1);
        if (hl == 0 || hl >= sizeof t->host) { snprintf(err, (size_t)errlen, "bad host in \"%s\"", s); return -1; }
        memcpy(t->host, s + 1, hl);
        t->host[hl] = 0;
        if (close[1] == ':') {
            if (parse_port(close + 2, &t->port)) { snprintf(err, (size_t)errlen, "bad port in \"%s\"", s); return -1; }
        } else if (close[1]) { snprintf(err, (size_t)errlen, "junk after ] in \"%s\"", s); return -1; }
        return 0;
    }
    colon = strrchr(s, ':');
    hl = colon ? (size_t)(colon - s) : strlen(s);
    if (hl == 0 || hl >= sizeof t->host) { snprintf(err, (size_t)errlen, "bad host in \"%s\"", s); return -1; }
    memcpy(t->host, s, hl);
    t->host[hl] = 0;
    if (strchr(t->host, ':')) { snprintf(err, (size_t)errlen, "write an IPv6 host as [addr]:port"); return -1; }
    if (colon && parse_port(colon + 1, &t->port)) { snprintf(err, (size_t)errlen, "bad port in \"%s\"", s); return -1; }
    if (!t->port) { snprintf(err, (size_t)errlen, "\"%s\" needs a port", s); return -1; }
    return 0;
}

static int prefix(const char *s, const char *p)
{
    size_t n = strlen(p);
    size_t i;
    for (i = 0; i < n; i++)
        if (tolower((unsigned char)s[i]) != p[i]) return 0;
    return 1;
}

/* ssh:[user[:password]@]host[:port] */
static int ssh_target(const char *s, sm2_target *t, char *err, int errlen)
{
    const char *at = strrchr(s, '@');
    if (at) {
        const char *colon = memchr(s, ':', (size_t)(at - s));
        size_t ul = colon ? (size_t)(colon - s) : (size_t)(at - s);
        if (ul == 0 || ul >= sizeof t->user) { snprintf(err, (size_t)errlen, "bad user in an ssh target"); return -1; }
        memcpy(t->user, s, ul);
        t->user[ul] = 0;
        if (colon) {
            size_t pl = (size_t)(at - colon - 1);
            if (pl >= sizeof t->password) { snprintf(err, (size_t)errlen, "password too long in an ssh target"); return -1; }
            memcpy(t->password, colon + 1, pl);
            t->password[pl] = 0;
        }
        s = at + 1;
    }
    return host_port(s, 22, t, err, errlen);
}

int sm2_target_parse(const char *s, sm2_target *t, char *err, int errlen)
{
    memset(t, 0, sizeof *t);
    while (isspace((unsigned char)*s)) s++;
    if (!*s) { snprintf(err, (size_t)errlen, "empty target"); return -1; }

    if (sm2_strcaseeq(s, "echo")) { t->kind = SM2_T_ECHO; return 0; }
    if (sm2_strcaseeq(s, "ppp"))  { t->kind = SM2_T_PPP; return 0; }
    if (sm2_strcaseeq(s, "slip")) { t->kind = SM2_T_SLIP; return 0; }
    if (sm2_strcaseeq(s, "menu")) { t->kind = SM2_T_MENU; return 0; }
    if (prefix(s, "telnet:")) { t->kind = SM2_T_TELNET; return host_port(s + 7, 23, t, err, errlen); }
    if (prefix(s, "tcp:"))    { t->kind = SM2_T_TCP;    return host_port(s + 4, 0, t, err, errlen); }
    if (prefix(s, "telnets:")) { t->kind = SM2_T_TELNETS; return host_port(s + 8, 992, t, err, errlen); }
    if (prefix(s, "tls:"))    { t->kind = SM2_T_TLS;    return host_port(s + 4, 0, t, err, errlen); }
    if (prefix(s, "ssh:"))    { t->kind = SM2_T_SSH;    return ssh_target(s + 4, t, err, errlen); }
    if (prefix(s, "peer:"))   { t->kind = SM2_T_PEER;   return host_port(s + 5, 6400, t, err, errlen); }
    if (prefix(s, "sip:")) {
        t->kind = SM2_T_SIP;
        if (!s[4] || strlen(s + 4) >= sizeof t->host) { snprintf(err, (size_t)errlen, "bad SIP address \"%s\"", s); return -1; }
        strcpy(t->host, s + 4);
        return 0;
    }
    if (prefix(s, "port:") || prefix(s, "hunt:")) {
        t->kind = prefix(s, "port:") ? SM2_T_PORT : SM2_T_HUNT;
        if (!s[5] || strlen(s + 5) >= sizeof t->name) { snprintf(err, (size_t)errlen, "bad name \"%s\"", s); return -1; }
        strcpy(t->name, s + 5);
        return 0;
    }
    if (prefix(s, "sound:")) {                /* a sound line answers as a port does */
        t->kind = SM2_T_PORT;
        if (!s[6] || strlen(s) >= sizeof t->name) { snprintf(err, (size_t)errlen, "bad name \"%s\"", s); return -1; }
        memcpy(t->name, "sound:", 6);
        strcpy(t->name + 6, s + 6);
        return 0;
    }
    /* tcpser style: host:port, or a host name with a dot in it */
    if (strchr(s, ':') || strchr(s, '.') || *s == '[') {
        t->kind = SM2_T_TELNET;
        return host_port(s, 23, t, err, errlen);
    }
    snprintf(err, (size_t)errlen, "\"%s\" is not a target", s);
    return -1;
}

void sm2_target_format(const sm2_target *t, char *buf, int len)
{
    const char *k = sm2_target_kind_name(t->kind);
    switch (t->kind) {
    case SM2_T_TELNET: case SM2_T_TCP: case SM2_T_PEER: case SM2_T_TELNETS: case SM2_T_TLS:
        snprintf(buf, (size_t)len, strchr(t->host, ':') ? "%s:[%s]:%d" : "%s:%s:%d", k, t->host, t->port);
        break;
    case SM2_T_SSH:            /* never the password */
        snprintf(buf, (size_t)len, strchr(t->host, ':') ? "ssh:%s%s[%s]:%d" : "ssh:%s%s%s:%d",
                 t->user, t->user[0] ? "@" : "", t->host, t->port);
        break;
    case SM2_T_SIP:  snprintf(buf, (size_t)len, "sip:%s", t->host); break;
    case SM2_T_PORT: case SM2_T_HUNT:
        if (t->kind == SM2_T_PORT && !strncmp(t->name, "sound:", 6)) snprintf(buf, (size_t)len, "%s", t->name);
        else snprintf(buf, (size_t)len, "%s:%s", k, t->name);
        break;
    default:         snprintf(buf, (size_t)len, "%s", k); break;
    }
}

sm2_phonebook *sm2_phonebook_new(const sm2_cfg *cfg, char *err, int errlen)
{
    sm2_phonebook *pb = (sm2_phonebook *)calloc(1, sizeof *pb);
    int i, n = sm2_cfg_nentries(cfg, "phonebook");
    if (!pb) abort();
    if (n) {
        pb->e = (pb_entry *)calloc((size_t)n, sizeof *pb->e);
        if (!pb->e) abort();
    }
    for (i = 0; i < n; i++) {
        const char *key, *value;
        char why[160];
        pb_entry *e = &pb->e[pb->n];
        sm2_cfg_entry(cfg, "phonebook", i, &key, &value);
        normalise(key, e->number, sizeof e->number);
        if (!e->number[0]) {
            snprintf(err, (size_t)errlen, "phonebook: empty number \"%s\"", key);
            sm2_phonebook_free(pb);
            return NULL;
        }
        if (sm2_target_parse(value, &e->t, why, sizeof why)) {
            snprintf(err, (size_t)errlen, "phonebook: %s: %s", key, why);
            sm2_phonebook_free(pb);
            return NULL;
        }
        pb->n++;
    }
    return pb;
}

void sm2_phonebook_free(sm2_phonebook *pb)
{
    if (!pb) return;
    free(pb->e);
    free(pb);
}

int sm2_phonebook_size(const sm2_phonebook *pb) { return pb->n; }

int sm2_phonebook_lookup(const sm2_phonebook *pb, const char *dial, sm2_target *t, char *err, int errlen)
{
    char num[256];
    int i;
    normalise(dial, num, sizeof num);
    if (!num[0]) { snprintf(err, (size_t)errlen, "no number dialled"); return -1; }
    for (i = 0; i < pb->n; i++)
        if (sm2_strcaseeq(pb->e[i].number, num)) { *t = pb->e[i].t; return 0; }
    /* a phone number nobody listed: the * entry, if there is one, with %s
     * standing for the number (* = sip:%s@provider) */
    if (num[strspn(num, "0123456789*#")] == 0)
        for (i = 0; i < pb->n; i++)
            if (!strcmp(pb->e[i].number, "*")) {
                char host[sizeof t->host], *pct;
                *t = pb->e[i].t;
                pct = strstr(t->host, "%s");
                if (pct) {
                    size_t pre = (size_t)(pct - t->host), nl = strlen(num), post = strlen(pct + 2);
                    if (pre + nl + post >= sizeof host) { snprintf(err, (size_t)errlen, "%s: too long", num); return -1; }
                    memcpy(host, t->host, pre);
                    memcpy(host + pre, num, nl);
                    memcpy(host + pre + nl, pct + 2, post + 1);
                    memcpy(t->host, host, pre + nl + post + 1);
                }
                return 0;
            }
    if (sm2_target_parse(num, t, err, errlen) == 0) return 0;
    /* a phone number nobody listed, with no * entry: the gateway's menu */
    if (num[strspn(num, "0123456789*#")] == 0) {
        memset(t, 0, sizeof *t);
        t->kind = SM2_T_MENU;
        return 0;
    }
    snprintf(err, (size_t)errlen, "%s is not in the phonebook", num);
    return -1;
}

const char *sm2_inbound_target(const char *target)
{
    return target && target[0] ? target : "menu";
}
