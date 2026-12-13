/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The far-end modem: a softmodem on the other end of a port's audio line,
 * the gateway side of a call.  It talks real modem audio with the port's
 * modem, and hands the bytes it receives to a service (the echo, a telnet
 * host, a caller from the network); bytes from the service wait in a queue
 * until the modems are connected, then go out as fast as the carrier allows.
 */
#ifndef SM2_FAR_H
#define SM2_FAR_H

#include "synthmdm.h"

#define SM2_FAR_QCAP 16384

typedef struct {
    void (*connected)(void *ctx, long bps);
    void (*data)(void *ctx, const unsigned char *d, int n);
    void (*lost)(void *ctx, const char *why);   /* handshake failed or carrier gone */
    void *ctx;
} sm2_far_sink;

typedef struct {
    sm_modem *m;
    sm2_far_sink sink;
    const char *tag;
    int up, gone;
    unsigned char q[SM2_FAR_QCAP];
    int qh, ql;
} sm2_far;

/* role: SM_ANSWER when the port dialled out, SM_ORIGINATE when a caller
 * from outside rings the port.  The far modem offers every protocol. */
void sm2_far_init(sm2_far *f, sm_role role, const char *tag, const sm2_far_sink *sink);
void sm2_far_done(sm2_far *f);
/* One block: from_port in, to_port out. */
void sm2_far_audio(sm2_far *f, const float *from_port, float *to_port, int n);
int  sm2_far_write(sm2_far *f, const unsigned char *d, int n);   /* bytes taken */
int  sm2_far_room(const sm2_far *f);
/* Nothing queued and nothing left in the modem to send. */
int  sm2_far_drained(const sm2_far *f);

#endif
