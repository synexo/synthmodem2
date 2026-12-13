/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Secure transports under a call's connection: TLS (tls.c, OpenSSL) and SSH
 * (ssh.c, libssh), both clients, both run on the connection's own
 * non-blocking socket once TCP has connected.  conn.c drives them; the rest
 * of the server sees an ordinary sm2_conn.
 *
 * Either library is optional.  A build without one still knows the target
 * kinds, and refuses those calls with a line that says why.
 */
#ifndef SM2_SECURE_H
#define SM2_SECURE_H

#include "config.h"
#include "plat.h"

/* The [tls] and [ssh] sections. */
typedef struct {
    int  tls_verify;            /* check the host's certificate and name */
    char tls_ca[256];           /* extra trusted certificates (PEM), or "" */
    char known_hosts[256];      /* SSH host keys we have seen */
    int  ssh_new_hosts;         /* 1: trust a host's key the first time */
    char ssh_user[64];          /* when the number gives none; "" asks the caller */
    char ssh_term[32];          /* "" uses the caller's terminal type */
} sm2_sec_cfg;

void sm2_sec_cfg_default(sm2_sec_cfg *c);
/* 0, or -1 with the bad key in err. */
int  sm2_sec_cfg_read(const sm2_cfg *cfg, sm2_sec_cfg *c, char *err, int errlen);

/* What this build can do: "TLS (OpenSSL 3.0.13), SSH (libssh 0.10.6)" or
 * "no TLS, no SSH". */
const char *sm2_sec_features(void);
int  sm2_tls_available(void);
int  sm2_ssh_available(void);

typedef struct sm2_sec sm2_sec;

typedef struct {
    /* Drive the handshake: 1 done (the call's data may flow), 0 not yet,
     * -1 failed with why filled. */
    int  (*handshake)(sm2_sec *s, char *why, int whylen);
    /* Payload: >0 bytes read, 0 the far end closed, -1 nothing now. */
    int  (*read)(sm2_sec *s, unsigned char *b, int n);
    /* Bytes taken (0: none now), or -1 when the session has broken. */
    int  (*write)(sm2_sec *s, const unsigned char *d, int n);
    /* 1 when the session needs the socket writable to make progress. */
    int  (*wants_write)(sm2_sec *s);
    /* 1 when bytes are already decrypted and waiting (read again without
     * waiting for the socket). */
    int  (*pending)(sm2_sec *s);
    /* 1 while the session waits on the host (an SSH login in progress), so
     * virtual time can wait for it as it waits for a TCP connect. */
    int  (*busy)(sm2_sec *s);
    /* Say goodbye if we can, and free.  1 when this closed the socket too. */
    int  (*close)(sm2_sec *s);
} sm2_sec_ops;

struct sm2_sec { const sm2_sec_ops *ops; };

/* A TLS client on a connected socket, checking the certificate against host
 * when cfg says to.  NULL (err says why) when TLS is not built in. */
sm2_sec *sm2_tls_client(sm2_sock s, const char *host, const sm2_sec_cfg *cfg,
                        const char *tag, char *err, int errlen);

/* An SSH client with a terminal.  user and password may be "" (the caller is
 * asked for them over the line).  term is the terminal type to request. */
sm2_sec *sm2_ssh_client(sm2_sock s, const char *host, int port, const char *user,
                        const char *password, const char *term,
                        const sm2_sec_cfg *cfg, const char *tag, char *err, int errlen);

#endif
