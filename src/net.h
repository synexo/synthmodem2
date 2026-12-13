/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * TCP helpers: listen, accept, and a connect that does not block once the
 * name is resolved.  Name lookup itself blocks; tcpser does the same.
 */
#ifndef SM2_NET_H
#define SM2_NET_H

#include "plat.h"

/* Listen on [host:]port.  An empty or NULL host means every address (IPv6
 * and IPv4 where the system allows both on one socket).  port 0 picks one.
 * Returns SM2_BAD_SOCK with err filled on failure.  Non-blocking. */
sm2_sock sm2_tcp_listen(const char *host, int port, char *err, int errlen);
/* Parse "[host:]port" or "[v6addr]:port" into host and port. 0 on success. */
int      sm2_parse_hostport(const char *s, char *host, int hostlen, int *port);
/* The local port a socket is bound to, or -1. */
int      sm2_sock_local_port(sm2_sock s);
/* Accept one connection, non-blocking, with its peer written as text.
 * SM2_BAD_SOCK when there is none. */
sm2_sock sm2_tcp_accept(sm2_sock l, char *peer, int peerlen);
/* Start connecting to host:port.  Returns the socket (watch it for writing,
 * then call sm2_tcp_connect_result), or SM2_BAD_SOCK with err filled when the
 * name does not resolve. */
sm2_sock sm2_tcp_connect_start(const char *host, int port, char *err, int errlen);
/* After the socket became writable: 0 when connected, else the error, with
 * *refused set when the far end refused it. */
int      sm2_tcp_connect_result(sm2_sock s, int *refused, char *err, int errlen);
/* Turn off Nagle: a modem sends small writes and wants them out now. */
void     sm2_tcp_nodelay(sm2_sock s);

#endif
