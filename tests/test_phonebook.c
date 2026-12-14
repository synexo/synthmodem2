/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Targets and the phonebook.
 */
#include <string.h>
#include "phonebook.h"
#include "test.h"

static int parses(const char *s, sm2_target_kind kind, const char *host, int port)
{
    sm2_target t;
    char err[200];
    if (sm2_target_parse(s, &t, err, sizeof err)) { fprintf(stderr, "%s: %s\n", s, err); return 0; }
    return t.kind == kind && (!host || !strcmp(t.host, host)) && t.port == port;
}

static int fails(const char *s)
{
    sm2_target t;
    char err[200];
    return sm2_target_parse(s, &t, err, sizeof err) == -1;
}

int main(void)
{
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_target t;
    char err[200], buf[300];

    CHECK(parses("echo", SM2_T_ECHO, NULL, 0));
    CHECK(parses("ECHO", SM2_T_ECHO, NULL, 0));
    CHECK(parses("telnet:bbs.example.com", SM2_T_TELNET, "bbs.example.com", 23));
    CHECK(parses("telnet:bbs.example.com:2323", SM2_T_TELNET, "bbs.example.com", 2323));
    CHECK(parses("Telnet:[::1]:23", SM2_T_TELNET, "::1", 23));
    CHECK(parses("tcp:10.0.0.5:5000", SM2_T_TCP, "10.0.0.5", 5000));
    CHECK(parses("peer:otherhost", SM2_T_PEER, "otherhost", 6400));
    CHECK(parses("sip:modem@192.168.1.50", SM2_T_SIP, "modem@192.168.1.50", 0));
    CHECK(parses("port:dosbox", SM2_T_PORT, NULL, 0));
    CHECK(parses("hunt:bbs", SM2_T_HUNT, NULL, 0));
    CHECK(parses("bbs.example.com", SM2_T_TELNET, "bbs.example.com", 23));
    CHECK(parses("bbs.example.com:6502", SM2_T_TELNET, "bbs.example.com", 6502));
    CHECK(parses("192.168.1.2", SM2_T_TELNET, "192.168.1.2", 23));
    CHECK(fails(""));
    CHECK(fails("tcp:host"));                 /* raw TCP needs a port */
    CHECK(fails("telnet:host:0"));
    CHECK(fails("telnet:host:70000"));
    CHECK(fails("telnet:host:23x"));
    CHECK(fails("telnet:::1"));               /* IPv6 must be bracketed */
    CHECK(fails("5551234"));                  /* a bare number is not a target */
    CHECK(fails("port:"));
    CHECK(fails("hunt:"));

    CHECK(sm2_target_parse("telnet:[::1]:23", &t, err, sizeof err) == 0);
    sm2_target_format(&t, buf, sizeof buf);
    CHECK(strcmp(buf, "telnet:[::1]:23") == 0);

    CHECK(sm2_cfg_load_string(c,
        "[phonebook]\n"
        "555-1234 = echo\n"
        "1 = telnet:bbs.example.com:2323\n"
        "*70 = tcp:localhost:9000\n", "pb", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    CHECK(pb != NULL);
    if (pb) {
        CHECK(sm2_phonebook_size(pb) == 3);
        CHECK(sm2_phonebook_lookup(pb, "5551234", &t, err, sizeof err) == 0 && t.kind == SM2_T_ECHO);
        CHECK(sm2_phonebook_lookup(pb, "(555) 123-4", &t, err, sizeof err) == 0 && t.kind == SM2_T_ECHO);
        CHECK(sm2_phonebook_lookup(pb, "1", &t, err, sizeof err) == 0 && t.port == 2323);
        CHECK(sm2_phonebook_lookup(pb, "*70", &t, err, sizeof err) == 0 && t.kind == SM2_T_TCP);
        CHECK(sm2_phonebook_lookup(pb, "bbs.example.org:23", &t, err, sizeof err) == 0 && t.kind == SM2_T_TELNET);
        CHECK(sm2_phonebook_lookup(pb, "1.2.3.4", &t, err, sizeof err) == 0 && !strcmp(t.host, "1.2.3.4"));
        /* a phone number nobody listed reaches the gateway's menu; a word does not */
        CHECK(sm2_phonebook_lookup(pb, "999", &t, err, sizeof err) == 0 && t.kind == SM2_T_MENU);
        CHECK(sm2_phonebook_lookup(pb, "nowhere", &t, err, sizeof err) == -1 && strstr(err, "not in the phonebook"));
        CHECK(sm2_phonebook_lookup(pb, "", &t, err, sizeof err) == -1);
        sm2_phonebook_free(pb);
    }
    /* what a call coming in rings */
    CHECK(!strcmp(sm2_inbound_target(""), "menu"));
    CHECK(!strcmp(sm2_inbound_target(NULL), "menu"));
    CHECK(!strcmp(sm2_inbound_target("hunt:bbs"), "hunt:bbs"));
    sm2_cfg_free(c);

    c = sm2_cfg_new();
    sm2_cfg_load_string(c, "[phonebook]\n1 = nonsense\n", "pb", err, sizeof err);
    CHECK(sm2_phonebook_new(c, err, sizeof err) == NULL && strstr(err, "phonebook: 1:"));
    sm2_cfg_free(c);

    return TEST_DONE();
}
