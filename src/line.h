/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A line: whatever a modem port's call is connected to.  An audio line
 * carries 8 kHz samples both ways, one 20 ms block at a time, driven by the
 * port.  It reports back through a sink when the far end answers or goes.
 *
 * Audio is how every call works: the port's modem always talks modem audio
 * to something.  For the echo and for TCP services that something is a
 * far-end softmodem (far.h), the gateway side of the call; SIP, sound cards
 * and peers arrive in later steps behind this same interface.  A port set
 * to bypass skips the audio for TCP services and makes a data call instead.
 */
#ifndef SM2_LINE_H
#define SM2_LINE_H

#include "loop.h"
#include "phonebook.h"

typedef struct sm2_line sm2_line;
struct sm2_conn;

typedef struct {
    void (*answered)(void *ctx);     /* far end picked up: start the modem */
    void (*busy)(void *ctx);         /* the call was refused */
    void (*dropped)(void *ctx);      /* far end hung up, or the line failed */
    void *ctx;
} sm2_line_sink;

typedef struct {
    /* One block: from_port is what the port's modem sent, to_port is filled
     * with what it should hear.  n is SM_BLOCK.  The line may report through
     * its sink from here, never from anywhere else the port calls it. */
    void (*audio)(sm2_line *l, const float *from_port, float *to_port, int n);
    void (*free)(sm2_line *l);
} sm2_line_ops;

struct sm2_line {
    const sm2_line_ops *ops;
    sm2_line_sink sink;
};

/* The echo line: a local softmodem answers, then sends back what it gets. */
sm2_line *sm2_line_echo_new(const sm2_line_sink *sink);

/* A TCP service through a far-end modem.  Outgoing: connect to host:port
 * (telnet or raw); the far modem answers once the connection is made.
 * Returns NULL with err filled if the name does not resolve. */
sm2_line *sm2_line_net_dial(sm2_loop *loop, const char *tag, const char *host, int port,
                            int telnet, const sm2_line_sink *sink, char *err, int errlen);
/* Incoming: a caller from the network whose call the port answered; the far
 * modem originates.  Takes ownership of conn. */
sm2_line *sm2_line_net_answer(sm2_loop *loop, const char *tag, struct sm2_conn *conn,
                              const sm2_line_sink *sink);

#endif
