/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A TCP connection carrying a call's data: buffered, non-blocking, and in
 * telnet mode speaking just enough of the protocol for BBSes and clients
 * (binary, suppress go-ahead, echo, terminal type and window size; 0xFF
 * escaped both ways, CR NUL undone).  Raw mode passes bytes untouched.
 *
 * Callbacks may free the connection; it stays valid until they return.
 */
#ifndef SM2_CONN_H
#define SM2_CONN_H

#include "loop.h"
#include "secure.h"

typedef struct sm2_conn sm2_conn;

enum { SM2_CONN_RAW = 0, SM2_CONN_TELNET_CLIENT, SM2_CONN_TELNET_SERVER };

typedef struct {
    void (*connected)(void *ctx);                             /* outgoing only */
    void (*failed)(void *ctx, int refused, const char *why);  /* outgoing only */
    void (*data)(void *ctx, const unsigned char *d, int n);   /* payload received */
    void (*closed)(void *ctx);                                /* the far end went */
    void *ctx;
} sm2_conn_sink;

/* NULL (err says why) if the name does not resolve; otherwise the sink hears
 * connected or failed later. */
sm2_conn   *sm2_conn_connect(sm2_loop *l, const char *host, int port, int mode,
                             const sm2_conn_sink *sink, char *err, int errlen);
/* The same over TLS or SSH (secure.h).  The sink hears connected once the
 * secure handshake is done; an SSH login then happens over the line. */
enum { SM2_SEC_NONE = 0, SM2_SEC_TLS, SM2_SEC_SSH };
typedef struct {
    int kind;
    const sm2_sec_cfg *cfg;            /* NULL: the defaults */
    const char *user, *password;       /* SSH; NULL or "" to ask the caller */
    const char *term;                  /* SSH terminal type */
} sm2_conn_secure;
sm2_conn   *sm2_conn_connect_secure(sm2_loop *l, const char *host, int port, int mode,
                                    const sm2_conn_secure *sec, const sm2_conn_sink *sink,
                                    char *err, int errlen);
/* Call now and then (each block): a secure session can have bytes ready
 * that the socket no longer shows. */
void        sm2_conn_poll(sm2_conn *c);
/* An accepted socket.  In telnet server mode this offers echo and SGA. */
sm2_conn   *sm2_conn_adopt(sm2_loop *l, sm2_sock s, int mode, const char *peer,
                           const sm2_conn_sink *sink);
void        sm2_conn_set_sink(sm2_conn *c, const sm2_conn_sink *sink);
void        sm2_conn_set_term(sm2_conn *c, const char *term);   /* TTYPE answer */

/* Payload to send; returns how many bytes were taken (the rest: try later). */
int         sm2_conn_write(sm2_conn *c, const unsigned char *d, int n);
int         sm2_conn_room(const sm2_conn *c);                   /* payload bytes */
/* Text sent as is, no escaping (BUSY to a caller). */
void        sm2_conn_send_text(sm2_conn *c, const char *s);
/* Stop or restart reading, for flow control. */
void        sm2_conn_pause(sm2_conn *c, int paused);
const char *sm2_conn_peer(const sm2_conn *c);
/* Close now. */
void        sm2_conn_free(sm2_conn *c);
/* Send nothing more once what is queued has gone (the far end reads end of
 * file), but keep reading what it still sends. */
void        sm2_conn_shutdown_write(sm2_conn *c);
/* Close once what is queued has gone; no more callbacks. */
void        sm2_conn_close_after_flush(sm2_conn *c);

#endif
