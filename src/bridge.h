/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Bridges: ends made of a softmodem and something that deals in bytes.
 * The exchange makes them; nothing else needs to.
 *
 *   echo      answer side: an answering modem that sends back what it gets
 *   gateway   answer side: an answering modem whose data goes to a telnet or
 *             TCP host; it answers once the host accepts the connection
 *   caller    call side: a caller from the network, given a calling modem
 *             of its own, dialling the number its listener names
 *   menu      answer side: the gateway's menu (menu.h): an answering modem
 *             that asks the caller where to go, then works as the gateway
 *   ppp       answer side: an answering modem with a PPP or SLIP server
 *             behind it (ppp.h), putting the caller's computer on a network
 *
 * In a data call (bypass) the modem is left out and the bytes go straight
 * through.  A bridge frees itself when its call is over; *count, if given,
 * counts it while it lives (a service's busy nodes, a listener's callers).
 */
#ifndef SM2_BRIDGE_H
#define SM2_BRIDGE_H

#include "call.h"
#include "conn.h"
#include "loop.h"
#include "menu.h"
#include "ppp.h"

sm2_end *sm2_bridge_echo(int *count);
/* NULL (err says why) if the host name does not resolve.  sec: TLS or SSH
 * under the connection, or NULL for plain TCP. */
sm2_end *sm2_bridge_gateway(sm2_loop *loop, const char *host, int port, int telnet,
                            const sm2_conn_secure *sec, const char *term, int *count,
                            char *err, int errlen);
/* mc and sec stay the caller's and must outlive the bridge. */
sm2_end *sm2_bridge_menu(sm2_loop *loop, const sm2_menu_cfg *mc, const sm2_sec_cfg *sec, const char *term,
                         int *count);
/* slip: SLIP rather than PPP. */
sm2_end *sm2_bridge_ppp(sm2_loop *loop, int slip, const sm2_ppp_cfg *cfg, int *count);
/* Takes ownership of conn.  The exchange dials for it next.  hold: read
 * nothing from it until the call is up and the modems have connected, so a
 * program that pipes data in at once loses none (raw listeners); otherwise
 * what a caller types while it rings goes nowhere, as on a phone. */
sm2_end *sm2_bridge_caller(sm2_loop *loop, sm2_conn *conn, int bypass, int hold, int *count);
/* A caller whose dial went nowhere: tell the network caller and free it. */
void     sm2_bridge_caller_failed(sm2_end *e, const char *why);
/* Point a ringing gateway at its call; it may answer or refuse from now on. */
void     sm2_bridge_joined(sm2_end *e);

#endif
