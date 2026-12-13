/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A modem port: one virtual Hayes modem.  Its DTE side is whatever talks AT
 * commands to it: the console, a serial port, a virtual COM port, or DOSBox
 * over TCP.  Its line side is chosen per call from the phonebook.
 *
 * Every call is modem audio: the port's sm_hayes runs a real softmodem that
 * trains against the far end.  A TCP service (a telnet BBS, a caller from
 * the network) sits behind a far-end modem, the gateway side of the call.
 * With bypass on, TCP services skip the audio and connect at once, as
 * tcpser does.
 *
 * Port settings, in its [port NAME] section:
 *   dte         stdio | serial:DEVICE | pty:LINK | tcp:[HOST:]PORT
 *   init        AT commands sent at start-up (without "AT" is fine too)
 *   listen      [HOST:]PORT: callers who connect here ring this port
 *   listen_mode telnet (default) or raw
 *   bypass      yes: TCP calls are data calls, no modem audio
 *   speed       the CONNECT rate a bypass call reports (default 38400)
 *   term        terminal type told to telnet hosts that ask (default ANSI)
 *   rings       ring cycles before an unanswered caller is let go (default 10)
 */
#ifndef SM2_PORT_H
#define SM2_PORT_H

#include "config.h"
#include "loop.h"
#include "phonebook.h"

typedef struct sm2_port sm2_port;

typedef struct {
    void (*write)(void *ctx, const unsigned char *data, int n);   /* bytes to the DTE */
    int  (*room)(void *ctx);           /* optional: bytes the DTE side can take now */
    void *ctx;
} sm2_dte_out;

/* section: the port's config section ("port console"), may be NULL.
 * NULL (err says why) if a setting is wrong or the listener cannot open. */
sm2_port   *sm2_port_new(sm2_loop *loop, const char *name, const sm2_phonebook *pb,
                         const sm2_cfg *cfg, const char *section, char *err, int errlen);
void        sm2_port_free(sm2_port *p);
const char *sm2_port_name(const sm2_port *p);

void        sm2_port_set_dte(sm2_port *p, const sm2_dte_out *out);
/* Bytes typed at (or sent by) the DTE.  Run the port's init string first. */
void        sm2_port_from_dte(sm2_port *p, const unsigned char *data, int n);
void        sm2_port_init(sm2_port *p);

/* V.24 circuits for DTEs that have them: DTR in; DCD and RI out. */
void        sm2_port_dtr(sm2_port *p, int on);
int         sm2_port_dcd(const sm2_port *p);
int         sm2_port_ri(const sm2_port *p);

int         sm2_port_offhook(const sm2_port *p);
int         sm2_port_online(const sm2_port *p);
/* The port the listener is bound to (for tests that listen on port 0), or -1. */
int         sm2_port_listen_port(const sm2_port *p);
/* Stop the loop the next time the port is on hook (end of piped input). */
void        sm2_port_quit_when_idle(sm2_port *p);

#endif
