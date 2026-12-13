/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Dial-up networking: a PPP or SLIP server on a call's bytes, as an ISP's
 * modem bank was.  A computer dials the number, its PPP (Windows Dial-Up
 * Networking, pppd, Trumpet Winsock) or SLIP client starts, and it is on
 * the network of nat.h: given 10.0.2.15, a gateway and a DNS server.
 *
 * PPP (RFC 1661, 1662, 1332, 1877): HDLC-like framing with its escapes and
 * FCS-16; LCP with MRU, ACCM, magic number, protocol and address-field
 * compression, echo and terminate; PAP when a login is asked for; IPCP with
 * the address and DNS servers.  Van Jacobson compression, CHAP, CCP and IPv6
 * are refused, and a client goes on without them.
 *
 * SLIP (RFC 1055) has no negotiation: the server prints the addresses as a
 * line of text, then frames packets with END and ESC.  Compressed SLIP is
 * not offered.
 *
 * Configuration ([service ppp]; ppp and slip calls share its nodes):
 *   nodes = 4            calls at once
 *   address = 10.0.2.15  the caller's address
 *   gateway = 10.0.2.2   reaches this machine's 127.0.0.1
 *   dns = 10.0.2.3       answers lookups
 *   localhost = yes      no: the gateway reaches nothing
 *   internet = yes       no: only the gateway and DNS
 *   login = none         pap: ask for a user name and password
 *   user =, password =   what PAP must be given (no user: any login)
 */
#ifndef SM2_PPP_H
#define SM2_PPP_H

#include "config.h"
#include "loop.h"
#include "nat.h"

typedef struct {
    sm2_nat_cfg net;
    int pap;
    char user[64], password[64];
} sm2_ppp_cfg;

/* The defaults above; then the [service ppp] section if cfg has one.
 * 0 on success, else -1 with the bad setting in err. */
int sm2_ppp_read_cfg(const sm2_cfg *cfg, sm2_ppp_cfg *out, int *nodes, char *err, int errlen);

typedef struct {
    int  (*write)(void *ctx, const unsigned char *d, int n);   /* bytes taken */
    int  (*room)(void *ctx);                                   /* bytes it takes now */
    int  (*queued)(void *ctx);                                 /* bytes still to go out */
    /* The caller ended PPP, or never started it: hang up once the
     * last bytes have gone.  Called from inside input or poll. */
    void (*hangup)(void *ctx, const char *why);
    void *ctx;
} sm2_ppp_link;

typedef struct sm2_ppp sm2_ppp;

sm2_ppp *sm2_ppp_new(sm2_loop *loop, int slip, const sm2_ppp_cfg *cfg,
                     const sm2_ppp_link *link, const char *tag);
void     sm2_ppp_free(sm2_ppp *p);
/* The line is up (the modems connected): start talking. */
void     sm2_ppp_start(sm2_ppp *p);
void     sm2_ppp_input(sm2_ppp *p, const unsigned char *d, int n);
/* Timers, and packets waiting for the line; call every block. */
void     sm2_ppp_poll(sm2_ppp *p);
/* IP is up: IPCP opened, or SLIP started (tests). */
int      sm2_ppp_up(const sm2_ppp *p);

#endif
