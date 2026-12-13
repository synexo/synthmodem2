/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * DTE sides: what talks AT commands to a modem port.  Step 1 has the
 * console (stdin and stdout); serial ports, virtual COM ports and TCP for
 * DOSBox come in step 2.
 */
#ifndef SM2_DTE_H
#define SM2_DTE_H

#include "loop.h"
#include "port.h"

typedef struct sm2_dte_stdio sm2_dte_stdio;

/* Attach the console to a port.  When stdin is a terminal it is put in raw
 * mode (restored by _free); when it is a pipe, newlines are read as CR in
 * command mode, and the server stops once input ends and the port is idle. */
sm2_dte_stdio *sm2_dte_stdio_new(sm2_loop *loop, sm2_port *port);
void           sm2_dte_stdio_free(sm2_dte_stdio *d);

#endif
