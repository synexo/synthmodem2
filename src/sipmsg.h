/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * SIP messages (RFC 3261), SDP (RFC 4566) and digest authentication
 * (RFC 2617), as much as a modem line needs: parsing what providers and
 * ATAs send, tolerantly, and building what we send.
 */
#ifndef SM2_SIPMSG_H
#define SM2_SIPMSG_H

#define SIP_MAX_MSG  8192
#define SIP_MAX_HDRS 64

typedef struct {
    char text[SIP_MAX_MSG + 1];       /* the message, cut into strings */
    int request;
    const char *method, *uri;         /* requests */
    int code;                         /* responses */
    const char *reason;
    const char *name[SIP_MAX_HDRS];   /* full header names, compact forms expanded */
    const char *value[SIP_MAX_HDRS];  /* one value each: lists are split */
    int nh;
    const char *body;
    int blen;
} sip_msg;

/* 0 on success; -1 if it is not a SIP message we can read. */
int         sip_parse(sip_msg *m, const char *data, int n);
/* The first value of a header (case-insensitive), or NULL. */
const char *sip_get(const sip_msg *m, const char *name);
/* The i-th value of a header, or NULL. */
const char *sip_get_n(const sip_msg *m, const char *name, int i);
int         sip_count(const sip_msg *m, const char *name);
/* CSeq's number and method. */
unsigned long sip_cseq(const sip_msg *m, char *method, int len);

/* A parameter of a header value (";tag=x"): 1 with its value in out ("" if
 * it has none), 0 if absent.  Parameters inside <...> are the URI's, not
 * the header's, and are skipped. */
int  sip_param(const char *value, const char *name, char *out, int len);
/* The URI of a name-addr ("Bob" <sip:...>;tag=x) or an addr-spec. */
void sip_uri_of(const char *value, char *out, int len);

typedef struct {
    char user[128];
    char host[128];
    int  port;                        /* 0 when the URI has none */
    char params[256];                 /* ";transport=udp;..." as written */
} sip_uri;
/* sip:user@host:port;params; 0 on success. */
int  sip_uri_parse(const char *uri, sip_uri *u);

/* Random tokens for tags, branches and Call-IDs. */
void sip_token(char *out, int len);

/* ---- building ---- */
typedef struct { char *p; int len, cap, over; } sip_buf;
void sip_buf_init(sip_buf *b, char *p, int cap);
void sip_add(sip_buf *b, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

/* ---- SDP ---- */
typedef struct {
    char addr[64];                    /* c= */
    int  port;                        /* m=audio port, 0 if none or disabled */
    int  pcmu, pcma;                  /* offered */
} sip_sdp;
int  sip_sdp_parse(const char *body, int len, sip_sdp *s);
/* An offer (both laws, mu-law first) or an answer (law: 0 PCMU, 8 PCMA). */
void sip_sdp_build(sip_buf *b, const char *addr, int port, int law, unsigned long session);

/* ---- digest ---- */
typedef struct {
    char realm[128], nonce[256], opaque[256], algorithm[32], qop[64];
    int  stale;
} sip_challenge;
/* Read a WWW- or Proxy-Authenticate value; 0 when it is a digest we can answer. */
int  sip_challenge_parse(const char *value, sip_challenge *c);
/* The Authorization value for one request. */
void sip_authorize(const sip_challenge *c, const char *method, const char *uri,
                   const char *user, const char *pass, unsigned nc, const char *cnonce,
                   char *out, int len);

#endif
