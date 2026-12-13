/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A modem port: one virtual Hayes modem, and an end of calls on either
 * side.  Its DTE is whatever talks AT commands to it: the console, a serial
 * port (a retro machine on a cable, a USB-serial adapter), a virtual COM
 * port, or DOSBox over TCP.
 *
 * Call side: ATD hands the number to the exchange, and the port's modem
 * talks real modem audio to whatever answers: a service's answering modem
 * (the telnet gateway, the echo), another port, and later a remote line.
 * Answer side: a port can be rung by name (port:NAME), through a hunt
 * group, or by network callers through its listen setting; it rings the
 * DTE, and ATA or S0 answers.
 *
 * With bypass on, its calls are data calls: no modem audio, the bytes go
 * straight through and CONNECT reports `speed`, as tcpser does.
 *
 * Port settings, in its [port NAME] section:
 *   dte         stdio | serial:DEVICE | pty:LINK | tcp:[HOST:]PORT
 *   init        AT commands sent at start-up (without "AT" is fine too)
 *   profile     FILE: AT&W keeps the stored profiles here, read at start-up
 *   listen      [HOST:]PORT: network callers who connect here ring this port
 *   listen_mode telnet (default) or raw
 *   bypass      yes: data calls, no modem audio
 *   speed       the CONNECT rate a data call reports (default 38400)
 *   term        terminal type told to telnet hosts that ask (default ANSI)
 *   rings       ring cycles before an unanswered caller is let go (default 10)
 */
#ifndef SM2_PORT_H
#define SM2_PORT_H

#include "config.h"
#include "exchange.h"
#include "loop.h"

typedef struct sm2_port sm2_port;

typedef struct {
    void (*write)(void *ctx, const unsigned char *data, int n);   /* bytes to the DTE */
    int  (*room)(void *ctx);           /* optional: bytes the DTE side can take now */
    void *ctx;
} sm2_dte_out;

/* section: the port's config section ("port console"), may be NULL.
 * NULL (err says why) if a setting is wrong or the listener cannot open. */
sm2_port   *sm2_port_new(sm2_exchange *x, const char *name, const sm2_cfg *cfg,
                         const char *section, char *err, int errlen);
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
/* Bytes the modem can take from the DTE now: a DTE stops reading when it is
 * 0, so a serial port's own flow control holds the other side back. */
int         sm2_port_dte_room(const sm2_port *p);
/* AT&K: 0 none, 3 RTS/CTS, 4 XON/XOFF, for a serial DTE to apply. */
int         sm2_port_flow(const sm2_port *p);
/* The serial rate the DTE is locked at (0 for none), which ATW0/W1 report. */
void        sm2_port_set_dte_rate(sm2_port *p, long bps);

int         sm2_port_offhook(const sm2_port *p);
int         sm2_port_online(const sm2_port *p);
/* The port the listener is bound to (for tests that listen on port 0), or -1. */
int         sm2_port_listen_port(const sm2_port *p);
/* Stop the loop the next time the port is on hook (end of piped input). */
void        sm2_port_quit_when_idle(sm2_port *p);

#endif
