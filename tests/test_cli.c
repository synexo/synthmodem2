/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Settings on the command line: the long and short forms, and laying them
 * over a file's, where a setting given two ways is an error.
 */
#include <string.h>
#include "cli.h"
#include "test.h"

static int parse(sm2_cfg *cli, int argc, char **argv, char *err, int errlen)
{
    int i, r;
    for (i = 1; i < argc; i++) {
        r = sm2_cli_option(cli, argc, argv, &i, err, errlen);
        if (r <= 0) return r < 0 ? -1 : i;   /* -1: error, else where it stopped */
    }
    return 0;
}

#define GET(c, s, k) sm2_cfg_get(c, s, k, "")

int main(void)
{
    char err[300];
    sm2_cfg *cli = sm2_cfg_new(), *file;
    char *ok[] = { "x", "--port", "vcom=pty:/tmp/vmodem0", "--port.vcom.init=ATE0", "-n", "*=sip:%s@voip",
                   "--number=1=telnet:bbs.example.com", "--sip.account.voip.server=sip.example.com",
                   "--set", "Service.Echo.nodes=2", "--listen", "2001=peer:127.0.0.1:6400,raw,callers=1",
                   "--peer", "6400=tcp:127.0.0.1:9000", "--sip=5062", "--log", "debug", "--record", "calls",
                   "--port", "con" };
    char *other[] = { "x", "--fast" };
    char *twice[] = { "x", "--peer", "6400", "--peer.listen=6401" };
    char *same[] = { "x", "--peer", "6400", "--peer.listen=6400" };
    char *bad1[] = { "x", "--nosuch.key=1" };
    char *bad2[] = { "x", "--listen", "2001" };
    char *bad3[] = { "x", "--listen", "2001=echo,fast" };
    char *bad4[] = { "x", "--port" };
    char *bad5[] = { "x", "--phonebook.1=echo" };
    char *bad6[] = { "x", "--set", "nodot=1" };
    char *bad7[] = { "x", "-n", "123" };

    CHECK(parse(cli, (int)(sizeof ok / sizeof *ok), ok, err, sizeof err) == 0);
    CHECK(!strcmp(GET(cli, "port vcom", "dte"), "pty:/tmp/vmodem0"));
    CHECK(!strcmp(GET(cli, "port vcom", "init"), "ATE0"));
    CHECK(!strcmp(GET(cli, "port con", "dte"), "stdio"));
    CHECK(!strcmp(GET(cli, "phonebook", "*"), "sip:%s@voip"));
    CHECK(!strcmp(GET(cli, "phonebook", "1"), "telnet:bbs.example.com"));
    CHECK(!strcmp(GET(cli, "sip account voip", "server"), "sip.example.com"));
    CHECK(!strcmp(GET(cli, "service echo", "nodes"), "2"));
    CHECK(!strcmp(GET(cli, "listen 2001", "address"), "2001"));
    CHECK(!strcmp(GET(cli, "listen 2001", "target"), "peer:127.0.0.1:6400"));
    CHECK(!strcmp(GET(cli, "listen 2001", "mode"), "raw"));
    CHECK(!strcmp(GET(cli, "listen 2001", "callers"), "1"));
    CHECK(!strcmp(GET(cli, "peer", "listen"), "6400"));
    CHECK(!strcmp(GET(cli, "peer", "target"), "tcp:127.0.0.1:9000"));
    CHECK(!strcmp(GET(cli, "sip", "listen"), "5062"));
    CHECK(!strcmp(GET(cli, "sip", "target"), ""));
    CHECK(!strcmp(GET(cli, "general", "log"), "debug"));
    CHECK(!strcmp(GET(cli, "record", "dir"), "calls"));

    /* other options are left for main */
    CHECK(parse(cli, 2, other, err, sizeof err) == 1);

    /* the same key twice: fine with one value, an error with two */
    sm2_cfg_free(cli);
    cli = sm2_cfg_new();
    CHECK(parse(cli, 4, same, err, sizeof err) == 0);
    CHECK(parse(cli, 4, twice, err, sizeof err) == -1 && strstr(err, "twice"));

    /* mistakes */
    CHECK(parse(cli, 2, bad1, err, sizeof err) == -1 && strstr(err, "no section"));
    CHECK(parse(cli, 3, bad2, err, sizeof err) == -1);
    CHECK(parse(cli, 3, bad3, err, sizeof err) == -1 && strstr(err, "fast"));
    CHECK(parse(cli, 2, bad4, err, sizeof err) == -1 && strstr(err, "needs a value"));
    CHECK(parse(cli, 2, bad5, err, sizeof err) == -1 && strstr(err, "--number"));
    CHECK(parse(cli, 3, bad6, err, sizeof err) == -1);
    CHECK(parse(cli, 3, bad7, err, sizeof err) == -1);

    /* laid over a file: new settings join it, equal ones agree, different ones clash */
    sm2_cfg_free(cli);
    cli = sm2_cfg_new();
    file = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(file, "[peer]\nlisten = 6400\n[phonebook]\n1 = echo\n", "f.ini", err, sizeof err) == 0);
    CHECK(sm2_cli_set(cli, "peer.listen=6400", err, sizeof err) == 0);
    CHECK(sm2_cli_set(cli, "peer.target=echo", err, sizeof err) == 0);
    CHECK(sm2_cli_merge(file, cli, "f.ini", err, sizeof err) == 0);
    CHECK(!strcmp(GET(file, "peer", "target"), "echo"));
    CHECK(!strcmp(GET(file, "phonebook", "1"), "echo"));
    CHECK(sm2_cli_set(cli, "peer.calls=2", err, sizeof err) == 0);
    CHECK(sm2_cli_merge(file, cli, "f.ini", err, sizeof err) == 0);
    sm2_cfg_free(cli);
    cli = sm2_cfg_new();
    CHECK(sm2_cli_set(cli, "peer.listen=6401", err, sizeof err) == 0);
    CHECK(sm2_cli_merge(file, cli, "f.ini", err, sizeof err) == -1);
    CHECK(strstr(err, "f.ini") && strstr(err, "6400") && strstr(err, "6401"));
    CHECK(!strcmp(GET(file, "peer", "listen"), "6400"));   /* left as the file had it */

    sm2_cfg_free(cli);
    sm2_cfg_free(file);
    return TEST_DONE();
}
