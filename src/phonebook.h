/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Where a dialled number goes.  A target is written as kind:address:
 *
 *   echo                      a local softmodem that answers and echoes
 *   telnet:host[:port]        a telnet host, port 23 by default
 *   tcp:host:port             a raw TCP socket, no telnet negotiation
 *   telnets:host[:port]       telnet over TLS, port 992 by default
 *   tls:host:port             a raw TCP socket over TLS
 *   ssh:[user[:pw]@]host[:port]  an SSH terminal session, port 22 by default
 *   sip:user@host[:port]      a SIP call (sip:NUMBER@ACCOUNT through an account)
 *   peer:host[:port]          another synthmodem2's audio line, port 6400
 *   port:name                 another modem port in this server
 *   sound:name                the real modem on a sound card (sound.h)
 *   hunt:name                 the first free port of a hunt group
 *   ppp                       dial-up networking: a PPP server (ppp.h)
 *   slip                      the same, for a SLIP client
 *   menu                      the gateway's menu: the caller types a host (menu.h)
 *
 * The [phonebook] section maps numbers to targets.  A dial string that is not
 * in the phonebook is read as a target itself, so ATDT bbs.example.com:2323
 * works as it does in tcpser (a bare host:port, or a name with a dot, is
 * telnet).  An entry numbered * takes every phone number not listed, with %s
 * in its target standing for the number: * = sip:%s@myprovider sends them
 * all out through a SIP account.  With no * entry, a phone number nobody
 * listed reaches the gateway's menu, as every call did in the original
 * synthmodem.
 *
 * The phonebook is for calls out: what a modem here dials.  A call that
 * comes in from the network (SIP, a peer line) rings its line's target, as a
 * phone line rings whatever is plugged into it, and the menu when none is
 * set.  The digits a call in carries never choose where it goes: the
 * answering modem cannot know what the caller dialled.
 */
#ifndef SM2_PHONEBOOK_H
#define SM2_PHONEBOOK_H

#include "config.h"

typedef enum {
    SM2_T_NONE = 0,
    SM2_T_ECHO,
    SM2_T_TELNET,
    SM2_T_TCP,
    SM2_T_SIP,
    SM2_T_PEER,
    SM2_T_PORT,
    SM2_T_HUNT,
    SM2_T_PPP,
    SM2_T_SLIP,
    SM2_T_TELNETS,
    SM2_T_TLS,
    SM2_T_SSH,
    SM2_T_MENU
} sm2_target_kind;

typedef struct {
    sm2_target_kind kind;
    char host[256];        /* telnet, tcp, peer; sip: everything after "sip:" */
    int  port;             /* 0 where the kind has none */
    char name[64];         /* port, hunt: the port's or the group's name */
    char user[64];         /* ssh: the user to log in as, or "" */
    char password[128];    /* ssh: or "" to ask the caller */
} sm2_target;

typedef struct sm2_phonebook sm2_phonebook;

const char *sm2_target_kind_name(sm2_target_kind k);
/* 0 on success, else -1 with why in err. */
int  sm2_target_parse(const char *s, sm2_target *t, char *err, int errlen);
/* Writes "kind:address" back, for logs. */
void sm2_target_format(const sm2_target *t, char *buf, int len);

/* Reads [phonebook]; 0 on success, else -1 with the bad entry in err. */
sm2_phonebook *sm2_phonebook_new(const sm2_cfg *cfg, char *err, int errlen);
void           sm2_phonebook_free(sm2_phonebook *pb);
int            sm2_phonebook_size(const sm2_phonebook *pb);
/* Resolve a dial string; 0 on success, -1 (err says why) if it goes nowhere. */
int            sm2_phonebook_lookup(const sm2_phonebook *pb, const char *dial,
                                    sm2_target *t, char *err, int errlen);
/* What a call coming in on a line rings: its target, or the menu. */
const char    *sm2_inbound_target(const char *target);

#endif
