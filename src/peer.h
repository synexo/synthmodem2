/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Peer lines: modem audio between two synthmodem2 instances over TCP, on
 * one machine or across a network, with no SIP.  Each side emulates one
 * modem; the line carries the audio between them, 20 ms at a time, as a
 * phone line would.
 *
 * Call side: a number that the phonebook maps to peer:host[:port] makes an
 * answerer here that connects to the far instance and places a call on its
 * line, sending the number for its log.  Answer side: the far instance's
 * [peer] listener takes the connection as a caller and rings, on its own
 * exchange, its target, as a phone line rings whatever is plugged into it:
 * the gateway's menu when none is set.
 *
 *   machine A:  5551234 = peer:b.example.net     machine B:  [peer] target = port:bbs
 *
 * Configuration it reads (machine B):
 *   [peer]  listen = [HOST:]PORT   take peer calls here (6400 is the usual port)
 *           target = TARGET        what they ring; empty: the gateway's menu
 *           calls = 4              peer calls at once
 *
 * The wire, version 1: frames of a type byte, a 16-bit big-endian length
 * and the payload.  C (call: version, flags, number) from the calling
 * side; A (answered), B (busy), N (no answer), F (failed: why) from the
 * answering side; P (160 samples of 16-bit little-endian audio) and X
 * (hang up) both ways.  A jitter buffer on each side soaks up the
 * network's timing and the two machines' clock drift.
 *
 * Audio calls only for now: a bypass port cannot dial a peer line.
 */
#ifndef SM2_PEER_H
#define SM2_PEER_H

#include "call.h"
#include "loop.h"

struct sm2_exchange;

/* The answer-side end of a peer call from here: it connects to host:port
 * and asks the far side to dial number.  NULL (err says why) if the host
 * does not resolve.  *count counts it while it lives. */
sm2_end *sm2_peer_call(sm2_loop *loop, const char *host, int port, const char *number,
                       int *count, char *err, int errlen);
/* Point the end at its call (after the exchange joined it). */
void     sm2_peer_joined(sm2_end *e);

/* The listener for peer calls; NULL (err says why) if it cannot open. */
typedef struct sm2_peer_server sm2_peer_server;
sm2_peer_server *sm2_peer_listen(struct sm2_exchange *x, const char *address, const char *target,
                                 int calls, char *err, int errlen);
void             sm2_peer_server_free(sm2_peer_server *s);
int              sm2_peer_server_port(const sm2_peer_server *s);   /* bound TCP port */

#endif
