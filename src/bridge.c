/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Bridges (see bridge.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bridge.h"
#include "far.h"
#include "log.h"
#include "net.h"

#define DRAIN_BLOCKS 500     /* after the far side closes, up to 10 s to send what it said last */
#define TAIL_BLOCKS  25      /* then 0.5 s for it to reach the other modem */
#define GREET_BLOCKS 25      /* menu: half a second after CONNECT before the banner */
#define QUIET_BLOCKS 50      /* menu: the second of quiet either side of an escape */

enum { B_ECHO, B_GATEWAY, B_CALLER, B_PPP, B_MENU };

/* the menu's states */
enum { M_WAIT, M_MENU, M_CONNECTING, M_PROXY, M_BYE };

typedef struct {
    sm2_end end;
    int kind;
    char tag[96];
    int *count;
    sm2_conn *conn;
    sm2_far fm;
    int far_on, paused, warned;
    int connected, refused, unreachable;  /* gateway: how the connect went, before it joined */
    int joined;
    int conn_gone, drain;
    sm2_ppp *ppp;
    int polls, tail, ppp_started;
    int hold, up_polls;      /* raw caller: keep what it sends until the call is up and connected */
    char cid_name[24];       /* caller: its network address, shown as the caller's name */
    /* menu */
    sm2_loop *loop;
    sm2_menu *menu;
    const sm2_menu_cfg *mcfg;
    const sm2_sec_cfg *sec;
    char term[32];
    int mstate, greet;
    int drop;                /* the host went: 1 hung up, 2 refused, 3 failed; back to the prompt */
    char dropwhy[160];
    long idle, quiet;        /* blocks at the prompt; blocks since the caller last sent */
    int esc_held;            /* a lone Ctrl+] waiting for its second of quiet */
} bridge;

static void menu_from_caller(bridge *b, const unsigned char *d, int n);
static void menu_connected(bridge *b);
static int  menu_tick(bridge *b);

static void bridge_free(bridge *b)
{
    if (b->conn) sm2_conn_close_after_flush(b->conn);
    if (b->far_on) sm2_far_done(&b->fm);
    sm2_ppp_free(b->ppp);
    sm2_menu_free(b->menu);
    if (b->count) (*b->count)--;
    free(b);
}

/* The bridge's own end of the call is over (it left). */
static void leave(bridge *b)
{
    if (b->end.call) sm2_call_leave(b->end.call, &b->end);
    bridge_free(b);
}

/* ---- the modem ---- */

static void far_data(void *ctx, const unsigned char *d, int n)
{
    bridge *b = (bridge *)ctx;
    if (b->kind == B_ECHO) { sm2_far_write(&b->fm, d, n); return; }
    if (b->kind == B_PPP) { sm2_ppp_input(b->ppp, d, n); return; }
    if (b->kind == B_MENU) { menu_from_caller(b, d, n); return; }
    if (!b->conn || b->conn_gone) return;
    if (sm2_conn_write(b->conn, d, n) < n && !b->warned) {
        LOGW(b->tag, "network is not keeping up; data lost");
        b->warned = 1;
    }
}

static void far_lost(void *ctx, const char *why)
{
    bridge *b = (bridge *)ctx;
    (void)why;
    b->conn_gone = 1;           /* nothing more will come; leave at the next block */
    b->drain = DRAIN_BLOCKS;
}

static void far_connected(void *ctx, long bps)
{
    bridge *b = (bridge *)ctx;
    (void)bps;
    if (b->ppp) sm2_ppp_start(b->ppp);
    if (b->kind == B_MENU && b->mstate == M_WAIT) b->greet = GREET_BLOCKS;
}

static void start_far(bridge *b, sm_role role)
{
    sm2_far_sink fs;
    sm2_call *c = b->end.call;
    sm2_end *other = !c ? NULL : sm2_call_caller(c) == &b->end ? sm2_call_answerer(c) : sm2_call_caller(c);
    fs.connected = b->kind == B_PPP || b->kind == B_MENU ? far_connected : NULL;
    fs.data = far_data;
    fs.lost = far_lost;
    fs.ctx = b;
    sm2_far_init(&b->fm, role, other && other->analog, b->tag, &fs);
    b->far_on = 1;
}

/* An answering bridge picks up: the call comes up, and its modem starts
 * (an answerer is not told answered(); it is the one answering). */
static void pick_up(bridge *b)
{
    sm2_call_answer(b->end.call);
    if (!sm2_call_is_data(b->end.call)) start_far(b, SM_ANSWER);
    else if (b->conn && !b->paused) {
        /* hold what the host says until the caller has heard CONNECT */
        b->paused = 1;
        sm2_conn_pause(b->conn, 1);
    }
}

/* ---- the connection ---- */

static void conn_connected(void *ctx)
{
    bridge *b = (bridge *)ctx;
    LOGI(b->tag, "%s accepted the connection", sm2_conn_peer(b->conn));
    if (b->kind == B_MENU) { menu_connected(b); return; }
    b->connected = 1;
    if (b->joined && b->end.call) pick_up(b);
}

static void conn_failed(void *ctx, int refused, const char *why)
{
    bridge *b = (bridge *)ctx;
    LOGI(b->tag, "%s", why);
    if (b->kind == B_MENU) {
        b->drop = refused ? 2 : 3;
        snprintf(b->dropwhy, sizeof b->dropwhy, "%s", why);
        return;
    }
    if (refused) b->refused = 1; else b->unreachable = 1;
    if (b->joined && b->end.call) sm2_call_refuse(b->end.call, refused ? SM2_END_BUSY : SM2_END_FAILED);
}

static void conn_data(void *ctx, const unsigned char *d, int n)
{
    bridge *b = (bridge *)ctx;
    sm2_call *c = b->end.call;
    int took;
    if (!c || sm2_call_state_of(c) != SM2_CALL_UP) return;   /* typing while it rings goes nowhere */
    if (sm2_call_is_data(c)) {
        took = sm2_call_send(c, &b->end, d, n);
        if (took < n && !b->warned) { LOGW(b->tag, "the far end is not keeping up; data lost"); b->warned = 1; }
        if (!b->paused && sm2_call_room(c, &b->end) < 4096) { b->paused = 1; sm2_conn_pause(b->conn, 1); }
        return;
    }
    if (!b->far_on) return;
    took = sm2_far_write(&b->fm, d, n);
    if (took < n) LOGW(b->tag, "modem queue full; data lost");
    if (!b->paused && sm2_far_room(&b->fm) < 4096) { b->paused = 1; sm2_conn_pause(b->conn, 1); }
}

static void conn_closed(void *ctx)
{
    bridge *b = (bridge *)ctx;
    LOGI(b->tag, "%s hung up", sm2_conn_peer(b->conn));
    if (b->kind == B_MENU) { b->drop = 1; return; }
    b->conn_gone = 1;
}

static void set_sink(bridge *b)
{
    sm2_conn_sink cs;
    cs.connected = conn_connected;
    cs.failed = conn_failed;
    cs.data = conn_data;
    cs.closed = conn_closed;
    cs.ctx = b;
    sm2_conn_set_sink(b->conn, &cs);
}

/* ---- the end ---- */

static void b_tx(sm2_end *e, float *out, int n)
{
    bridge *b = (bridge *)e;
    if (!b->far_on) { memset(out, 0, (size_t)n * sizeof *out); return; }
    sm2_far_audio_tx(&b->fm, out, n);
}

static void b_rx(sm2_end *e, const float *in, int n)
{
    bridge *b = (bridge *)e;
    if (!b->far_on) {                 /* a network caller who hung up while it rang */
        if (b->conn_gone) leave(b);
        return;
    }
    sm2_far_audio_rx(&b->fm, in, n);
    if (b->kind == B_MENU && menu_tick(b)) return;
    if (b->ppp) sm2_ppp_poll(b->ppp);
    if (b->conn && !b->conn_gone) sm2_conn_poll(b->conn);
    if (b->hold && b->fm.up) b->hold = 0;
    if (b->paused && !b->hold && b->conn && !b->conn_gone && sm2_far_room(&b->fm) > SM2_FAR_QCAP / 2) {
        b->paused = 0;
        sm2_conn_pause(b->conn, 0);
    }
    /* the far side is gone: let the modem finish sending, and the other
     * modem hear the last of it (half a second), then hang up */
    if (b->conn_gone) {
        if (!b->tail && (sm2_far_drained(&b->fm) || ++b->drain > DRAIN_BLOCKS)) b->tail = 1;
        if (b->tail && ++b->tail > TAIL_BLOCKS) leave(b);
    }
}

static int b_data(sm2_end *e, const unsigned char *d, int n)
{
    bridge *b = (bridge *)e;
    if (b->kind == B_ECHO) return e->call ? sm2_call_send(e->call, e, d, n) : n;
    if (b->kind == B_PPP) { sm2_ppp_input(b->ppp, d, n); return n; }
    if (b->kind == B_MENU) { menu_from_caller(b, d, n); return n; }
    if (!b->conn || b->conn_gone) return n;
    return sm2_conn_write(b->conn, d, n);
}

static int b_room(sm2_end *e)
{
    bridge *b = (bridge *)e;
    if (b->kind == B_ECHO) return e->call ? sm2_call_room(e->call, e) : 1 << 20;
    if (b->kind == B_PPP) return 1 << 20;
    if (b->kind == B_MENU && b->mstate != M_PROXY) return 1 << 20;
    return b->conn && !b->conn_gone ? sm2_conn_room(b->conn) : 1 << 20;
}

static void b_poll(sm2_end *e)
{
    bridge *b = (bridge *)e;
    /* the caller hears CONNECT at the end of the block the call came up in;
     * start talking the block after (what came sooner would be lost) */
    if (b->polls < 2) b->polls++;
    if (b->kind == B_MENU) {
        if (b->polls == 2 && b->mstate == M_WAIT && !b->greet) b->greet = 1;
        if (menu_tick(b)) return;
    }
    if (b->ppp) {
        if (b->polls == 2 && !b->ppp_started) { b->ppp_started = 1; sm2_ppp_start(b->ppp); }
        sm2_ppp_poll(b->ppp);
    }
    if (b->conn && !b->conn_gone) sm2_conn_poll(b->conn);
    if (b->hold && e->call && sm2_call_state_of(e->call) == SM2_CALL_UP && ++b->up_polls >= 2) b->hold = 0;
    if (b->paused && !b->hold && b->conn && e->call && b->polls >= 2 && sm2_call_room(e->call, e) > 8192) {
        b->paused = 0;
        sm2_conn_pause(b->conn, 0);
    }
    if (b->conn_gone) leave(b);
}

static void b_answered(sm2_end *e)
{
    bridge *b = (bridge *)e;          /* a network caller's call was answered */
    if (!sm2_call_is_data(e->call)) start_far(b, SM_ORIGINATE);
}

static void b_ended(sm2_end *e, sm2_end_why why)
{
    bridge *b = (bridge *)e;
    e->call = NULL;
    if (b->kind == B_CALLER && b->conn && !b->conn_gone) {
        if (why == SM2_END_BUSY) sm2_conn_send_text(b->conn, "BUSY\r\n");
        else if (why == SM2_END_NOANSWER) sm2_conn_send_text(b->conn, "NO ANSWER\r\n");
        else if (why == SM2_END_FAILED) sm2_conn_send_text(b->conn, "NO CARRIER\r\n");
    }
    bridge_free(b);
}

static long b_rate(sm2_end *e, const char **mod)
{
    bridge *b = (bridge *)e;
    if (e->call && sm2_call_is_data(e->call)) {
        *mod = "data";
        return 0;
    }
    if (!b->far_on || !b->fm.m || !sm_modem_connected(b->fm.m)) return 0;
    *mod = sm_protocol_name(sm_modem_protocol(b->fm.m));
    return (long)sm_modem_bps(b->fm.m);
}

static const sm2_end_ops OPS = { b_tx, b_rx, b_data, b_room, b_poll, NULL, b_answered, b_ended, b_rate };

static bridge *alloc(int kind, const char *tag, int *count)
{
    bridge *b = (bridge *)calloc(1, sizeof *b);
    if (!b) abort();
    b->kind = kind;
    b->end.ops = &OPS;
    b->end.name = b->tag;
    snprintf(b->tag, sizeof b->tag, "%s", tag);
    b->count = count;
    if (count) (*count)++;
    return b;
}

sm2_end *sm2_bridge_echo(int *count)
{
    bridge *b = alloc(B_ECHO, "echo", count);
    return &b->end;
}

/* ---- PPP and SLIP ---- */

static int ppp_write(void *ctx, const unsigned char *d, int n)
{
    bridge *b = (bridge *)ctx;
    sm2_call *c = b->end.call;
    if (!c || b->conn_gone) return n;
    if (sm2_call_is_data(c)) return sm2_call_send(c, &b->end, d, n);
    return b->far_on ? sm2_far_write(&b->fm, d, n) : n;
}

static int ppp_room(void *ctx)
{
    bridge *b = (bridge *)ctx;
    sm2_call *c = b->end.call;
    if (!c) return 1 << 20;
    if (sm2_call_is_data(c)) return sm2_call_room(c, &b->end);
    return b->far_on ? sm2_far_room(&b->fm) : 0;
}

static int ppp_queued(void *ctx)
{
    bridge *b = (bridge *)ctx;
    sm2_call *c = b->end.call;
    if (!c || sm2_call_is_data(c) || !b->far_on) return 0;
    return SM2_FAR_QCAP - sm2_far_room(&b->fm);
}

static void ppp_hangup(void *ctx, const char *why)
{
    bridge *b = (bridge *)ctx;
    (void)why;
    b->conn_gone = 1;          /* hang up once the last bytes have gone */
}

sm2_end *sm2_bridge_ppp(sm2_loop *loop, int slip, const sm2_ppp_cfg *cfg, int *count)
{
    bridge *b = alloc(B_PPP, slip ? "slip" : "ppp", count);
    sm2_ppp_link l;
    l.write = ppp_write;
    l.room = ppp_room;
    l.queued = ppp_queued;
    l.hangup = ppp_hangup;
    l.ctx = b;
    b->ppp = sm2_ppp_new(loop, slip, cfg, &l, b->tag);
    return &b->end;
}

/* ---- the menu ---- */

/* Send the menu's text to the caller, as much as there is room for. */
static void menu_flush(bridge *b)
{
    unsigned char buf[1024];
    sm2_call *c = b->end.call;
    int room, n;
    if (!c || sm2_call_state_of(c) != SM2_CALL_UP) return;
    while (sm2_menu_pending(b->menu)) {
        if (sm2_call_is_data(c)) room = sm2_call_room(c, &b->end);
        else if (b->far_on) room = sm2_far_room(&b->fm);
        else return;
        if (room <= 0) return;
        n = sm2_menu_output(b->menu, buf, room < (int)sizeof buf ? room : (int)sizeof buf);
        if (sm2_call_is_data(c)) sm2_call_send(c, &b->end, buf, n);
        else sm2_far_write(&b->fm, buf, n);
    }
}

/* Back at the prompt, the connection (if any) closed. */
static void menu_back(bridge *b, const char *why)
{
    if (b->conn) { sm2_conn_free(b->conn); b->conn = NULL; }
    b->paused = 0;
    b->esc_held = 0;
    b->drop = 0;
    b->mstate = M_MENU;
    b->idle = 0;
    if (why) { sm2_menu_say(b->menu, ""); sm2_menu_say(b->menu, why); }
    sm2_menu_prompt(b->menu);
}

static void menu_connect(bridge *b)
{
    const sm2_target *t = sm2_menu_target(b->menu);
    sm2_conn_secure sec;
    sm2_addr a;
    char err[300], line[400], ip[32];
    const char *host = t->host;
    int telnet = t->kind == SM2_T_TELNET || t->kind == SM2_T_TELNETS;

    if (sm2_menu_name_blocked(b->mcfg, t->host)) {
        LOGI(b->tag, "%s is blocked", t->host);
        snprintf(line, sizeof line, "%s is not allowed from here.", t->host);
        sm2_menu_say(b->menu, line);
        sm2_menu_prompt(b->menu);
        return;
    }
    if (sm2_resolve4(t->host, t->port, &a, err, sizeof err)) {
        LOGI(b->tag, "%s", err);
        snprintf(line, sizeof line, "Cannot find %s.", t->host);
        sm2_menu_say(b->menu, line);
        sm2_menu_prompt(b->menu);
        return;
    }
    if (!sm2_menu_allowed(b->mcfg, t->host, a.ip)) {
        LOGI(b->tag, "%s is not allowed", t->host);
        snprintf(line, sizeof line, "%s is not allowed from here.", t->host);
        sm2_menu_say(b->menu, line);
        sm2_menu_prompt(b->menu);
        return;
    }
    /* plain connections go to the address that was checked; TLS and SSH
     * need the name, to check the host is the one asked for */
    sm2_ip_text(a.ip, ip, sizeof ip);
    if (t->kind == SM2_T_TELNET || t->kind == SM2_T_TCP) host = ip;

    memset(&sec, 0, sizeof sec);
    sec.kind = t->kind == SM2_T_SSH ? SM2_SEC_SSH
             : t->kind == SM2_T_TELNETS || t->kind == SM2_T_TLS ? SM2_SEC_TLS : SM2_SEC_NONE;
    sec.cfg = b->sec;
    sec.user = t->user;
    sec.password = t->password;
    sec.term = b->term[0] ? b->term : NULL;
    snprintf(line, sizeof line, "Connecting to %s:%d ...", t->host, t->port);
    sm2_menu_say(b->menu, line);
    LOGI(b->tag, "the caller asks for %s:%d", t->host, t->port);
    b->conn = sm2_conn_connect_secure(b->loop, host, t->port, telnet ? SM2_CONN_TELNET_CLIENT : SM2_CONN_RAW,
                                      &sec, NULL, err, sizeof err);
    if (!b->conn) {
        LOGI(b->tag, "%s", err);
        menu_back(b, "Could not connect.");
        return;
    }
    if (b->term[0]) sm2_conn_set_term(b->conn, b->term);
    set_sink(b);
    b->mstate = M_CONNECTING;
}

static void menu_connected(bridge *b)
{
    char line[200];
    b->mstate = M_PROXY;
    b->quiet = 0;
    snprintf(line, sizeof line, b->mcfg->escape ? "Connected.  Ctrl+] on its own returns to the gateway."
                                                : "Connected.");
    sm2_menu_say(b->menu, line);
    sm2_menu_say(b->menu, "");
    menu_flush(b);           /* ahead of what the host says first */
}

/* Bytes from the caller's modem. */
static void menu_from_caller(bridge *b, const unsigned char *d, int n)
{
    long quiet = b->quiet;
    b->quiet = 0;
    b->idle = 0;
    if (b->mstate == M_MENU) {
        while (n > 0) {
            int used = 0, r = sm2_menu_input(b->menu, d, n, &used);
            d += used;
            n -= used;
            if (r == SM2_MENU_QUIT) { b->mstate = M_BYE; return; }
            if (r == SM2_MENU_CONNECT) { menu_connect(b); return; }   /* what was typed after it is dropped */
        }
        return;
    }
    if (b->mstate != M_PROXY || !b->conn) return;   /* typing while it connects goes nowhere */
    if (b->esc_held) {                              /* more came: the Ctrl+] was the caller's */
        static const unsigned char gs = 0x1D;
        b->esc_held = 0;
        sm2_conn_write(b->conn, &gs, 1);
    }
    if (b->mcfg->escape && n == 1 && d[0] == 0x1D && quiet >= QUIET_BLOCKS) { b->esc_held = 1; return; }
    if (sm2_conn_write(b->conn, d, n) < n && !b->warned) {
        LOGW(b->tag, "network is not keeping up; data lost");
        b->warned = 1;
    }
}

/* Each block.  1 when the bridge has gone. */
static int menu_tick(bridge *b)
{
    sm2_call *c = b->end.call;
    if (!c) return 0;
    b->quiet++;
    if (b->greet && !--b->greet && b->mstate == M_WAIT) {
        const char *mod = "";
        long bps = b->end.ops->rate(&b->end, &mod);
        sm2_menu_start(b->menu, sm2_call_is_data(c) ? "direct" : mod, bps);
        b->mstate = M_MENU;
    }
    if (b->drop && (b->mstate == M_CONNECTING || b->mstate == M_PROXY)) {
        if (b->drop == 1) menu_back(b, "The host hung up.");
        else if (b->drop == 2) menu_back(b, "The host refused the connection.");
        else menu_back(b, "Could not connect.");
    }
    if (b->esc_held && b->quiet >= QUIET_BLOCKS) {
        LOGI(b->tag, "the caller came back to the menu");
        menu_back(b, "Back at the gateway.");
    }
    if (b->mstate == M_MENU && b->mcfg->idle && ++b->idle >= (long)b->mcfg->idle * 50) {
        LOGI(b->tag, "idle at the menu; hanging up");
        sm2_menu_say(b->menu, "");
        sm2_menu_say(b->menu, "Nothing typed for a while.  Goodbye.");
        b->mstate = M_BYE;
    }
    menu_flush(b);
    if (b->mstate == M_BYE && !sm2_menu_pending(b->menu)) {
        if (sm2_call_is_data(c)) { leave(b); return 1; }
        if (!b->tail && (sm2_far_drained(&b->fm) || ++b->drain > DRAIN_BLOCKS)) b->tail = 1;
        if (b->tail && ++b->tail > TAIL_BLOCKS) { leave(b); return 1; }
    }
    return 0;
}

sm2_end *sm2_bridge_menu(sm2_loop *loop, const sm2_menu_cfg *mc, const sm2_sec_cfg *sec, const char *term,
                         int *count)
{
    bridge *b = alloc(B_MENU, "menu", count);
    b->loop = loop;
    b->mcfg = mc;
    b->sec = sec;
    b->menu = sm2_menu_new(mc);
    snprintf(b->term, sizeof b->term, "%s", term ? term : "");
    return &b->end;
}

sm2_end *sm2_bridge_gateway(sm2_loop *loop, const char *host, int port, int telnet,
                            const sm2_conn_secure *sec, const char *term, int *count,
                            char *err, int errlen)
{
    char tag[96];
    bridge *b;
    sm2_conn_sink cs;
    snprintf(tag, sizeof tag, "gateway %s:%d", host, port);
    b = alloc(B_GATEWAY, tag, count);
    memset(&cs, 0, sizeof cs);
    b->conn = sm2_conn_connect_secure(loop, host, port, telnet ? SM2_CONN_TELNET_CLIENT : SM2_CONN_RAW,
                                      sec, &cs, err, errlen);
    if (!b->conn) { bridge_free(b); return NULL; }
    if (term) sm2_conn_set_term(b->conn, term);
    set_sink(b);
    return &b->end;
}

void sm2_bridge_joined(sm2_end *e)
{
    bridge *b = (bridge *)e;
    b->joined = 1;
    if (b->kind == B_ECHO || b->kind == B_PPP || b->kind == B_MENU) { pick_up(b); return; }
    if (b->kind != B_GATEWAY) return;
    if (b->connected) pick_up(b);
    else if (b->refused || b->unreachable) sm2_call_refuse(e->call, b->refused ? SM2_END_BUSY : SM2_END_FAILED);
}

sm2_end *sm2_bridge_caller(sm2_loop *loop, sm2_conn *conn, int bypass, int hold, int *count)
{
    char tag[96];
    bridge *b;
    (void)loop;
    snprintf(tag, sizeof tag, "caller %s", sm2_conn_peer(conn));
    b = alloc(B_CALLER, tag, count);
    b->conn = conn;
    b->end.bypass = bypass;
    {
        /* caller ID: no number, and the address (without its port) as the name */
        char a[64], *colon;
        snprintf(a, sizeof a, "%s", sm2_conn_peer(conn));
        colon = strrchr(a, ':');
        if (colon && a[0] != '[') *colon = 0;
        if (strlen(a) <= 15) snprintf(b->cid_name, sizeof b->cid_name, "%.23s", a);
        b->end.cid_name = b->cid_name;
    }
    set_sink(b);
    if (hold) {
        b->hold = 1;
        b->paused = 1;
        sm2_conn_pause(conn, 1);
    }
    return &b->end;
}

void sm2_bridge_caller_failed(sm2_end *e, const char *why)
{
    bridge *b = (bridge *)e;
    LOGI(b->tag, "%s", why);
    if (b->conn) sm2_conn_send_text(b->conn, "NO CARRIER\r\n");
    bridge_free(b);
}
