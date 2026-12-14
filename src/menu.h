/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The gateway's menu, as the original synthmodem's telnet gateway had it: a
 * number that goes to "menu" is answered by a gateway modem that shows a
 * banner and a prompt, and the caller types where to go:
 *
 *   CONNECT> bbs.example.com          telnet, port 23
 *   CONNECT> bbs.example.com:6400
 *   CONNECT> ssh:shell.example.com    also telnets:, tls: and tcp:
 *   CONNECT> help / quit
 *
 * When the host hangs up the caller is back at the prompt.  Ctrl+] alone,
 * with a second's quiet either side, leaves a host early (a file transfer
 * that happens to send the byte is not mistaken for it).
 *
 * This file is the dialogue only: bytes in, bytes out, and what to do next.
 * bridge.c joins it to the answering modem and the connection.
 *
 * [menu] in the configuration:
 *   banner = text      \n is a line break; {protocol} and {bps} the connection
 *   prompt = CONNECT>  (a space follows it)
 *   port = 23          for a host typed without one
 *   allow = PATTERNS   where callers may go: names, *.domain, a.b.c.d[/bits];
 *                      empty is anywhere
 *   block = PATTERNS   where they may not (169.254.0.0/16 by default)
 *   idle = 300         seconds at the prompt before hanging up (0: never)
 *   escape = yes       Ctrl+] back to the prompt
 */
#ifndef SM2_MENU_H
#define SM2_MENU_H

#include "config.h"
#include "phonebook.h"

typedef struct {
    char banner[2048];
    char prompt[64];
    int  port;
    char allow[1024];
    char block[1024];
    int  idle;
    int  escape;
} sm2_menu_cfg;

void sm2_menu_cfg_default(sm2_menu_cfg *mc);
/* Reads [menu]; 0 on success, else -1 with why in err. */
int  sm2_menu_read_cfg(const sm2_cfg *cfg, sm2_menu_cfg *mc, char *err, int errlen);

/* 1 when the name alone is on the block list (checked before it is looked up). */
int  sm2_menu_name_blocked(const sm2_menu_cfg *mc, const char *host);
/* Whether the patterns let a caller reach host, whose IPv4 address is ip
 * (host byte order; 0 when it has none). */
int  sm2_menu_allowed(const sm2_menu_cfg *mc, const char *host, unsigned long ip);

typedef struct sm2_menu sm2_menu;

enum { SM2_MENU_NOTHING = 0, SM2_MENU_CONNECT, SM2_MENU_QUIT };

sm2_menu *sm2_menu_new(const sm2_menu_cfg *mc);
void      sm2_menu_free(sm2_menu *m);
/* The banner and the first prompt, once the modems have connected. */
void      sm2_menu_start(sm2_menu *m, const char *protocol, long bps);
/* What the caller typed at the prompt.  Takes bytes until a line asks for
 * something (*used says how many it took) and returns what. */
int       sm2_menu_input(sm2_menu *m, const unsigned char *d, int n, int *used);
/* After SM2_MENU_CONNECT: where to go. */
const sm2_target *sm2_menu_target(const sm2_menu *m);
/* A line of text for the caller (CR LF is added), and the prompt again. */
void      sm2_menu_say(sm2_menu *m, const char *line);
void      sm2_menu_prompt(sm2_menu *m);
/* Text waiting to go to the caller: copies up to max bytes, returns how many. */
int       sm2_menu_output(sm2_menu *m, unsigned char *buf, int max);
int       sm2_menu_pending(const sm2_menu *m);

#endif
