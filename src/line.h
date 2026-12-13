/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A line: whatever a modem port's call is connected to.  An audio line
 * carries 8 kHz samples both ways, one 20 ms block at a time, driven by the
 * port.  It reports back through a sink when the far end answers or goes.
 *
 * Step 1 has one kind, the echo line.  Telnet, SIP, sound card and peer lines
 * arrive in later steps behind this same interface.
 */
#ifndef SM2_LINE_H
#define SM2_LINE_H

#include "phonebook.h"

typedef struct sm2_line sm2_line;

typedef struct {
    void (*answered)(void *ctx);     /* far end picked up: start the modem */
    void (*dropped)(void *ctx);      /* far end hung up, or the line failed */
    void *ctx;
} sm2_line_sink;

typedef struct {
    /* One block: from_port is what the port's modem sent, to_port is filled
     * with what it should hear.  n is SM_BLOCK. */
    void (*audio)(sm2_line *l, const float *from_port, float *to_port, int n);
    void (*free)(sm2_line *l);
} sm2_line_ops;

struct sm2_line {
    const sm2_line_ops *ops;
    sm2_line_sink sink;
};

/* The echo line: a local softmodem answers, then sends back what it gets. */
sm2_line *sm2_line_echo_new(const sm2_line_sink *sink);

#endif
