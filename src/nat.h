/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A small IPv4 network in user mode, for a computer that dials in with PPP
 * or SLIP (ppp.h).  It needs no root, no tun device and no routing set up on
 * the host, so it works the same on Linux, a Pi and Windows: the caller's
 * packets become this machine's own sockets.
 *
 * The caller sees a little network of its own, in the style of slirp:
 *
 *   10.0.2.15   the caller
 *   10.0.2.2    the gateway; connections to it reach this machine's own
 *               127.0.0.1 (a BBS or a web server running here)
 *   10.0.2.3    a DNS server, answered from this machine's own lookups
 *
 * TCP connections the caller opens are made from here with ordinary sockets;
 * UDP goes out through a socket per source port; the gateway and the DNS
 * server answer ping.  Nothing can connect in to the caller, as behind any
 * home router.  Each call has a network of its own, so every caller can be
 * 10.0.2.15 at once.
 */
#ifndef SM2_NAT_H
#define SM2_NAT_H

#include "loop.h"

typedef struct {
    unsigned long client, gateway, dns;   /* host byte order */
    int localhost;     /* the gateway reaches 127.0.0.1 here */
    int internet;      /* other addresses reach the internet */
} sm2_nat_cfg;

/* Fills in 10.0.2.15, .2 and .3, with both kinds of reach on. */
void sm2_nat_defaults(sm2_nat_cfg *c);

typedef struct {
    /* One IPv4 packet for the caller: 0 when it went, -1 when the line has
     * no room for it now (TCP sends it again later; anything else is lost). */
    int  (*send)(void *ctx, const unsigned char *pkt, int n);
    void *ctx;
} sm2_nat_link;

typedef struct sm2_nat sm2_nat;

sm2_nat *sm2_nat_new(sm2_loop *loop, const sm2_nat_cfg *cfg, const sm2_nat_link *link,
                     const char *tag);
void     sm2_nat_free(sm2_nat *n);
/* The largest packet the caller takes (its MRU or the SLIP MTU). */
void     sm2_nat_set_mtu(sm2_nat *n, int mtu);
/* A packet from the caller. */
void     sm2_nat_input(sm2_nat *n, const unsigned char *pkt, int len);
/* Timers and anything waiting for room on the line; call every block. */
void     sm2_nat_poll(sm2_nat *n);
/* TCP connections open now (tests). */
int      sm2_nat_ntcp(const sm2_nat *n);

#endif
