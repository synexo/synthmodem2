/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A bridge's softmodem (bridge.h): the answering modem of a service, or the
 * calling modem given to a caller from the network.  It talks real modem
 * audio with the other end of the call and hands the bytes it receives to
 * its bridge; bytes for it wait in a queue until the modems are connected,
 * then go out as fast as the carrier allows.  It offers every protocol.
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

/* role: SM_ANSWER for a service, SM_ORIGINATE for a network caller.
 * analog: the other modem is on an analog line (a sound card), where the
 * digital modulation of V.90 cannot reach; offer V.34 and below. */
void sm2_far_init(sm2_far *f, sm_role role, int analog, const char *tag, const sm2_far_sink *sink);
void sm2_far_done(sm2_far *f);
/* One block: what the modem sends, then what it hears. */
void sm2_far_audio_tx(sm2_far *f, float *out, int n);
void sm2_far_audio_rx(sm2_far *f, const float *in, int n);
int  sm2_far_write(sm2_far *f, const unsigned char *d, int n);   /* bytes taken */
int  sm2_far_room(const sm2_far *f);
/* Nothing queued and nothing left in the modem to send. */
int  sm2_far_drained(const sm2_far *f);

#endif
