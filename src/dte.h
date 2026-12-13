/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * DTE sides: what talks AT commands to a modem port.
 *
 *   stdio            the console (one port at most)
 *   serial:DEVICE    a serial port: /dev/ttyS0, /dev/ttyUSB0, COM3.  A virtual
 *                    COM port on Windows is one end of a com0com pair, and
 *                    the program you use opens the other end.
 *   pty:LINK         Linux and macOS: a pseudo-terminal, with LINK made as a
 *                    symlink to it, for programs that open a serial device
 *                    (SyncTERM, minicom, a DOS emulator's serial port).
 *   tcp:[HOST:]PORT  listen for one TCP client that is the DTE: DOSBox's
 *                    serialN=nullmodem server:HOST port:PORT transparent:1,
 *                    or anything else that sends raw bytes.  A client that
 *                    connects raises DTR; one that leaves drops it.
 *
 * Settings in the port's section that apply here:
 *   baud    serial line rate (default 38400).  The port stays locked at it,
 *           as an external modem's serial side does; ATW0 and ATW1 report
 *           it in CONNECT, ATW2 (the default) the line rate.
 *   lines   serial only, yes: the modem's DCD drives our DTR pin and the
 *           other side's DTR is read from our DSR pin, as a null-modem
 *           cable wires them (default no)
 *
 * A serial port follows AT&K, which a profile keeps: &K3 (the default) RTS/CTS,
 * &K4 XON/XOFF, &K0 none.  A cable with no RTS and CTS wires needs &K0, in the
 * port's init string or its saved profile.  Every DTE stops reading while the
 * modem's queue is full, so flow control (or TCP) holds the other side back.
 */
#ifndef SM2_DTE_H
#define SM2_DTE_H

#include "config.h"
#include "loop.h"
#include "port.h"

typedef struct sm2_dte_stdio sm2_dte_stdio;
typedef struct sm2_dte sm2_dte;

/* Attach the console to a port.  When stdin is a terminal it is put in raw
 * mode (restored by _free); when it is a pipe, newlines are read as CR in
 * command mode, and the server stops once input ends and the port is idle. */
sm2_dte_stdio *sm2_dte_stdio_new(sm2_loop *loop, sm2_port *port);
void           sm2_dte_stdio_free(sm2_dte_stdio *d);

/* Any other DTE, by its spec.  NULL with err filled on failure. */
sm2_dte *sm2_dte_open(sm2_loop *loop, sm2_port *port, const char *spec,
                      const sm2_cfg *cfg, const char *section, char *err, int errlen);
void     sm2_dte_free(sm2_dte *d);
/* tcp: the port it listens on (for tests that use port 0), else -1. */
int      sm2_dte_listen_port(const sm2_dte *d);

#endif
