/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The exchange and its calls (see exchange.h and call.h).
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bridge.h"
#include "conn.h"
#include "exchange.h"
#include "impair.h"
#include "log.h"
#include "net.h"
#include "peer.h"
#include "secure.h"
#include "sip.h"
#include "synthmdm.h"
#include "tones.h"

#define RING_MS 6000
#define MAX_NAMES 64
#define MAX_HOOKS 8

struct sm2_call {
    sm2_exchange *x;
    int id;
    char number[128];
    char cid_number[24], cid_name[24];
    char tag[24];
    sm2_end *caller, *answerer;
    sm2_call_state state;
    int data;
    long long next_ring;
    int rings;
    int pend_ring, pend_answered;
    sm2_end_why why_caller, why_answerer;
    sm2_tap taps[SM2_CALL_MAX_TAPS];
    int ntaps;
    sm2_tone ringback;       /* what the caller hears while it rings */
    long long started, answered_at;   /* loop ms: dialled, and picked up (0 not yet) */
    char caller_name[64], answerer_name[64];   /* kept for the dashboard after an end leaves */
    sm2_call *next;
};

typedef struct { char name[64]; sm2_answerer a; } port_reg;
typedef struct { char name[64]; char members[16][64]; int n; } hunt_group;

typedef struct {
    sm2_exchange *x;
    char name[64];
    char target[256];
    sm2_sock sock;
    int raw, bypass, max, active;
} listener;

struct sm2_exchange {
    sm2_loop *loop;
    const sm2_phonebook *pb;
    int ticker;
    sm2_call *calls;
    int ncalls, next_id;
    port_reg ports[MAX_NAMES];
    int nports;
    hunt_group hunts[MAX_NAMES];
    int nhunts;
    listener *listeners[MAX_NAMES];
    int nlisteners;
    struct { sm2_call_hook fn; void *ctx; } hooks[MAX_HOOKS];
    int nhooks;
    int echo_nodes, echo_busy;
    int gw_nodes, gw_busy;
    int ppp_nodes, ppp_busy;
    sm2_ppp_cfg ppp;
    sm2_impair_cfg line;     /* [line]: a worse line for every audio call */
    sm2_sec_cfg sec;         /* [tls] and [ssh] for the gateway */
    sm2_menu_cfg menu;       /* [menu]: the gateway's menu */
    int impair;
    sm2_peer_server *peer;   /* [peer]: calls from other instances */
    sm2_sip *sip;            /* SIP lines: made at the start when configured, else at the first SIP call */
    int peer_out;            /* peer calls out, for the log */
    long long block;         /* 20 ms blocks since start: the clock taps mix by */
    int tones;               /* [line] tones: ring-back on audio calls */
    struct sm2_speaker *speaker;
};

/* ---- calls, from their ends ---- */

static void call_done(sm2_call *c, sm2_end_why to_caller, sm2_end_why to_answerer)
{
    if (c->state == SM2_CALL_DONE) return;
    c->state = SM2_CALL_DONE;
    c->why_caller = to_caller;
    c->why_answerer = to_answerer;
}

void sm2_call_answer(sm2_call *c)
{
    if (c->state != SM2_CALL_RINGING || !c->answerer) return;
    c->state = SM2_CALL_UP;
    c->answered_at = sm2_loop_now(c->x->loop);
    c->pend_answered = 1;
    LOGI(c->tag, "%s answered", c->answerer->name);
}

void sm2_call_refuse(sm2_call *c, sm2_end_why why)
{
    if (c->state != SM2_CALL_RINGING) return;
    LOGI(c->tag, "%s", why == SM2_END_BUSY ? "busy" : "no connection");
    call_done(c, why, SM2_END_HANGUP);
}

void sm2_call_leave(sm2_call *c, sm2_end *e)
{
    if (e == c->caller) {
        c->caller = NULL;
        LOGI(c->tag, "%s hung up", e->name);
        call_done(c, SM2_END_HANGUP, SM2_END_HANGUP);
    } else if (e == c->answerer) {
        c->answerer = NULL;
        LOGI(c->tag, "%s hung up", e->name);
        call_done(c, SM2_END_HANGUP, SM2_END_HANGUP);
    }
    e->call = NULL;
}

int sm2_call_send(sm2_call *c, sm2_end *from, const unsigned char *d, int n)
{
    sm2_end *to = from == c->caller ? c->answerer : c->caller;
    if (!to || c->state != SM2_CALL_UP || !to->ops->data) return n;
    return to->ops->data(to, d, n);
}

int sm2_call_room(const sm2_call *c, const sm2_end *from)
{
    sm2_end *to = from == c->caller ? c->answerer : c->caller;
    if (!to || !to->ops->room) return 1 << 20;
    return to->ops->room(to);
}

sm2_call_state sm2_call_state_of(const sm2_call *c) { return c->state; }
int         sm2_call_is_data(const sm2_call *c) { return c->data; }
int         sm2_call_id(const sm2_call *c) { return c->id; }
const char *sm2_call_number(const sm2_call *c) { return c->number; }
sm2_end    *sm2_call_caller(const sm2_call *c) { return c->caller; }
const char *sm2_call_cid_number(const sm2_call *c) { return c->cid_number; }
const char *sm2_call_cid_name(const sm2_call *c) { return c->cid_name; }
sm2_end    *sm2_call_answerer(const sm2_call *c) { return c->answerer; }

int sm2_call_add_tap(sm2_call *c, const sm2_tap *t)
{
    if (c->ntaps == SM2_CALL_MAX_TAPS) return -1;
    c->taps[c->ntaps++] = *t;
    return 0;
}

static void tap_audio(sm2_call *c, sm2_dir dir, float *buf, int n)
{
    int i;
    for (i = 0; i < c->ntaps; i++)
        if (c->taps[i].audio) c->taps[i].audio(c->taps[i].ctx, c, dir, buf, n);
}

static void tap_event(sm2_call *c, sm2_tap_event ev)
{
    int i;
    for (i = 0; i < c->ntaps; i++)
        if (c->taps[i].event) c->taps[i].event(c->taps[i].ctx, c, ev);
}

/* ---- the clock ---- */

static void step_call(sm2_call *c, long long now)
{
    float a[SM_BLOCK], b[SM_BLOCK];

    if (c->state == SM2_CALL_RINGING) {
        if (now >= c->next_ring) {
            if (c->answerer && c->answerer->max_rings && c->rings >= c->answerer->max_rings) {
                LOGI(c->tag, "no answer");
                call_done(c, SM2_END_NOANSWER, SM2_END_HANGUP);
                return;
            }
            c->rings++;
            c->next_ring = now + RING_MS;
            c->pend_ring = 1;
        }
        if (c->data) {
            if (c->caller && c->caller->ops->poll) c->caller->ops->poll(c->caller);
            return;
        }
        /* the caller hears the line while it rings; the answerer is on hook */
        if (c->caller) c->caller->ops->tx(c->caller, a, SM_BLOCK);
        else memset(a, 0, sizeof a);
        memset(b, 0, sizeof b);
        if (c->x->tones) sm2_tone_add(&c->ringback, b, SM_BLOCK);
        tap_audio(c, SM2_TO_ANSWERER, a, SM_BLOCK);
        tap_audio(c, SM2_TO_CALLER, b, SM_BLOCK);
        if (c->caller) c->caller->ops->rx(c->caller, b, SM_BLOCK);
        return;
    }
    if (c->state != SM2_CALL_UP) return;
    if (c->data) {
        if (c->caller && c->caller->ops->poll) c->caller->ops->poll(c->caller);
        if (c->answerer && c->answerer->ops->poll) c->answerer->ops->poll(c->answerer);
        return;
    }
    if (c->caller) c->caller->ops->tx(c->caller, a, SM_BLOCK);
    else memset(a, 0, sizeof a);
    if (c->answerer) c->answerer->ops->tx(c->answerer, b, SM_BLOCK);
    else memset(b, 0, sizeof b);
    tap_audio(c, SM2_TO_ANSWERER, a, SM_BLOCK);
    tap_audio(c, SM2_TO_CALLER, b, SM_BLOCK);
    if (c->caller) c->caller->ops->rx(c->caller, b, SM_BLOCK);
    if (c->answerer) c->answerer->ops->rx(c->answerer, a, SM_BLOCK);
}

/* What the call has to tell its ends, now that no end is inside a callback. */
static void notify(sm2_call *c)
{
    if (c->pend_ring && c->state == SM2_CALL_RINGING && c->answerer) {
        c->pend_ring = 0;
        tap_event(c, SM2_TAP_RING);
        if (c->answerer->ops->ring) c->answerer->ops->ring(c->answerer);
    }
    if (c->pend_answered) {
        c->pend_answered = 0;
        tap_event(c, SM2_TAP_ANSWERED);
        if (c->caller && c->caller->ops->answered) c->caller->ops->answered(c->caller);
    }
    if (c->state == SM2_CALL_DONE) {
        sm2_end *e = c->caller;
        if (e) { c->caller = NULL; e->call = NULL; e->ops->ended(e, c->why_caller); }
        e = c->answerer;
        if (e) { c->answerer = NULL; e->call = NULL; e->ops->ended(e, c->why_answerer); }
    }
}

static void free_call(sm2_call *c)
{
    int i;
    tap_event(c, SM2_TAP_ENDED);
    for (i = 0; i < c->ntaps; i++)
        if (c->taps[i].free) c->taps[i].free(c->taps[i].ctx);
    free(c);
}

static void reap(sm2_exchange *x)
{
    sm2_call **pp = &x->calls;
    while (*pp) {
        sm2_call *c = *pp;
        if (c->state == SM2_CALL_DONE && !c->caller && !c->answerer) {
            *pp = c->next;
            x->ncalls--;
            free_call(c);
        } else pp = &c->next;
    }
}

static void tick(void *ctx, long long now)
{
    sm2_exchange *x = (sm2_exchange *)ctx;
    sm2_call *c;
    x->block++;
    for (c = x->calls; c; c = c->next)
        if (c->state != SM2_CALL_DONE) step_call(c, now);
    /* new calls made from here go to the head of the list; they run next tick */
    for (c = x->calls; c; c = c->next) notify(c);
    reap(x);
}

/* ---- dialling ---- */

static port_reg *find_port(sm2_exchange *x, const char *name)
{
    int i;
    for (i = 0; i < x->nports; i++)
        if (sm2_strcaseeq(x->ports[i].name, name)) return &x->ports[i];
    return NULL;
}

static hunt_group *find_hunt(sm2_exchange *x, const char *name)
{
    int i;
    for (i = 0; i < x->nhunts; i++)
        if (sm2_strcaseeq(x->hunts[i].name, name)) return &x->hunts[i];
    return NULL;
}

static void join(sm2_call *c, sm2_end *e)
{
    c->answerer = e;
    snprintf(c->answerer_name, sizeof c->answerer_name, "%s", e->name ? e->name : "");
    e->call = c;
    if (e->bypass) c->data = 1;
}

static int offer_port(sm2_call *c, port_reg *p)
{
    sm2_end *e = NULL;
    if (p->a.offer(p->a.ctx, c, &e) != 0 || !e) return -1;
    join(c, e);
    return 0;
}

/* Where a number goes, if anywhere it can go now. */
static int check(sm2_exchange *x, const char *number, sm2_target *t, char *err, int errlen)
{
    if (sm2_phonebook_lookup(x->pb, number, t, err, errlen)) return -1;
    switch (t->kind) {
    case SM2_T_PORT:
        if (!find_port(x, t->name)) {
            snprintf(err, (size_t)errlen, strncmp(t->name, "sound:", 6) ? "no port is named %s" : "no sound line is named %s",
                     strncmp(t->name, "sound:", 6) ? t->name : t->name + 6);
            return -1;
        }
        break;
    case SM2_T_HUNT:
        if (!find_hunt(x, t->name)) { snprintf(err, (size_t)errlen, "no hunt group is named %s", t->name); return -1; }
        break;
    case SM2_T_SIP:
        if (!x->sip && !(x->sip = sm2_sip_new(x, NULL, err, errlen))) return -1;
        if (sm2_sip_check(x->sip, t->host, err, errlen)) return -1;
        break;
    default:
        break;
    }
    return 0;
}

static void line_audio(void *ctx, sm2_call *c, sm2_dir dir, float *buf, int n)
{
    (void)c;
    sm2_impair_run((sm2_impair *)ctx, dir == SM2_TO_ANSWERER ? 0 : 1, buf, n);
}
static void line_free(void *ctx) { sm2_impair_free((sm2_impair *)ctx); }

int sm2_exchange_check(sm2_exchange *x, const char *number, char *err, int errlen)
{
    sm2_target t;
    return check(x, number, &t, err, errlen);
}

sm2_call *sm2_exchange_dial(sm2_exchange *x, sm2_end *caller, const char *number,
                            char *err, int errlen)
{
    sm2_target t;
    sm2_call *c;
    char desc[300], why[200];
    int i;

    if (check(x, number, &t, err, errlen)) return NULL;

    c = (sm2_call *)calloc(1, sizeof *c);
    if (!c) abort();
    c->x = x;
    c->id = ++x->next_id;
    snprintf(c->tag, sizeof c->tag, "call %d", c->id);
    snprintf(c->number, sizeof c->number, "%s", number);
    snprintf(c->cid_number, sizeof c->cid_number, "%s", caller->cid_number ? caller->cid_number : "");
    snprintf(c->cid_name, sizeof c->cid_name, "%s", caller->cid_name ? caller->cid_name : "");
    c->caller = caller;
    caller->call = c;
    snprintf(c->caller_name, sizeof c->caller_name, "%s", caller->name ? caller->name : "");
    c->started = sm2_loop_now(x->loop);
    c->data = caller->bypass;
    c->state = SM2_CALL_RINGING;
    c->next_ring = sm2_loop_now(x->loop);      /* the first ring at once */
    sm2_tone_start(&c->ringback, SM2_TONE_RINGBACK);   /* its cadence keeps time with the rings */
    c->next = x->calls;
    x->calls = c;
    x->ncalls++;
    if (x->impair && !c->data) {   /* first, so the speaker and recordings hear the line as the modems do */
        sm2_tap t;
        t.audio = line_audio;
        t.event = NULL;
        t.free = line_free;
        t.ctx = sm2_impair_new(&x->line, (unsigned long)c->id);
        sm2_call_add_tap(c, &t);
    }
    for (i = 0; i < x->nhooks; i++) x->hooks[i].fn(x->hooks[i].ctx, c);
    sm2_target_format(&t, desc, sizeof desc);
    LOGI(c->tag, "%s dials %s -> %s", caller->name, number, desc);

    switch (t.kind) {
    case SM2_T_ECHO:
        if (x->echo_busy >= x->echo_nodes) { sm2_call_refuse(c, SM2_END_BUSY); break; }
        join(c, sm2_bridge_echo(&x->echo_busy));
        sm2_bridge_joined(c->answerer);
        break;
    case SM2_T_TELNET:
    case SM2_T_TCP:
    case SM2_T_TELNETS:
    case SM2_T_TLS:
    case SM2_T_SSH: {
        sm2_end *e;
        sm2_conn_secure sec;
        memset(&sec, 0, sizeof sec);
        sec.kind = t.kind == SM2_T_SSH ? SM2_SEC_SSH
                 : t.kind == SM2_T_TELNETS || t.kind == SM2_T_TLS ? SM2_SEC_TLS : SM2_SEC_NONE;
        sec.cfg = &x->sec;
        sec.user = t.user;
        sec.password = t.password;
        sec.term = caller->term;
        if (x->gw_busy >= x->gw_nodes) { sm2_call_refuse(c, SM2_END_BUSY); break; }
        e = sm2_bridge_gateway(x->loop, t.host, t.port, t.kind == SM2_T_TELNET || t.kind == SM2_T_TELNETS,
                               &sec, caller->term, &x->gw_busy, why, sizeof why);
        memset(t.password, 0, sizeof t.password);
        if (!e) { LOGI(c->tag, "%s", why); sm2_call_refuse(c, SM2_END_FAILED); break; }
        join(c, e);
        sm2_bridge_joined(e);
        break;
    }
    case SM2_T_MENU:
        if (x->gw_busy >= x->gw_nodes) { sm2_call_refuse(c, SM2_END_BUSY); break; }
        join(c, sm2_bridge_menu(x->loop, &x->menu, &x->sec, caller->term, &x->gw_busy));
        sm2_bridge_joined(c->answerer);
        break;
    case SM2_T_PPP:
    case SM2_T_SLIP:
        if (x->ppp_busy >= x->ppp_nodes) { sm2_call_refuse(c, SM2_END_BUSY); break; }
        join(c, sm2_bridge_ppp(x->loop, t.kind == SM2_T_SLIP, &x->ppp, &x->ppp_busy));
        sm2_bridge_joined(c->answerer);
        break;
    case SM2_T_PEER: {
        sm2_end *e;
        if (caller->bypass) {
            LOGI(c->tag, "peer lines carry modem audio; a bypass port cannot use them");
            sm2_call_refuse(c, SM2_END_FAILED);
            break;
        }
        e = sm2_peer_call(x->loop, t.host, t.port, number, &x->peer_out, why, sizeof why);
        if (!e) { LOGI(c->tag, "%s", why); sm2_call_refuse(c, SM2_END_FAILED); break; }
        join(c, e);
        sm2_peer_joined(e);
        break;
    }
    case SM2_T_SIP: {
        sm2_end *e;
        if (caller->bypass) {
            LOGI(c->tag, "SIP lines carry modem audio; a bypass port cannot use them");
            sm2_call_refuse(c, SM2_END_FAILED);
            break;
        }
        e = sm2_sip_call(x->sip, t.host, number, c->cid_number, c->cid_name, why, sizeof why);
        if (!e) { LOGI(c->tag, "%s", why); sm2_call_refuse(c, SM2_END_FAILED); break; }
        join(c, e);
        sm2_sip_joined(e);
        break;
    }
    case SM2_T_PORT:
        if (offer_port(c, find_port(x, t.name))) sm2_call_refuse(c, SM2_END_BUSY);
        break;
    case SM2_T_HUNT: {
        hunt_group *g = find_hunt(x, t.name);
        for (i = 0; i < g->n; i++) {
            port_reg *p = find_port(x, g->members[i]);
            if (p && offer_port(c, p) == 0) break;
        }
        if (i == g->n) sm2_call_refuse(c, SM2_END_BUSY);
        break;
    }
    default:
        sm2_call_refuse(c, SM2_END_FAILED);
        break;
    }
    return c;
}

/* ---- ports and hooks ---- */

int sm2_exchange_add_port(sm2_exchange *x, const char *name, const sm2_answerer *a)
{
    if (find_port(x, name) || x->nports == MAX_NAMES) return -1;
    snprintf(x->ports[x->nports].name, sizeof x->ports[0].name, "%s", name);
    x->ports[x->nports].a = *a;
    x->nports++;
    return 0;
}

void sm2_exchange_remove_port(sm2_exchange *x, const char *name)
{
    port_reg *p = find_port(x, name);
    if (!p) return;
    *p = x->ports[--x->nports];
}

int sm2_exchange_on_call(sm2_exchange *x, sm2_call_hook fn, void *ctx)
{
    if (x->nhooks == MAX_HOOKS) return -1;
    x->hooks[x->nhooks].fn = fn;
    x->hooks[x->nhooks].ctx = ctx;
    x->nhooks++;
    return 0;
}

/* ---- listeners ---- */

static void on_accept(void *ctx, sm2_sock ls)
{
    listener *l = (listener *)ctx;
    char peer[80], err[200];
    sm2_conn_sink cs;
    sm2_conn *conn;
    sm2_end *e;
    sm2_sock s = sm2_tcp_accept(ls, peer, sizeof peer);
    if (s == SM2_BAD_SOCK) return;
    memset(&cs, 0, sizeof cs);
    conn = sm2_conn_adopt(l->x->loop, s, l->raw ? SM2_CONN_RAW : SM2_CONN_TELNET_SERVER, peer, &cs);
    if (l->active >= l->max) {
        LOGI(l->name, "caller %s: all %d lines in use", peer, l->max);
        sm2_conn_send_text(conn, "BUSY\r\n");
        sm2_conn_close_after_flush(conn);
        return;
    }
    LOGI(l->name, "caller %s", peer);
    e = sm2_bridge_caller(l->x->loop, conn, l->bypass, l->raw, &l->active);
    if (!sm2_exchange_dial(l->x, e, l->target, err, sizeof err)) sm2_bridge_caller_failed(e, err);
}

int sm2_exchange_listen(sm2_exchange *x, const char *name, const char *address,
                        const char *target, int raw, int bypass, int callers,
                        char *err, int errlen)
{
    char host[256], why[200];
    int port;
    listener *l;
    if (x->nlisteners == MAX_NAMES) { snprintf(err, (size_t)errlen, "too many listeners"); return -1; }
    if (sm2_parse_hostport(address, host, sizeof host, &port)) {
        snprintf(err, (size_t)errlen, "%s: use [host:]port", address);
        return -1;
    }
    l = (listener *)calloc(1, sizeof *l);
    if (!l) abort();
    l->x = x;
    snprintf(l->name, sizeof l->name, "%s", name);
    snprintf(l->target, sizeof l->target, "%s", target);
    l->raw = raw;
    l->bypass = bypass;
    l->max = callers > 0 ? callers : 4;
    l->sock = sm2_tcp_listen(host, port, why, sizeof why);
    if (l->sock == SM2_BAD_SOCK) {
        snprintf(err, (size_t)errlen, "%s: %s", address, why);
        free(l);
        return -1;
    }
    sm2_loop_watch(x->loop, l->sock, on_accept, l);
    x->listeners[x->nlisteners++] = l;
    LOGI(l->name, "network callers on %s port %d call %s", host[0] ? host : "every address",
         sm2_sock_local_port(l->sock), target);
    return 0;
}

static void free_listener(sm2_exchange *x, listener *l)
{
    sm2_loop_unwatch(x->loop, l->sock);
    sm2_sock_close(l->sock);
    free(l);
}

void sm2_exchange_unlisten(sm2_exchange *x, const char *name)
{
    int i;
    for (i = 0; i < x->nlisteners; i++)
        if (sm2_strcaseeq(x->listeners[i]->name, name)) {
            /* its callers still count against it; they keep a pointer to the count */
            if (x->listeners[i]->active) { x->listeners[i]->max = 0; return; }
            free_listener(x, x->listeners[i]);
            x->listeners[i] = x->listeners[--x->nlisteners];
            return;
        }
}

int sm2_exchange_listen_port(const sm2_exchange *x, const char *name)
{
    int i;
    for (i = 0; i < x->nlisteners; i++)
        if (sm2_strcaseeq(x->listeners[i]->name, name)) return sm2_sock_local_port(x->listeners[i]->sock);
    return -1;
}

int sm2_exchange_ncalls(const sm2_exchange *x) { return x->ncalls; }

/* ---- for the dashboard ---- */

sm2_call  *sm2_exchange_calls(const sm2_exchange *x) { return x->calls; }
sm2_call  *sm2_call_next(const sm2_call *c) { return c->next; }
long long  sm2_call_started(const sm2_call *c) { return c->started; }
long long  sm2_call_answered_at(const sm2_call *c) { return c->answered_at; }
const char *sm2_call_caller_name(const sm2_call *c) { return c->caller_name; }
const char *sm2_call_answerer_name(const sm2_call *c) { return c->answerer_name; }

int sm2_exchange_hangup(sm2_exchange *x, int id)
{
    sm2_call *c;
    for (c = x->calls; c; c = c->next)
        if (c->id == id && c->state != SM2_CALL_DONE) {
            LOGI(c->tag, "hung up from the dashboard");
            call_done(c, SM2_END_HANGUP, SM2_END_HANGUP);
            return 0;
        }
    return -1;
}

int sm2_exchange_pools(const sm2_exchange *x, sm2_pool_info *out, int max)
{
    int n = 0;
    if (n < max) { out[n].name = "echo"; out[n].nodes = x->echo_nodes; out[n].busy = x->echo_busy; n++; }
    if (n < max) { out[n].name = "gateway"; out[n].nodes = x->gw_nodes; out[n].busy = x->gw_busy; n++; }
    if (n < max) { out[n].name = "ppp"; out[n].nodes = x->ppp_nodes; out[n].busy = x->ppp_busy; n++; }
    return n;
}

int sm2_exchange_ports(const sm2_exchange *x, sm2_port_info *out, int max)
{
    int i;
    for (i = 0; i < x->nports && i < max; i++) {
        const sm2_answerer *a = &x->ports[i].a;
        out[i].name = x->ports[i].name;
        out[i].state = a->state ? a->state(a->ctx) : "";
        out[i].detail = a->detail ? a->detail : "";
    }
    return i;
}

int sm2_exchange_hunts(const sm2_exchange *x, sm2_hunt_info *out, int max)
{
    int i, k;
    for (i = 0; i < x->nhunts && i < max; i++) {
        out[i].name = x->hunts[i].name;
        out[i].n = x->hunts[i].n;
        for (k = 0; k < x->hunts[i].n && k < 16; k++) out[i].members[k] = x->hunts[i].members[k];
    }
    return i;
}

int sm2_exchange_listeners(const sm2_exchange *x, sm2_listener_info *out, int max)
{
    int i;
    for (i = 0; i < x->nlisteners && i < max; i++) {
        const listener *l = x->listeners[i];
        out[i].name = l->name;
        out[i].target = l->target;
        out[i].port = sm2_sock_local_port(l->sock);
        out[i].active = l->active;
        out[i].max = l->max;
        out[i].raw = l->raw;
        out[i].bypass = l->bypass;
    }
    return i;
}
long long sm2_exchange_block(const sm2_exchange *x) { return x->block; }
int  sm2_exchange_peer_port(const sm2_exchange *x) { return x->peer ? sm2_peer_server_port(x->peer) : -1; }
struct sm2_sip *sm2_exchange_sip(const sm2_exchange *x) { return x->sip; }
int  sm2_exchange_tones(const sm2_exchange *x) { return x->tones; }
void sm2_exchange_set_speaker(sm2_exchange *x, struct sm2_speaker *s) { x->speaker = s; }
struct sm2_speaker *sm2_exchange_speaker(const sm2_exchange *x) { return x->speaker; }
int sm2_exchange_nlisteners(const sm2_exchange *x) { return x->nlisteners; }
sm2_loop *sm2_exchange_loop(const sm2_exchange *x) { return x->loop; }

/* ---- configuration ---- */

static int yesno(const char *v, int *out)
{
    if (sm2_strcaseeq(v, "yes") || sm2_strcaseeq(v, "on") || sm2_strcaseeq(v, "true") || !strcmp(v, "1")) { *out = 1; return 0; }
    if (sm2_strcaseeq(v, "no") || sm2_strcaseeq(v, "off") || sm2_strcaseeq(v, "false") || !strcmp(v, "0")) { *out = 0; return 0; }
    return -1;
}

static int read_hunt(sm2_exchange *x, const sm2_cfg *cfg, const char *sec, char *err, int errlen)
{
    hunt_group *g;
    const char *v = sm2_cfg_get(cfg, sec, "ports", "");
    if (x->nhunts == MAX_NAMES) { snprintf(err, (size_t)errlen, "too many hunt groups"); return -1; }
    g = &x->hunts[x->nhunts];
    memset(g, 0, sizeof *g);
    snprintf(g->name, sizeof g->name, "%s", sec + 5);
    while (*v) {
        size_t n;
        while (*v == ',' || isspace((unsigned char)*v)) v++;
        if (!*v) break;
        for (n = 0; v[n] && v[n] != ',' && !isspace((unsigned char)v[n]); n++) {}
        if (g->n == 16 || n >= sizeof g->members[0]) { snprintf(err, (size_t)errlen, "[%s] ports: too many, or a name too long", sec); return -1; }
        memcpy(g->members[g->n], v, n);
        g->members[g->n][n] = 0;
        g->n++;
        v += n;
    }
    if (!g->n) { snprintf(err, (size_t)errlen, "[%s] ports: name the ports, a, b, c", sec); return -1; }
    x->nhunts++;
    return 0;
}

static int read_listen(sm2_exchange *x, const sm2_cfg *cfg, const char *sec, char *err, int errlen)
{
    const char *addr = sm2_cfg_get(cfg, sec, "address", "");
    const char *target = sm2_cfg_get(cfg, sec, "target", "");
    const char *mode = sm2_cfg_get(cfg, sec, "mode", "telnet");
    int raw = 0, bypass = 0, bad = 0;
    long callers = sm2_cfg_get_int(cfg, sec, "callers", 4, &bad);
    char why[300];
    if (!addr[0] || !target[0]) { snprintf(err, (size_t)errlen, "[%s] needs address and target", sec); return -1; }
    if (sm2_strcaseeq(mode, "raw")) raw = 1;
    else if (!sm2_strcaseeq(mode, "telnet")) { snprintf(err, (size_t)errlen, "[%s] mode: use telnet or raw", sec); return -1; }
    if (yesno(sm2_cfg_get(cfg, sec, "bypass", "no"), &bypass)) { snprintf(err, (size_t)errlen, "[%s] bypass: use yes or no", sec); return -1; }
    if (bad || callers < 1 || callers > 1000) { snprintf(err, (size_t)errlen, "[%s] callers: a number from 1", sec); return -1; }
    if (sm2_exchange_listen(x, sec + 7, addr, target, raw, bypass, (int)callers, why, sizeof why)) {
        snprintf(err, (size_t)errlen, "[%s] %s", sec, why);
        return -1;
    }
    return 0;
}

static int read_peer(sm2_exchange *x, const sm2_cfg *cfg, char *err, int errlen)
{
    const char *addr = sm2_cfg_get(cfg, "peer", "listen", "");
    int bad = 0;
    long calls = sm2_cfg_get_int(cfg, "peer", "calls", 4, &bad);
    char why[300];
    if (bad || calls < 1 || calls > 1000) { snprintf(err, (size_t)errlen, "[peer] calls: a number from 1"); return -1; }
    if (!addr[0]) return 0;
    x->peer = sm2_peer_listen(x, addr, sm2_cfg_get(cfg, "peer", "target", ""), (int)calls, why, sizeof why);
    if (!x->peer) { snprintf(err, (size_t)errlen, "[peer] listen = %s", why); return -1; }
    return 0;
}

static int nodes(const sm2_cfg *cfg, const char *sec, int def, int *out, char *err, int errlen)
{
    int bad = 0;
    long v = sm2_cfg_get_int(cfg, sec, "nodes", def, &bad);
    if (bad || v < 0 || v > 1000) { snprintf(err, (size_t)errlen, "[%s] nodes: a number from 0", sec); return -1; }
    *out = (int)v;
    return 0;
}

sm2_exchange *sm2_exchange_new(sm2_loop *loop, const sm2_phonebook *pb, const sm2_cfg *cfg,
                               char *err, int errlen)
{
    sm2_exchange *x = (sm2_exchange *)calloc(1, sizeof *x);
    int i;
    if (!x) abort();
    x->loop = loop;
    x->pb = pb;
    x->echo_nodes = 4;
    x->gw_nodes = 8;
    x->tones = 1;
    if (sm2_ppp_read_cfg(cfg, &x->ppp, &x->ppp_nodes, err, errlen)) goto fail;
    if (sm2_impair_read_cfg(cfg, &x->line, err, errlen)) goto fail;
    if (sm2_sec_cfg_read(cfg, &x->sec, err, errlen)) goto fail;
    if (sm2_menu_read_cfg(cfg, &x->menu, err, errlen)) goto fail;
    x->impair = sm2_impair_active(&x->line);
    if (x->impair) {
        char d[200];
        sm2_impair_describe(&x->line, d, sizeof d);
        LOGI("exchange", "every audio call's line: %s", d);
    }
    if (cfg) {
        if (yesno(sm2_cfg_get(cfg, "line", "tones", "yes"), &x->tones)) {
            snprintf(err, (size_t)errlen, "[line] tones: use yes or no");
            goto fail;
        }
        if (nodes(cfg, "service echo", 4, &x->echo_nodes, err, errlen) ||
            nodes(cfg, "service gateway", 8, &x->gw_nodes, err, errlen) ||
            read_peer(x, cfg, err, errlen)) goto fail;
        for (i = 0; i < sm2_cfg_nsections(cfg); i++) {
            const char *sec = sm2_cfg_section(cfg, i);
            if (!strcmp(sec, "sip") || !strncmp(sec, "sip account ", 12)) {
                char why[300];
                x->sip = sm2_sip_new(x, cfg, why, sizeof why);
                if (!x->sip) { snprintf(err, (size_t)errlen, "%s", why); goto fail; }
                break;
            }
        }
        for (i = 0; i < sm2_cfg_nsections(cfg); i++) {
            const char *sec = sm2_cfg_section(cfg, i);
            if (!strncmp(sec, "hunt ", 5) && sec[5]) { if (read_hunt(x, cfg, sec, err, errlen)) goto fail; }
            else if (!strncmp(sec, "listen ", 7) && sec[7]) { if (read_listen(x, cfg, sec, err, errlen)) goto fail; }
            else if (!strncmp(sec, "service ", 8) && strcmp(sec + 8, "echo") && strcmp(sec + 8, "gateway") &&
                     strcmp(sec + 8, "ppp")) {
                snprintf(err, (size_t)errlen, "[%s]: the services are echo, gateway and ppp", sec);
                goto fail;
            }
        }
    }
    x->ticker = sm2_loop_add_ticker(loop, 20, tick, x);
    return x;
fail:
    sm2_exchange_free(x);
    return NULL;
}

void sm2_exchange_free(sm2_exchange *x)
{
    int i;
    if (!x) return;
    if (x->ticker) sm2_loop_remove_ticker(x->loop, x->ticker);
    /* end what is left (ports have already left their calls) */
    while (x->calls) {
        sm2_call *c = x->calls;
        call_done(c, SM2_END_HANGUP, SM2_END_HANGUP);
        c->pend_ring = c->pend_answered = 0;
        notify(c);
        x->calls = c->next;
        free_call(c);
    }
    for (i = 0; i < x->nlisteners; i++) free_listener(x, x->listeners[i]);
    sm2_peer_server_free(x->peer);
    sm2_sip_free(x->sip);
    free(x);
}
