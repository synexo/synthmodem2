/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The configuration file (see config.h).
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "config.h"

typedef struct { char *section, *key, *value; } entry;

struct sm2_cfg {
    entry *e;
    int n, cap;
    char **sec;
    int nsec, capsec;
};

static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (!d) abort();
    memcpy(d, s, n);
    return d;
}

int sm2_strcaseeq(const char *a, const char *b)
{
    for (; *a && *b; a++, b++)
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
    return *a == *b;
}

sm2_cfg *sm2_cfg_new(void)
{
    sm2_cfg *c = (sm2_cfg *)calloc(1, sizeof *c);
    if (!c) abort();
    return c;
}

void sm2_cfg_free(sm2_cfg *c)
{
    int i;
    if (!c) return;
    for (i = 0; i < c->n; i++) { free(c->e[i].section); free(c->e[i].key); free(c->e[i].value); }
    for (i = 0; i < c->nsec; i++) free(c->sec[i]);
    free(c->e);
    free(c->sec);
    free(c);
}

static void add_section(sm2_cfg *c, const char *s)
{
    int i;
    for (i = 0; i < c->nsec; i++)
        if (sm2_strcaseeq(c->sec[i], s)) return;
    if (c->nsec == c->capsec) {
        c->capsec = c->capsec ? c->capsec * 2 : 8;
        c->sec = (char **)realloc(c->sec, (size_t)c->capsec * sizeof *c->sec);
        if (!c->sec) abort();
    }
    c->sec[c->nsec++] = dupstr(s);
}

void sm2_cfg_set(sm2_cfg *c, const char *section, const char *key, const char *value)
{
    int i;
    add_section(c, section);
    for (i = 0; i < c->n; i++)
        if (sm2_strcaseeq(c->e[i].section, section) && sm2_strcaseeq(c->e[i].key, key)) {
            free(c->e[i].value);
            c->e[i].value = dupstr(value);
            return;
        }
    if (c->n == c->cap) {
        c->cap = c->cap ? c->cap * 2 : 16;
        c->e = (entry *)realloc(c->e, (size_t)c->cap * sizeof *c->e);
        if (!c->e) abort();
    }
    c->e[c->n].section = dupstr(section);
    c->e[c->n].key = dupstr(key);
    c->e[c->n].value = dupstr(value);
    c->n++;
}

const char *sm2_cfg_get(const sm2_cfg *c, const char *section, const char *key, const char *def)
{
    int i;
    for (i = 0; i < c->n; i++)
        if (sm2_strcaseeq(c->e[i].section, section) && sm2_strcaseeq(c->e[i].key, key))
            return c->e[i].value;
    return def;
}

long sm2_cfg_get_int(const sm2_cfg *c, const char *section, const char *key, long def, int *bad)
{
    const char *v = sm2_cfg_get(c, section, key, NULL);
    char *end;
    long r;
    if (!v) return def;
    r = strtol(v, &end, 0);
    if (end == v || *end) { if (bad) *bad = 1; return def; }
    return r;
}

int sm2_cfg_nsections(const sm2_cfg *c) { return c->nsec; }
const char *sm2_cfg_section(const sm2_cfg *c, int i) { return i >= 0 && i < c->nsec ? c->sec[i] : NULL; }

int sm2_cfg_nentries(const sm2_cfg *c, const char *section)
{
    int i, k = 0;
    for (i = 0; i < c->n; i++)
        if (sm2_strcaseeq(c->e[i].section, section)) k++;
    return k;
}

int sm2_cfg_entry(const sm2_cfg *c, const char *section, int idx, const char **key, const char **value)
{
    int i, k = 0;
    for (i = 0; i < c->n; i++)
        if (sm2_strcaseeq(c->e[i].section, section) && k++ == idx) {
            *key = c->e[i].key;
            *value = c->e[i].value;
            return 0;
        }
    return -1;
}

/* Trim in place; returns the start. */
static char *trim(char *s)
{
    char *e;
    while (isspace((unsigned char)*s)) s++;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

/* Cut a comment off the end of a line: a ';' or '#' after a blank.  One with
   no blank before it is part of the value, as in "password = a;b". */
static void uncomment(char *s)
{
    char *q;
    for (q = s; *q; q++)
        if ((*q == ';' || *q == '#') && q > s && (q[-1] == ' ' || q[-1] == '\t')) {
            *q = 0;
            return;
        }
}

/* Collapse runs of blanks in a section name to one space: "[port  a]" is "port a". */
static void squeeze(char *s)
{
    char *d = s;
    int blank = 0;
    for (; *s; s++) {
        if (isspace((unsigned char)*s)) { blank = 1; continue; }
        if (blank) { *d++ = ' '; blank = 0; }
        *d++ = *s;
    }
    *d = 0;
}

int sm2_cfg_load_string(sm2_cfg *c, const char *text, const char *name, char *err, int errlen)
{
    char section[128] = "general";
    char line[1024];
    int lineno = 0;
    const char *p = text;

    while (*p) {
        size_t n = strcspn(p, "\r\n");
        char *s, *eq;
        lineno++;
        if (n >= sizeof line) {
            snprintf(err, (size_t)errlen, "%s:%d: line too long", name, lineno);
            return -1;
        }
        memcpy(line, p, n);
        line[n] = 0;
        p += n;
        if (*p == '\r') p++;
        if (*p == '\n') p++;

        s = trim(line);
        if (!*s || *s == ';' || *s == '#') continue;
        uncomment(s);
        s = trim(s);
        if (*s == '[') {
            char *close = strchr(s, ']');
            if (!close || close[1]) {
                snprintf(err, (size_t)errlen, "%s:%d: bad section header", name, lineno);
                return -1;
            }
            *close = 0;
            s = trim(s + 1);
            if (!*s || strlen(s) >= sizeof section) {
                snprintf(err, (size_t)errlen, "%s:%d: bad section name", name, lineno);
                return -1;
            }
            squeeze(s);
            strcpy(section, s);
            add_section(c, section);
            continue;
        }
        eq = strchr(s, '=');
        if (!eq) {
            snprintf(err, (size_t)errlen, "%s:%d: expected key = value", name, lineno);
            return -1;
        }
        *eq = 0;
        if (!*trim(s)) {
            snprintf(err, (size_t)errlen, "%s:%d: missing key", name, lineno);
            return -1;
        }
        sm2_cfg_set(c, section, trim(s), trim(eq + 1));
    }
    return 0;
}

int sm2_cfg_load_file(sm2_cfg *c, const char *path, char *err, int errlen)
{
    FILE *f = fopen(path, "rb");
    char *buf;
    long len;
    int r;
    if (!f) { snprintf(err, (size_t)errlen, "%s: cannot open", path); return -1; }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (len < 0 || len > 4L * 1024 * 1024) {
        fclose(f);
        snprintf(err, (size_t)errlen, "%s: unreadable or too large", path);
        return -1;
    }
    buf = (char *)malloc((size_t)len + 1);
    if (!buf) abort();
    if (fread(buf, 1, (size_t)len, f) != (size_t)len) {
        fclose(f); free(buf);
        snprintf(err, (size_t)errlen, "%s: read error", path);
        return -1;
    }
    buf[len] = 0;
    fclose(f);
    r = sm2_cfg_load_string(c, buf, path, err, errlen);
    free(buf);
    return r;
}
