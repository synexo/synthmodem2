/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The gateway's menu (see menu.h).
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "menu.h"

#define OUTCAP 8192
#define LINECAP 256

struct sm2_menu {
    const sm2_menu_cfg *mc;
    char line[LINECAP];
    int  len;
    int  last_cr;               /* the last byte was CR: an LF after it is not a second Enter */
    sm2_target t;
    unsigned char out[OUTCAP];
    int  outlen;
};

static const char DEFAULT_BANNER[] =
    "\\n"
    "+-----------------------------------+\\n"
    "|      S Y N T H M O D E M  2       |\\n"
    "|          Telnet Gateway           |\\n"
    "+-----------------------------------+\\n"
    "\\n"
    "Connected at {bps} bps ({protocol}).\\n"
    "\\n"
    "Type a host or host:port to connect, HELP for more, QUIT to hang up.\\n";

void sm2_menu_cfg_default(sm2_menu_cfg *mc)
{
    memset(mc, 0, sizeof *mc);
    snprintf(mc->banner, sizeof mc->banner, "%s", DEFAULT_BANNER);
    snprintf(mc->prompt, sizeof mc->prompt, "CONNECT>");
    mc->port = 23;
    snprintf(mc->block, sizeof mc->block, "169.254.0.0/16");
    mc->idle = 300;
    mc->escape = 1;
}

static int yesno(const char *v, int *out)
{
    if (sm2_strcaseeq(v, "yes") || sm2_strcaseeq(v, "on") || sm2_strcaseeq(v, "true") || !strcmp(v, "1")) { *out = 1; return 0; }
    if (sm2_strcaseeq(v, "no") || sm2_strcaseeq(v, "off") || sm2_strcaseeq(v, "false") || !strcmp(v, "0")) { *out = 0; return 0; }
    return -1;
}

/* a.b.c.d[/bits] -> address and mask; 0 when it is one. */
static int cidr(const char *s, unsigned long *ip, unsigned long *mask)
{
    unsigned a, b, c, d, bits = 32;
    char tail[8];
    int n = sscanf(s, "%u.%u.%u.%u/%u%7s", &a, &b, &c, &d, &bits, tail);
    if (n == 4) {
        if (strspn(s, "0123456789.") != strlen(s)) return -1;
    } else if (n != 5) return -1;
    if (a > 255 || b > 255 || c > 255 || d > 255 || bits > 32) return -1;
    *mask = bits ? 0xFFFFFFFFUL << (32 - bits) & 0xFFFFFFFFUL : 0;
    *ip = ((unsigned long)a << 24 | (unsigned long)b << 16 | (unsigned long)c << 8 | d) & *mask;
    return 0;
}

/* Does one pattern match?  A name compares without case; *.domain matches
 * the domain's hosts (not the domain itself); an address or block matches
 * the host's IPv4 address. */
static int matches(const char *pat, const char *host, unsigned long ip)
{
    unsigned long net, mask;
    if (!cidr(pat, &net, &mask)) return ip && (ip & mask) == net;
    if (pat[0] == '*' && pat[1] == '.') {
        size_t hl = strlen(host), pl = strlen(pat + 1);
        return hl > pl && sm2_strcaseeq(host + hl - pl, pat + 1);
    }
    return sm2_strcaseeq(pat, host);
}

/* Any pattern in a space or comma separated list. */
static int any(const char *list, const char *host, unsigned long ip)
{
    char pat[256];
    const char *s = list;
    while (*s) {
        size_t n;
        s += strspn(s, " ,\t");
        n = strcspn(s, " ,\t");
        if (!n) break;
        if (n < sizeof pat) {
            memcpy(pat, s, n);
            pat[n] = 0;
            if (matches(pat, host, ip)) return 1;
        }
        s += n;
    }
    return 0;
}

static int check_list(const char *list, const char *key, char *err, int errlen)
{
    char pat[256];
    const char *s = list;
    while (*s) {
        size_t n;
        unsigned long a, m;
        s += strspn(s, " ,\t");
        n = strcspn(s, " ,\t");
        if (!n) break;
        if (n >= sizeof pat) { snprintf(err, (size_t)errlen, "[menu] %s: a pattern is too long", key); return -1; }
        memcpy(pat, s, n);
        pat[n] = 0;
        if (strchr(pat, '/') && cidr(pat, &a, &m)) {
            snprintf(err, (size_t)errlen, "[menu] %s: \"%s\" is not an address block (a.b.c.d/bits)", key, pat);
            return -1;
        }
        s += n;
    }
    return 0;
}

int sm2_menu_name_blocked(const sm2_menu_cfg *mc, const char *host)
{
    return any(mc->block, host, 0);
}

int sm2_menu_allowed(const sm2_menu_cfg *mc, const char *host, unsigned long ip)
{
    if (any(mc->block, host, ip)) return 0;
    return !mc->allow[0] || any(mc->allow, host, ip);
}

int sm2_menu_read_cfg(const sm2_cfg *cfg, sm2_menu_cfg *mc, char *err, int errlen)
{
    const char *v;
    int bad = 0;
    sm2_menu_cfg_default(mc);
    if (!cfg) return 0;
    v = sm2_cfg_get(cfg, "menu", "banner", NULL);
    if (v) {
        if (strlen(v) >= sizeof mc->banner) { snprintf(err, (size_t)errlen, "[menu] banner is too long"); return -1; }
        strcpy(mc->banner, v);
    }
    v = sm2_cfg_get(cfg, "menu", "prompt", NULL);
    if (v) {
        if (strlen(v) >= sizeof mc->prompt) { snprintf(err, (size_t)errlen, "[menu] prompt is too long"); return -1; }
        strcpy(mc->prompt, v);
    }
    mc->port = (int)sm2_cfg_get_int(cfg, "menu", "port", 23, &bad);
    if (bad || mc->port < 1 || mc->port > 65535) { snprintf(err, (size_t)errlen, "[menu] port: 1 to 65535"); return -1; }
    mc->idle = (int)sm2_cfg_get_int(cfg, "menu", "idle", 300, &bad);
    if (bad || mc->idle < 0) { snprintf(err, (size_t)errlen, "[menu] idle: seconds, 0 for never"); return -1; }
    if (yesno(sm2_cfg_get(cfg, "menu", "escape", "yes"), &mc->escape)) {
        snprintf(err, (size_t)errlen, "[menu] escape: use yes or no");
        return -1;
    }
    v = sm2_cfg_get(cfg, "menu", "allow", NULL);
    if (v) {
        if (strlen(v) >= sizeof mc->allow) { snprintf(err, (size_t)errlen, "[menu] allow is too long"); return -1; }
        strcpy(mc->allow, v);
    }
    v = sm2_cfg_get(cfg, "menu", "block", NULL);
    if (v) {
        if (strlen(v) >= sizeof mc->block) { snprintf(err, (size_t)errlen, "[menu] block is too long"); return -1; }
        strcpy(mc->block, v);
    }
    return check_list(mc->allow, "allow", err, errlen) || check_list(mc->block, "block", err, errlen) ? -1 : 0;
}

sm2_menu *sm2_menu_new(const sm2_menu_cfg *mc)
{
    sm2_menu *m = (sm2_menu *)calloc(1, sizeof *m);
    if (!m) abort();
    m->mc = mc;
    return m;
}

void sm2_menu_free(sm2_menu *m)
{
    if (!m) return;
    memset(m->t.password, 0, sizeof m->t.password);
    free(m);
}

static void put(sm2_menu *m, const char *s, size_t n)
{
    if (n > (size_t)(OUTCAP - m->outlen)) n = (size_t)(OUTCAP - m->outlen);
    memcpy(m->out + m->outlen, s, n);
    m->outlen += (int)n;
}

static void puts_(sm2_menu *m, const char *s) { put(m, s, strlen(s)); }

void sm2_menu_say(sm2_menu *m, const char *line)
{
    puts_(m, line);
    puts_(m, "\r\n");
}

void sm2_menu_prompt(sm2_menu *m)
{
    puts_(m, m->mc->prompt);
    puts_(m, " ");
    m->len = 0;
}

void sm2_menu_start(sm2_menu *m, const char *protocol, long bps)
{
    const char *s = m->mc->banner;
    char num[24];
    snprintf(num, sizeof num, "%ld", bps);
    while (*s) {
        if (s[0] == '\\' && s[1] == 'n') { puts_(m, "\r\n"); s += 2; }
        else if (!strncmp(s, "{protocol}", 10)) { puts_(m, protocol && *protocol ? protocol : "unknown"); s += 10; }
        else if (!strncmp(s, "{bps}", 5)) { puts_(m, num); s += 5; }
        else put(m, s++, 1);
    }
    sm2_menu_prompt(m);
}

static void help(sm2_menu *m)
{
    char l[128];
    sm2_menu_say(m, "");
    snprintf(l, sizeof l, "  host          connect to host, port %d", m->mc->port);
    sm2_menu_say(m, l);
    sm2_menu_say(m, "  host:port     connect to host on that port");
    sm2_menu_say(m, "  ssh:host      also telnets:, tls: and tcp:host:port");
    sm2_menu_say(m, "  QUIT          hang up");
    if (m->mc->escape)
        sm2_menu_say(m, "While connected, Ctrl+] on its own returns here.");
    sm2_menu_say(m, "");
}

/* A finished line: what does it ask for? */
static int line_done(sm2_menu *m)
{
    char err[200], *s = m->line, *e;
    m->line[m->len] = 0;
    while (isspace((unsigned char)*s)) s++;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    m->len = 0;
    if (!*s) { sm2_menu_prompt(m); return SM2_MENU_NOTHING; }
    if (sm2_strcaseeq(s, "quit") || sm2_strcaseeq(s, "exit") || sm2_strcaseeq(s, "bye") ||
        sm2_strcaseeq(s, "logoff")) {
        sm2_menu_say(m, "Goodbye.");
        return SM2_MENU_QUIT;
    }
    if (sm2_strcaseeq(s, "help") || !strcmp(s, "?")) { help(m); sm2_menu_prompt(m); return SM2_MENU_NOTHING; }

    memset(&m->t, 0, sizeof m->t);
    if (strchr(s, ':') && (!strncmp(s, "telnet:", 7) || !strncmp(s, "tcp:", 4) || !strncmp(s, "telnets:", 8) ||
                           !strncmp(s, "tls:", 4) || !strncmp(s, "ssh:", 4))) {
        if (sm2_target_parse(s, &m->t, err, sizeof err)) goto bad;
    } else {
        /* a bare host[:port], or [v6addr][:port] */
        char buf[LINECAP + 16];
        const char *colon = strchr(s, ':');
        int has_port = s[0] == '[' ? strstr(s, "]:") != NULL : colon != NULL;
        if (strchr(s, ' ') || (s[0] != '[' && colon && strchr(colon + 1, ':'))) goto bad;
        if (has_port) snprintf(buf, sizeof buf, "telnet:%s", s);
        else snprintf(buf, sizeof buf, "telnet:%s:%d", s, m->mc->port);
        if (sm2_target_parse(buf, &m->t, err, sizeof err)) goto bad;
    }
    return SM2_MENU_CONNECT;
bad:
    memset(&m->t, 0, sizeof m->t);
    sm2_menu_say(m, "That is not a host.  Type a host or host:port, or HELP.");
    sm2_menu_prompt(m);
    return SM2_MENU_NOTHING;
}

int sm2_menu_input(sm2_menu *m, const unsigned char *d, int n, int *used)
{
    int i;
    for (i = 0; i < n; i++) {
        unsigned char c = d[i] & 0x7F;        /* a 7-bit terminal's parity is not part of the name */
        if (c == '\n' && m->last_cr) { m->last_cr = 0; continue; }
        m->last_cr = c == '\r';
        if (c == '\r' || c == '\n') {
            int r;
            puts_(m, "\r\n");
            r = line_done(m);
            if (r != SM2_MENU_NOTHING) { *used = i + 1; return r; }
        } else if (c == 8 || c == 127) {
            if (m->len) { m->len--; puts_(m, "\b \b"); }
        } else if (c == 21 || c == 24) {      /* Ctrl+U, Ctrl+X: start the line again */
            while (m->len) { m->len--; puts_(m, "\b \b"); }
        } else if (c >= 32 && c < 127 && m->len < LINECAP - 1) {
            m->line[m->len++] = (char)c;
            put(m, (const char *)&c, 1);   /* the caller's terminal does not echo; we do */
        }
    }
    *used = n;
    return SM2_MENU_NOTHING;
}

const sm2_target *sm2_menu_target(const sm2_menu *m) { return &m->t; }

int sm2_menu_output(sm2_menu *m, unsigned char *buf, int max)
{
    int n = m->outlen < max ? m->outlen : max;
    memcpy(buf, m->out, (size_t)n);
    memmove(m->out, m->out + n, (size_t)(m->outlen - n));
    m->outlen -= n;
    return n;
}

int sm2_menu_pending(const sm2_menu *m) { return m->outlen; }
