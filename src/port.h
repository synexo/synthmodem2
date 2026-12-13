/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A modem port: one virtual Hayes modem.  Its DTE side is whatever talks AT
 * commands to it (the console now; serial ports, virtual COM ports and
 * DOSBox in step 2).  Its line side is chosen per call from the phonebook.
 *
 * The port owns an sm_hayes and drives it every 20 ms from the main loop:
 * audio when off hook, just time when on hook.
 */
#ifndef SM2_PORT_H
#define SM2_PORT_H

#include "config.h"
#include "loop.h"
#include "phonebook.h"

typedef struct sm2_port sm2_port;

typedef struct {
    void (*write)(void *ctx, const unsigned char *data, int n);   /* bytes to the DTE */
    void *ctx;
} sm2_dte_out;

/* section: the port's config section ("port console"), may be NULL. */
sm2_port   *sm2_port_new(sm2_loop *loop, const char *name, const sm2_phonebook *pb,
                         const sm2_cfg *cfg, const char *section);
void        sm2_port_free(sm2_port *p);
const char *sm2_port_name(const sm2_port *p);

void        sm2_port_set_dte(sm2_port *p, const sm2_dte_out *out);
/* Bytes typed at (or sent by) the DTE.  Run the port's init string first. */
void        sm2_port_from_dte(sm2_port *p, const unsigned char *data, int n);
void        sm2_port_init(sm2_port *p);

int         sm2_port_offhook(const sm2_port *p);
int         sm2_port_online(const sm2_port *p);
/* Stop the loop the next time the port is on hook (end of piped input). */
void        sm2_port_quit_when_idle(sm2_port *p);

#endif
