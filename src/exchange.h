/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The exchange: where calling modems meet answerers.  It holds the two
 * sides apart and joins them per call.
 *
 * Call side: anything that dials.  A modem port (a COM port, a pty, DOSBox),
 * or a caller from the network, who gets a calling modem of its own.  A call
 * that comes in on a line (SIP, a peer line, a listener) has its far end
 * join here as a caller that rings the line's target: we are an end of every
 * call, never a telephone company, so digits matter only when a modem here
 * dials out, and an incoming call's number is caller ID at most.
 *
 * Answer side: anything a dialled number or a line's target reaches.
 *   - Services, each a pool of answering modems: the echo; the telnet
 *     gateway, which answers the call's audio and carries its data to a
 *     telnet or TCP host; and ppp, dial-up networking with PPP or SLIP
 *     (ppp.h).  A pool takes as many calls at once as it has nodes; the
 *     next caller hears BUSY.
 *   - Sound lines (sound.h), the real modem on a sound card, rung as
 *     sound:NAME; they register as ports do.
 *   - Modem ports, rung by name (port:NAME) or through a hunt group
 *     (hunt:NAME), which rings the first free port of a list: a multi-node
 *     BBS on several COM ports.
 *
 * Every call runs on the exchange's one 20 ms clock, as many at once as
 * there are ends to make them.  A call from a COM port to the gateway is the
 * two sides meeting in one process: two emulated modems talking audio.
 *
 * Configuration it reads:
 *   [service echo]      nodes = 4        calls the echo takes at once
 *   [service gateway]   nodes = 8        telnet and TCP calls at once
 *   [service ppp]       nodes = 4        PPP and SLIP calls at once, and
 *                                        their network (ppp.h)
 *   [hunt NAME]         ports = a, b, c  ports hunt:NAME rings, in order
 *   [listen NAME]       address = [HOST:]PORT   network callers connect here
 *                       target = what they call (port:NAME, hunt:NAME, echo...)
 *                       mode = telnet (default) or raw
 *                       callers = 4      callers at once
 *                       bypass = no      yes: data calls, no modem audio
 *   [peer]              listen = [HOST:]PORT   other instances call in here
 *                       target = TARGET  what they ring (default: the gateway's menu)
 *                       calls = 4        peer calls at once (see peer.h)
 *   [sip], [sip account NAME]   SIP lines (see sip.h)
 *   [line]              tones = yes      call-progress sounds: dial tone,
 *                                        DTMF and ring-back (no: silence)
 * A port's own listen setting is a listener whose target is that port.
 */
#ifndef SM2_EXCHANGE_H
#define SM2_EXCHANGE_H

#include "call.h"
#include "config.h"
#include "loop.h"
#include "phonebook.h"

typedef struct sm2_exchange sm2_exchange;

/* NULL (err says why) if a section is wrong or a listener cannot open. */
sm2_exchange *sm2_exchange_new(sm2_loop *loop, const sm2_phonebook *pb, const sm2_cfg *cfg,
                               char *err, int errlen);
void          sm2_exchange_free(sm2_exchange *x);
sm2_loop     *sm2_exchange_loop(const sm2_exchange *x);

/* An answerer that registers by name: a port.  offer is asked to join a
 * call that rings it: 0 with *end set (it rings), or SM2_END_BUSY. */
typedef struct {
    int  (*offer)(void *ctx, sm2_call *c, sm2_end **end);
    void *ctx;
    /* Optional, for the dashboard: a word for what it is doing now ("idle",
     * "ringing", "online"...), and a fixed note on what it is (its DTE). */
    const char *(*state)(void *ctx);
    const char *detail;
} sm2_answerer;
int  sm2_exchange_add_port(sm2_exchange *x, const char *name, const sm2_answerer *a);
void sm2_exchange_remove_port(sm2_exchange *x, const char *name);

/* Dial: the caller joins a new call to whatever the number reaches.  NULL
 * (err says why) when the number goes nowhere; otherwise the caller hears
 * answered or ended later, from the exchange's clock. */
sm2_call *sm2_exchange_dial(sm2_exchange *x, sm2_end *caller, const char *number,
                            char *err, int errlen);

/* Whether a number goes anywhere now, without dialling it: 0, or -1 with
 * err saying why.  A port checks before it plays its dialling. */
int  sm2_exchange_check(sm2_exchange *x, const char *number, char *err, int errlen);

/* Run fn for every new call, before it starts: to add taps. */
typedef void (*sm2_call_hook)(void *ctx, sm2_call *c);
int  sm2_exchange_on_call(sm2_exchange *x, sm2_call_hook fn, void *ctx);

/* A listener for network callers; 0 on success.  For ports' listen setting. */
int  sm2_exchange_listen(sm2_exchange *x, const char *name, const char *address,
                         const char *target, int raw, int bypass, int callers,
                         char *err, int errlen);
void sm2_exchange_unlisten(sm2_exchange *x, const char *name);
/* The TCP port a listener is bound to (tests listen on port 0), or -1. */
int  sm2_exchange_listen_port(const sm2_exchange *x, const char *name);

int  sm2_exchange_ncalls(const sm2_exchange *x);    /* calls in progress */
int  sm2_exchange_nlisteners(const sm2_exchange *x);
/* The TCP port [peer] listens on (tests listen on port 0), or -1. */
int  sm2_exchange_peer_port(const sm2_exchange *x);

/* ---- what the dashboard reads (dash.h) ---- */

/* The calls in progress: the first, then each next; NULL at the end. */
sm2_call   *sm2_exchange_calls(const sm2_exchange *x);
sm2_call   *sm2_call_next(const sm2_call *c);
long long   sm2_call_started(const sm2_call *c);       /* loop ms it was dialled */
long long   sm2_call_answered_at(const sm2_call *c);   /* loop ms it was answered, 0 not yet */
/* The ends' names, kept after an end leaves ("" no answerer yet). */
const char *sm2_call_caller_name(const sm2_call *c);
const char *sm2_call_answerer_name(const sm2_call *c);
/* Hang a call up, both ends hearing that the other hung up: 0, or -1 when
 * there is no such call in progress. */
int         sm2_exchange_hangup(sm2_exchange *x, int id);

typedef struct { const char *name; int nodes, busy; } sm2_pool_info;
typedef struct { const char *name, *state, *detail; } sm2_port_info;
typedef struct { const char *name; int n; const char *members[16]; } sm2_hunt_info;
typedef struct { const char *name, *target; int port, active, max, raw, bypass; } sm2_listener_info;
/* Each fills up to max entries and returns how many.  The strings belong
 * to the exchange and last until it changes. */
int sm2_exchange_pools(const sm2_exchange *x, sm2_pool_info *out, int max);
int sm2_exchange_ports(const sm2_exchange *x, sm2_port_info *out, int max);   /* ports and sound lines */
int sm2_exchange_hunts(const sm2_exchange *x, sm2_hunt_info *out, int max);
int sm2_exchange_listeners(const sm2_exchange *x, sm2_listener_info *out, int max);

/* The SIP lines, NULL until configured or first used (see sip.h). */
struct sm2_sip;
struct sm2_sip *sm2_exchange_sip(const sm2_exchange *x);

/* The exchange's clock in 20 ms blocks: every call's audio of one tick has
 * the same block number, which the speaker mixes by. */
long long sm2_exchange_block(const sm2_exchange *x);
/* [line] tones: whether ports play dialling and calls play ring-back. */
int  sm2_exchange_tones(const sm2_exchange *x);
/* The speaker ports listen through, NULL for none (see speaker.h). */
struct sm2_speaker;
void sm2_exchange_set_speaker(sm2_exchange *x, struct sm2_speaker *s);
struct sm2_speaker *sm2_exchange_speaker(const sm2_exchange *x);

#endif
