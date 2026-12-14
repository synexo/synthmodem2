/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Settings on the command line (see cli.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cli.h"

/* The sections a configuration can have, by their first word(s), so a typo on
 * the command line is caught rather than ignored. */
static const char *const KINDS[] = {
    "general", "port", "phonebook", "service", "hunt", "listen", "peer", "sip account", "sip",
    "tls", "ssh", "line", "speaker", "record", "sound", "dashboard", "menu", NULL
};

static int known_section(const char *sec)
{
    int i;
    for (i = 0; KINDS[i]; i++) {
        size_t n = strlen(KINDS[i]);
        if (!strncmp(sec, KINDS[i], n) && (sec[n] == 0 || sec[n] == ' ')) return 1;
    }
    return 0;
}

/* Set a value in cli; the same key twice with different values is an error. */
static int put(sm2_cfg *cli, const char *sec, const char *key, const char *val, char *err, int errlen)
{
    const char *old = sm2_cfg_get(cli, sec, key, NULL);
    if (old && strcmp(old, val)) {
        snprintf(err, (size_t)errlen, "[%s] %s is given twice on the command line: \"%s\" and \"%s\"",
                 sec, key, old, val);
        return -1;
    }
    sm2_cfg_set(cli, sec, key, val);
    return 0;
}

int sm2_cli_set(sm2_cfg *cli, const char *spec, char *err, int errlen)
{
    char sec[256], key[128];
    const char *eq = strchr(spec, '='), *dot;
    size_t n, i;
    if (!eq) { snprintf(err, (size_t)errlen, "%s: write SECTION.KEY=VALUE", spec); return -1; }
    for (dot = eq; dot > spec && dot[-1] != '.'; dot--) ;
    if (dot == spec || dot - 1 == spec || dot == eq) {
        snprintf(err, (size_t)errlen, "%s: write SECTION.KEY=VALUE", spec);
        return -1;
    }
    n = (size_t)(dot - 1 - spec);
    if (n >= sizeof sec || (size_t)(eq - dot) >= sizeof key) { snprintf(err, (size_t)errlen, "%s: too long", spec); return -1; }
    memcpy(sec, spec, n);
    sec[n] = 0;
    for (i = 0; i < n; i++) {
        if (sec[i] == '.') sec[i] = ' ';
        else if (sec[i] >= 'A' && sec[i] <= 'Z') sec[i] = (char)(sec[i] - 'A' + 'a');
    }
    memcpy(key, dot, (size_t)(eq - dot));
    key[eq - dot] = 0;
    if (!known_section(sec)) {
        snprintf(err, (size_t)errlen, "%s: there is no section [%s]", spec, sec);
        return -1;
    }
    if (!strcmp(sec, "phonebook")) {
        snprintf(err, (size_t)errlen, "%s: give phonebook entries as --number NUMBER=TARGET", spec);
        return -1;
    }
    return put(cli, sec, key, eq + 1, err, errlen);
}

/* "LEFT=RIGHT" split at the first '='; right is NULL when there is none. */
static void split(const char *v, char *left, size_t llen, const char **right)
{
    const char *eq = strchr(v, '=');
    size_t n = eq ? (size_t)(eq - v) : strlen(v);
    if (n >= llen) n = llen - 1;
    memcpy(left, v, n);
    left[n] = 0;
    *right = eq ? eq + 1 : NULL;
}

static int listen_opt(sm2_cfg *cli, const char *v, char *err, int errlen)
{
    char addr[128], sec[160], target[512], *opt, *next;
    const char *rest;
    split(v, addr, sizeof addr, &rest);
    if (!addr[0] || !rest || !rest[0]) {
        snprintf(err, (size_t)errlen, "--listen %s: write [HOST:]PORT=TARGET[,raw][,bypass][,callers=N]", v);
        return -1;
    }
    snprintf(target, sizeof target, "%s", rest);
    snprintf(sec, sizeof sec, "listen %s", addr);
    opt = strchr(target, ',');
    if (opt) *opt++ = 0;
    if (put(cli, sec, "address", addr, err, errlen) || put(cli, sec, "target", target, err, errlen)) return -1;
    for (; opt && *opt; opt = next) {
        next = strchr(opt, ',');
        if (next) *next++ = 0;
        if (!strcmp(opt, "raw")) { if (put(cli, sec, "mode", "raw", err, errlen)) return -1; }
        else if (!strcmp(opt, "telnet")) { if (put(cli, sec, "mode", "telnet", err, errlen)) return -1; }
        else if (!strcmp(opt, "bypass")) { if (put(cli, sec, "bypass", "yes", err, errlen)) return -1; }
        else if (!strncmp(opt, "callers=", 8)) { if (put(cli, sec, "callers", opt + 8, err, errlen)) return -1; }
        else {
            snprintf(err, (size_t)errlen, "--listen %s: %s is not raw, telnet, bypass or callers=N", v, opt);
            return -1;
        }
    }
    return 0;
}

/* --peer and --sip: [HOST:]PORT[=TARGET] into listen and target. */
static int line_opt(sm2_cfg *cli, const char *sec, const char *v, char *err, int errlen)
{
    char addr[128];
    const char *target;
    split(v, addr, sizeof addr, &target);
    if (!addr[0]) { snprintf(err, (size_t)errlen, "--%s %s: write [HOST:]PORT[=TARGET]", sec, v); return -1; }
    if (put(cli, sec, "listen", addr, err, errlen)) return -1;
    return target && target[0] ? put(cli, sec, "target", target, err, errlen) : 0;
}

int sm2_cli_option(sm2_cfg *cli, int argc, char **argv, int *i, char *err, int errlen)
{
    static const char *const SHORT[] = { "--port", "--number", "-n", "--listen", "--peer", "--sip",
                                         "--log", "--record", "--set", NULL };
    const char *a = argv[*i], *v = NULL, *eq;
    char name[32];
    int k;

    if (strncmp(a, "--", 2) && strcmp(a, "-n")) return 0;
    eq = strchr(a, '=');
    /* the long form: --SECTION.KEY=VALUE (a dot before any '=') */
    {
        const char *dot = strchr(a + 2, '.');
        if (!strncmp(a, "--", 2) && dot && (!eq || dot < eq))
            return sm2_cli_set(cli, a + 2, err, errlen) ? -1 : 1;
    }
    /* the short forms: --opt VALUE or --opt=VALUE */
    snprintf(name, sizeof name, "%.*s", (int)(eq ? eq - a : (long)strlen(a)), a);
    for (k = 0; SHORT[k]; k++)
        if (!strcmp(name, SHORT[k])) break;
    if (!SHORT[k]) return 0;
    if (eq) v = eq + 1;
    else if (*i + 1 < argc) v = argv[++*i];
    else { snprintf(err, (size_t)errlen, "%s needs a value", name); return -1; }

    if (!strcmp(name, "--set")) return sm2_cli_set(cli, v, err, errlen) ? -1 : 1;
    if (!strcmp(name, "--log")) return put(cli, "general", "log", v, err, errlen) ? -1 : 1;
    if (!strcmp(name, "--record")) return put(cli, "record", "dir", v, err, errlen) ? -1 : 1;
    if (!strcmp(name, "--peer")) return line_opt(cli, "peer", v, err, errlen) ? -1 : 1;
    if (!strcmp(name, "--sip")) return line_opt(cli, "sip", v, err, errlen) ? -1 : 1;
    if (!strcmp(name, "--listen")) return listen_opt(cli, v, err, errlen) ? -1 : 1;
    if (!strcmp(name, "--port")) {
        char port[64], sec[80];
        const char *dte;
        split(v, port, sizeof port, &dte);
        if (!port[0] || strchr(port, ' ')) { snprintf(err, (size_t)errlen, "--port %s: write NAME[=DTE]", v); return -1; }
        snprintf(sec, sizeof sec, "port %s", port);
        return put(cli, sec, "dte", dte && dte[0] ? dte : "stdio", err, errlen) ? -1 : 1;
    }
    /* --number / -n */
    {
        char num[128];
        const char *target;
        split(v, num, sizeof num, &target);
        if (!num[0] || !target || !target[0]) {
            snprintf(err, (size_t)errlen, "%s %s: write NUMBER=TARGET", name, v);
            return -1;
        }
        return put(cli, "phonebook", num, target, err, errlen) ? -1 : 1;
    }
}

int sm2_cli_merge(sm2_cfg *cfg, const sm2_cfg *cli, const char *file, char *err, int errlen)
{
    int s, e;
    for (s = 0; s < sm2_cfg_nsections(cli); s++) {
        const char *sec = sm2_cfg_section(cli, s);
        for (e = 0; e < sm2_cfg_nentries(cli, sec); e++) {
            const char *key, *val, *old;
            sm2_cfg_entry(cli, sec, e, &key, &val);
            old = sm2_cfg_get(cfg, sec, key, NULL);
            if (old && strcmp(old, val)) {
                snprintf(err, (size_t)errlen, "[%s] %s is \"%s\" in %s but \"%s\" on the command line",
                         sec, key, old, file ? file : "the configuration", val);
                return -1;
            }
            sm2_cfg_set(cfg, sec, key, val);
        }
    }
    return 0;
}
