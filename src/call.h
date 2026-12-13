/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A call: two ends joined by a line.  The calling end is a modem that
 * dialled (a port, or a network caller's modem); the answering end is
 * whatever the number reached (a service's answering modem, or a port that
 * was rung).  Neither end knows what the other is, so any calling modem
 * can reach any answerer, and later steps add remote lines (another
 * instance, SIP, a sound card) as further kinds of end.
 *
 * An audio call carries 8 kHz modem audio both ways, one 20 ms block at a
 * time.  Each block passes through the call's taps, in order, on its way:
 * the place to listen to a call, record it, add line noise or insert
 * caller ID.  A data call (bypass) carries bytes instead and runs no modems.
 *
 * The exchange (exchange.h) makes calls and drives them; an end only answers,
 * leaves, and moves its audio or bytes.  Everything a call tells its ends
 * (answered, ended) happens from the exchange's clock, never from inside an
 * end's own callback, so an end may hang up from anywhere.
 */
#ifndef SM2_CALL_H
#define SM2_CALL_H

typedef struct sm2_call sm2_call;
typedef struct sm2_end sm2_end;

typedef enum { SM2_CALL_RINGING, SM2_CALL_UP, SM2_CALL_DONE } sm2_call_state;
typedef enum { SM2_TO_ANSWERER = 0, SM2_TO_CALLER = 1 } sm2_dir;

/* Why a call ended, as an end hears it. */
typedef enum {
    SM2_END_HANGUP = 0,    /* the other end hung up */
    SM2_END_BUSY,          /* the number was busy (no free answerer) */
    SM2_END_NOANSWER,      /* it rang out */
    SM2_END_FAILED         /* the number goes nowhere, or the line failed */
} sm2_end_why;

typedef struct {
    /* Audio calls: the block this end sends, and the block it hears.  The
     * caller runs from the start; the answerer only once it has answered. */
    void (*tx)(sm2_end *e, float *out, int n);
    void (*rx)(sm2_end *e, const float *in, int n);
    /* Data calls: bytes from the other end; returns how many were taken.
     * room (optional): how many it can take now. */
    int  (*data)(sm2_end *e, const unsigned char *d, int n);
    int  (*room)(sm2_end *e);
    /* Optional: called every block of an up data call, for flow control. */
    void (*poll)(sm2_end *e);
    /* Answerer: one ring cycle (the first comes at once, then every 6 s). */
    void (*ring)(sm2_end *e);
    /* Caller: the answerer picked up. */
    void (*answered)(sm2_end *e);
    /* The call is over for this end; it may be freed now. */
    void (*ended)(sm2_end *e, sm2_end_why why);
    /* Optional, for the dashboard: the rate its modem connected at, with
     * *mod set to the modulation ("V34", or "data" for a data call); 0
     * while it has none.  An end with no modem of its own leaves it out. */
    long (*rate)(sm2_end *e, const char **mod);
} sm2_end_ops;

struct sm2_end {
    const sm2_end_ops *ops;
    const char *name;      /* for logs */
    sm2_call *call;        /* set while the end is in a call */
    int bypass;            /* asks for data calls */
    int max_rings;         /* answerer: ring cycles before NO ANSWER; 0 never */
    const char *term;      /* caller: the terminal type to tell telnet hosts */
    int analog;            /* a real modem on an analog line (a sound card):
                              the modems we run against it leave out V.90 */
    /* caller: who is calling, for caller ID.  NULL or "" unknown; the
     * number may be "P", withheld.  Read once, when it dials. */
    const char *cid_number, *cid_name;
};

/* A tap sees every block of an audio call, and may change it.  While the
 * call rings it is offered the silence each way, for ring-back tone or
 * caller ID.  event: the call rang, was answered, or ended. */
typedef enum { SM2_TAP_RING, SM2_TAP_ANSWERED, SM2_TAP_ENDED } sm2_tap_event;
typedef struct {
    void (*audio)(void *ctx, sm2_call *c, sm2_dir dir, float *buf, int n);
    void (*event)(void *ctx, sm2_call *c, sm2_tap_event ev);
    void (*free)(void *ctx);             /* optional: the call is gone */
    void *ctx;
} sm2_tap;

#define SM2_CALL_MAX_TAPS 8

/* From an end: */
void sm2_call_answer(sm2_call *c);                      /* answerer picks up */
/* Answerer, while it rings: turn the call away (SM2_END_BUSY when the far
 * service refused, SM2_END_FAILED when it could not be reached). */
void sm2_call_refuse(sm2_call *c, sm2_end_why why);
void sm2_call_leave(sm2_call *c, sm2_end *e);           /* this end hangs up */
/* Data calls: send bytes to the other end; returns how many it took.
 * room: how many the other end can take now. */
int  sm2_call_send(sm2_call *c, sm2_end *from, const unsigned char *d, int n);
int  sm2_call_room(const sm2_call *c, const sm2_end *from);

/* About a call: */
sm2_call_state sm2_call_state_of(const sm2_call *c);
int         sm2_call_is_data(const sm2_call *c);
int         sm2_call_id(const sm2_call *c);
const char *sm2_call_number(const sm2_call *c);         /* as dialled */
sm2_end    *sm2_call_caller(const sm2_call *c);         /* NULL once it left */
/* Caller ID: the caller's number and name as it dialled ("" unknown). */
const char *sm2_call_cid_number(const sm2_call *c);
const char *sm2_call_cid_name(const sm2_call *c);
sm2_end    *sm2_call_answerer(const sm2_call *c);
/* 0 on success, -1 when the call has SM2_CALL_MAX_TAPS already. */
int         sm2_call_add_tap(sm2_call *c, const sm2_tap *t);

#endif
