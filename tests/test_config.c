/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The configuration parser.
 */
#include <string.h>
#include "config.h"
#include "test.h"

int main(void)
{
    sm2_cfg *c = sm2_cfg_new();
    char err[200];
    const char *k, *v;
    int bad = 0;
    const char *text =
        "; a comment\n"
        "log = debug\n"                     /* before any header: [general] */
        "# another\r\n"
        "[Port  Console]\n"
        "  dte = stdio  \n"
        "init = ATZ ; a comment after the value\n"
        "[phonebook]\n"
        "555-1234 = echo\n"
        "1 = telnet:bbs.example.com\n"
        "[empty]\n";

    CHECK(sm2_cfg_load_string(c, text, "t", err, sizeof err) == 0);
    CHECK(strcmp(sm2_cfg_get(c, "general", "log", ""), "debug") == 0);
    CHECK(strcmp(sm2_cfg_get(c, "port console", "DTE", ""), "stdio") == 0);
    CHECK(strcmp(sm2_cfg_get(c, "port console", "init", ""), "ATZ") == 0);
    CHECK(sm2_cfg_get(c, "port console", "missing", NULL) == NULL);
    CHECK(sm2_cfg_nsections(c) == 4);
    CHECK(strcmp(sm2_cfg_section(c, 1), "Port Console") == 0);
    CHECK(sm2_cfg_nentries(c, "phonebook") == 2);
    CHECK(sm2_cfg_entry(c, "phonebook", 0, &k, &v) == 0 && !strcmp(k, "555-1234") && !strcmp(v, "echo"));
    CHECK(sm2_cfg_entry(c, "phonebook", 1, &k, &v) == 0 && !strcmp(k, "1"));
    CHECK(sm2_cfg_entry(c, "phonebook", 2, &k, &v) == -1);
    CHECK(sm2_cfg_nentries(c, "empty") == 0);

    sm2_cfg_set(c, "general", "port", "6400");
    CHECK(sm2_cfg_get_int(c, "general", "port", 0, &bad) == 6400 && !bad);
    CHECK(sm2_cfg_get_int(c, "general", "log", 7, &bad) == 7 && bad);
    sm2_cfg_set(c, "general", "port", "23");
    CHECK(sm2_cfg_get_int(c, "general", "port", 0, NULL) == 23);
    sm2_cfg_free(c);

    c = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(c, "[x\n", "bad", err, sizeof err) == -1 && strstr(err, "bad:1:"));
    sm2_cfg_free(c);
    c = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(c, "[x]\nno equals here\n", "bad", err, sizeof err) == -1 && strstr(err, "bad:2:"));
    sm2_cfg_free(c);
    c = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(c,
        "[port a]   ; a comment after a section\n"
        "init = S0=1    ; answer on the first ring\n"
        "dte = tcp:127.0.0.1:5001\t# another\n"
        "password = a;b#c\n", "t", err, sizeof err) == 0);
    CHECK(strcmp(sm2_cfg_get(c, "port a", "init", ""), "S0=1") == 0);
    CHECK(strcmp(sm2_cfg_get(c, "port a", "dte", ""), "tcp:127.0.0.1:5001") == 0);
    CHECK(strcmp(sm2_cfg_get(c, "port a", "password", ""), "a;b#c") == 0);
    sm2_cfg_free(c);
    c = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(c, " = value\n", "bad", err, sizeof err) == -1);
    sm2_cfg_free(c);

    return TEST_DONE();
}
