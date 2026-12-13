/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A modem port (see port.h).
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "callerid.h"
#include "exchange.h"
#include "log.h"
#include "port.h"
#include "speaker.h"
#include "tones.h"

#define DIAL_TONE_MS 800      /* dial tone heard before the first digit */
#define BUSY_BLOCKS  100      /* the busy tone after BUSY: 2 s */

struct sm2_port {
    sm2_end end;             /* the port's side of a call, either side */
    char name[64];
    sm2_loop *loop;
    sm2_exchange *x;
    sm_hayes *h;
    sm2_dte_out dte;
    int ticker;
    char init[256];
    char profile[512];       /* where AT&W keeps the stored profiles; "" none */
    char detail[160];        /* for the dashboard: its DTE, and bypass */
    /* settings */
    int bypass;
    long speed;
    char term[32];
    int has_listener;
    int data_up_pending;     /* an answered data call: CONNECT on the next tick */
    int quit_when_idle;
    /* listening and dialling */
    sm2_speaker *spk;        /* NULL: no speaker, or [speaker] calls = all */
    sm2_speaker_tap *stap;   /* the speaker on this port's call */
    int carrier;             /* the call's modems have connected (for ATM1) */
    int dialing;             /* playing the dial tone and DTMF before the call */
    sm2_dialer dialer;
    char number[128];
    /* caller ID: who this port is when it calls, and what it shows when rung */
    char cid_number[24], cid_name[24];
    int rings_heard;
    long long cid_at;        /* when to show the caller's ID; 0 none */
    sm2_tone local;          /* the busy tone, played off the line */
    int local_blocks;
    float local_gain;
};

/* ---- stored profiles, kept in a file ---- */

static void load_profiles(sm2_port *p)
{
    FILE *f;
    char line[SM_HAYES_PROFILE_MAX + 8];
    if (!p->profile[0]) return;
    f = fopen(p->profile, "r");
    if (!f) return;                    /* nothing saved yet: factory settings */
    while (fgets(line, sizeof line, f)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if ((line[0] == 'P' || line[0] == 'p') && (line[1] == '0' || line[1] == '1') && line[2] == '=') {
            if (sm_hayes_profile_set(p->h, line[1] - '0', line + 3))
                LOGW(p->name, "%s: profile %c is not valid; factory settings instead", p->profile, line[1]);
        } else if ((line[0] == 'Y' || line[0] == 'y') && line[1] == '=') {
            sm_hayes_set_power_on(p->h, line[2] == '1');
        }
    }
    fclose(f);
    sm_hayes_reset(p->h);
    LOGD(p->name, "profiles from %s", p->profile);
}

static void on_profile_saved(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    char t0[SM_HAYES_PROFILE_MAX], t1[SM_HAYES_PROFILE_MAX];
    FILE *f;
    if (!p->profile[0]) return;
    sm_hayes_profile_get(p->h, 0, t0, sizeof t0);
    sm_hayes_profile_get(p->h, 1, t1, sizeof t1);
    f = fopen(p->profile, "w");
    if (!f) { LOGW(p->name, "cannot write %s", p->profile); return; }
    fprintf(f, "# synthmodem2 stored profiles for port %s (AT&W0, AT&W1, AT&Y)\nY=%d\nP0=%s\nP1=%s\n",
            p->name, sm_hayes_power_on(p->h), t0, t1);
    fclose(f);
}

/* ---- the speaker, under ATM and ATL ---- */

/* The gain for the line now: M0 never, M1 until carrier, M2 always, M3
 * after dialling until carrier; L0 to L3 from quiet to loud. */
static float gain_now(const sm2_port *p)
{
    static const float LEVEL[4] = { 0.15f, 0.3f, 0.6f, 1.0f };
    int mode = 1, level = 2;
    if (!p->spk || !sm_hayes_offhook(p->h)) return 0;
    sm_hayes_speaker(p->h, &mode, &level);
    if (level < 0) level = 0;
    if (level > 3) level = 3;
    if (mode == 0) return 0;
    if (p->carrier ? mode != 2 : (mode == 3 && p->dialing)) return 0;
    return LEVEL[level] * sm2_speaker_volume(p->spk);
}

static float gate(void *ctx) { return gain_now((const sm2_port *)ctx); }

static void listen_to(sm2_port *p, sm2_call *c)
{
    if (p->spk && !p->bypass && !p->stap) p->stap = sm2_speaker_attach(p->spk, c, gate, p);
}

static void stop_listening(sm2_port *p)
{
    sm2_speaker_detach(p->stap);         /* the tap itself goes with the call */
    p->stap = NULL;
}

/* ---- the port as an end of a call ---- */

static int calling(const sm2_port *p) { return p->end.call && sm2_call_caller(p->end.call) == &p->end; }

static void e_tx(sm2_end *e, float *out, int n) { sm_hayes_tx(((sm2_port *)e)->h, out, n); }
static void e_rx(sm2_end *e, const float *in, int n) { sm_hayes_rx(((sm2_port *)e)->h, in, n); }

static int e_data(sm2_end *e, const unsigned char *d, int n)
{
    sm_hayes_from_line(((sm2_port *)e)->h, d, (sm_i32)n);
    return n;
}

static int e_room(sm2_end *e)
{
    sm2_port *p = (sm2_port *)e;
    return p->dte.room ? p->dte.room(p->dte.ctx) : 1 << 20;
}

/* Caller ID comes between the first and second ring, as on a phone line:
 * the first ring burst lasts 2 s and the message follows half a second on. */
#define CID_MS 2500

static void e_ring(sm2_end *e)
{
    sm2_port *p = (sm2_port *)e;
    if (++p->rings_heard == 1) p->cid_at = sm2_loop_now(p->loop) + CID_MS;
    sm_hayes_ring(p->h);     /* S0 may answer here */
}

static void show_caller_id(sm2_port *p)
{
    sm2_call *c = p->end.call;
    time_t t = time(NULL);
    struct tm *tm = localtime(&t);
    p->cid_at = 0;
    if (!c || sm2_call_state_of(c) != SM2_CALL_RINGING || !tm) return;
    sm_hayes_caller_id(p->h, sm2_call_cid_number(c), sm2_call_cid_name(c),
                       tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min);
}

static void e_answered(sm2_end *e)
{
    sm2_port *p = (sm2_port *)e;
    if (sm2_call_is_data(e->call)) sm_hayes_data_up(p->h, p->speed);
    else sm_hayes_line_up(p->h);
}

static void e_ended(sm2_end *e, sm2_end_why why)
{
    sm2_port *p = (sm2_port *)e;
    p->data_up_pending = 0;
    p->cid_at = 0;
    stop_listening(p);
    if (why == SM2_END_BUSY && !p->bypass && sm2_exchange_tones(p->x)) {
        p->local_gain = gain_now(p);     /* as the line was heard: before BUSY puts it on hook */
        if (p->local_gain > 0) { sm2_tone_start(&p->local, SM2_TONE_BUSY); p->local_blocks = BUSY_BLOCKS; }
    }
    p->carrier = 0;
    if (why == SM2_END_BUSY) sm_hayes_line_busy(p->h);
    else sm_hayes_line_dropped(p->h);     /* also: a caller who gave up ringing */
}

static long e_rate(sm2_end *e, const char **mod)
{
    sm2_port *p = (sm2_port *)e;
    sm_modem *m;
    if (e->call && sm2_call_is_data(e->call)) {
        *mod = "data";
        return sm2_call_state_of(e->call) == SM2_CALL_UP ? p->speed : 0;
    }
    m = sm_hayes_modem(p->h);
    if (!m || !sm_modem_connected(m)) return 0;
    *mod = sm_protocol_name(sm_modem_protocol(m));
    return (long)sm_modem_bps(m);
}

static const sm2_end_ops END_OPS = { e_tx, e_rx, e_data, e_room, NULL, e_ring, e_answered, e_ended, e_rate };

/* For the dashboard: what the port is doing. */
static const char *port_state(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    sm2_call *c = p->end.call;
    if (c && sm2_call_state_of(c) == SM2_CALL_RINGING)
        return sm2_call_caller(c) == &p->end ? "dialling" : "ringing";
    if (c) return sm_hayes_online(p->h) ? "online" : "in call (command mode)";
    if (p->dialing) return "dialling";
    if (sm_hayes_offhook(p->h)) return "off hook";
    return "idle";
}

static int offer(void *ctx, sm2_call *c, sm2_end **end)
{
    sm2_port *p = (sm2_port *)ctx;
    if (p->end.call || sm_hayes_offhook(p->h)) return SM2_END_BUSY;
    *end = &p->end;
    p->carrier = 0;
    p->rings_heard = 0;
    p->cid_at = 0;
    listen_to(p, c);
    return 0;
}

/* ---- the sm_hayes_io callbacks ---- */

static int place_call(sm2_port *p, const char *number)
{
    char err[200];
    sm2_call *c = sm2_exchange_dial(p->x, &p->end, number, err, sizeof err);
    if (!c) { LOGI(p->name, "dial %s: %s", number, err); return -1; }
    listen_to(p, c);
    return 0;
}

static int on_dial(void *ctx, const char *number)
{
    sm2_port *p = (sm2_port *)ctx;
    char err[200];
    p->carrier = 0;
    p->local_blocks = 0;
    if (sm2_exchange_check(p->x, number, err, sizeof err)) {
        LOGI(p->name, "dial %s: %s", number, err);
        return SM_LINE_FAIL;
    }
    /* A phone number is dialled as a phone line hears it, dial tone and
     * DTMF, and the call is placed when the last digit has gone. */
    if (sm2_exchange_tones(p->x) && !p->bypass && sm2_is_phone_number(number)) {
        int s11 = sm_hayes_sreg(p->h, 11), s8 = sm_hayes_sreg(p->h, 8);
        snprintf(p->number, sizeof p->number, "%s", number);
        sm2_dialer_start(&p->dialer, number, DIAL_TONE_MS, s11 > 0 ? s11 : 95, s8 >= 0 ? s8 * 1000 : 2000);
        p->dialing = 1;
        return SM_LINE_RINGING;
    }
    return place_call(p, number) ? SM_LINE_FAIL : SM_LINE_RINGING;
}

static int on_answer(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    sm2_call *c = p->end.call;
    if (!c || sm2_call_state_of(c) != SM2_CALL_RINGING || calling(p)) return 0;   /* nobody is calling */
    sm2_call_answer(c);
    if (sm2_call_is_data(c)) { p->data_up_pending = 1; return SM_LINE_DATA; }
    return 1;
}

static void on_hangup(void *ctx)
{
    sm2_port *p = (sm2_port *)ctx;
    LOGD(p->name, "on hook");
    stop_listening(p);
    if (p->end.call) sm2_call_leave(p->end.call, &p->end);
    p->data_up_pending = 0;
    p->dialing = 0;
    p->carrier = 0;
}

static void to_dte(void *ctx, const sm_u8 *data, sm_i32 n)
{
    sm2_port *p = (sm2_port *)ctx;
    if (p->dte.write) p->dte.write(p->dte.ctx, data, (int)n);
}

static sm_i32 to_line(void *ctx, const sm_u8 *data, sm_i32 n)
{
    sm2_port *p = (sm2_port *)ctx;
    return p->end.call ? (sm_i32)sm2_call_send(p->end.call, &p->end, data, (int)n) : n;
}

static void on_event(void *ctx, const sm_modem_event *e)
{
    sm2_port *p = (sm2_port *)ctx;
    if (e->type == SM_EVT_CONNECTED) p->carrier = 1;
    if (e->type == SM_EVT_CONNECTED)
        LOGI(p->name, "connected: %ld %s %s%s%s", (long)e->info->bps, sm_protocol_name(e->info->protocol),
             e->info->error_control, e->info->compression ? "/" : "",
             e->info->compression ? e->info->compression : "");
    else if (e->type == SM_EVT_FAILED || e->type == SM_EVT_CARRIER_LOST)
        LOGI(p->name, "call ended: %s", e->reason ? e->reason : "");
}

/* ---- the 20 ms clock ---- */

static void tick(void *ctx, long long now)
{
    sm2_port *p = (sm2_port *)ctx;
    sm2_call *c = p->end.call;
    float out[SM_BLOCK], in[SM_BLOCK];

    if (p->cid_at && now >= p->cid_at) show_caller_id(p);

    if (p->local_blocks > 0) {
        memset(out, 0, sizeof out);
        sm2_tone_add(&p->local, out, SM_BLOCK);
        sm2_speaker_local(p->spk, out, SM_BLOCK, p->local_gain);
        p->local_blocks--;
    }
    if (p->data_up_pending) { p->data_up_pending = 0; sm_hayes_data_up(p->h, p->speed); }
    /* the exchange runs the audio of a call this port dialled or answered */
    if (c && !sm2_call_is_data(c) && (calling(p) || sm2_call_state_of(c) == SM2_CALL_UP)) return;

    if (!sm_hayes_offhook(p->h) || (c && sm2_call_is_data(c))) {
        sm_hayes_tick(p->h, 20);
        if (p->quit_when_idle && !sm_hayes_offhook(p->h) && !p->end.call) sm2_loop_stop(p->loop);
        return;
    }
    /* off hook with no line: dialling, or a modem waiting */
    sm_hayes_tx(p->h, out, SM_BLOCK);
    memset(in, 0, sizeof in);
    sm_hayes_rx(p->h, in, SM_BLOCK);
    if (p->dialing && sm_hayes_offhook(p->h)) {
        float g = gain_now(p);
        int more = sm2_dialer_run(&p->dialer, in, SM_BLOCK);
        if (g > 0) sm2_speaker_local(p->spk, in, SM_BLOCK, g);
        if (!more) {
            p->dialing = 0;
            if (place_call(p, p->number)) sm_hayes_line_dropped(p->h);
        }
    }
}

/* ---- public ---- */

static int yes(const char *v) { return sm2_strcaseeq(v, "yes") || sm2_strcaseeq(v, "on") || sm2_strcaseeq(v, "true") || !strcmp(v, "1"); }
static int no(const char *v) { return sm2_strcaseeq(v, "no") || sm2_strcaseeq(v, "off") || sm2_strcaseeq(v, "false") || !strcmp(v, "0"); }

sm2_port *sm2_port_new(sm2_exchange *x, const char *name, const sm2_cfg *cfg,
                       const char *section, char *err, int errlen)
{
    static const sm_hayes_io IO = { on_dial, on_answer, on_hangup, to_dte, on_event, to_line, on_profile_saved };
    sm2_port *p = (sm2_port *)calloc(1, sizeof *p);
    sm2_answerer a;
    const char *v;
    int bad = 0, rings = 10;
    if (!p) abort();
    snprintf(p->name, sizeof p->name, "%s", name);
    p->x = x;
    p->loop = sm2_exchange_loop(x);
    p->speed = 38400;
    snprintf(p->term, sizeof p->term, "ANSI");

    if (cfg && section) {
        v = sm2_cfg_get(cfg, section, "init", "");
        snprintf(p->init, sizeof p->init, "%s", v);
        snprintf(p->profile, sizeof p->profile, "%s", sm2_cfg_get(cfg, section, "profile", ""));
        v = sm2_cfg_get(cfg, section, "bypass", "no");
        if (yes(v)) p->bypass = 1;
        else if (!no(v)) { snprintf(err, (size_t)errlen, "[%s] bypass: use yes or no", section); goto fail; }
        p->speed = sm2_cfg_get_int(cfg, section, "speed", 38400, &bad);
        if (bad || p->speed < 0) { snprintf(err, (size_t)errlen, "[%s] speed: not a rate", section); goto fail; }
        rings = (int)sm2_cfg_get_int(cfg, section, "rings", 10, &bad);
        if (bad || rings < 1) { snprintf(err, (size_t)errlen, "[%s] rings: a number from 1", section); goto fail; }
        snprintf(p->term, sizeof p->term, "%s", sm2_cfg_get(cfg, section, "term", "ANSI"));
        v = sm2_cfg_get(cfg, section, "caller_number", "");
        if (sm2_cid_number_ok(v) < 0) {
            snprintf(err, (size_t)errlen, "[%s] caller_number: digits (with + * #), or P to withhold it", section);
            goto fail;
        }
        if (!strcmp(v, "P")) strcpy(p->cid_number, "P");
        else sm2_cid_number_from(p->cid_number, sizeof p->cid_number, v);
        v = sm2_cfg_get(cfg, section, "caller_name", "");
        if (sm2_cid_name_ok(v) < 0) {
            snprintf(err, (size_t)errlen, "[%s] caller_name: up to 15 plain characters", section);
            goto fail;
        }
        snprintf(p->cid_name, sizeof p->cid_name, "%s", v);
    }
    if (cfg && section)
        snprintf(p->detail, sizeof p->detail, "%s%s", sm2_cfg_get(cfg, section, "dte", ""),
                 p->bypass ? (sm2_cfg_get(cfg, section, "dte", "")[0] ? ", bypass" : "bypass") : "");
    p->end.ops = &END_OPS;
    p->end.name = p->name;
    p->end.bypass = p->bypass;
    p->end.max_rings = rings;
    p->end.term = p->term;
    p->end.cid_number = p->cid_number;
    p->end.cid_name = p->cid_name;
    memset(&a, 0, sizeof a);
    a.offer = offer;
    a.ctx = p;
    a.state = port_state;
    a.detail = p->detail;
    if (sm2_exchange_add_port(x, p->name, &a)) {
        snprintf(err, (size_t)errlen, "there are two ports named %s", p->name);
        goto fail;
    }
    if (cfg && section) {
        v = sm2_cfg_get(cfg, section, "listen", "");
        if (v[0]) {
            const char *mode = sm2_cfg_get(cfg, section, "listen_mode", "telnet");
            char target[96], why[300];
            int raw = sm2_strcaseeq(mode, "raw");
            if (!raw && !sm2_strcaseeq(mode, "telnet")) {
                snprintf(err, (size_t)errlen, "[%s] listen_mode: use telnet or raw", section);
                goto fail_reg;
            }
            snprintf(target, sizeof target, "port:%s", p->name);
            if (sm2_exchange_listen(x, p->name, v, target, raw, 0, 4, why, sizeof why)) {
                snprintf(err, (size_t)errlen, "[%s] listen = %s", section, why);
                goto fail_reg;
            }
            p->has_listener = 1;
        }
    }
    {
        sm2_speaker *spk = sm2_exchange_speaker(x);
        if (sm2_speaker_for_ports(spk)) p->spk = spk;
    }
    p->h = sm_hayes_new(&IO, p);
    load_profiles(p);
    p->ticker = sm2_loop_add_ticker(p->loop, 20, tick, p);
    return p;
fail_reg:
    sm2_exchange_remove_port(x, p->name);
fail:
    free(p);
    return NULL;
}

void sm2_port_free(sm2_port *p)
{
    if (!p) return;
    sm2_loop_remove_ticker(p->loop, p->ticker);
    if (p->has_listener) sm2_exchange_unlisten(p->x, p->name);
    sm2_exchange_remove_port(p->x, p->name);
    stop_listening(p);
    if (p->end.call) sm2_call_leave(p->end.call, &p->end);
    sm_hayes_free(p->h);
    free(p);
}

const char *sm2_port_name(const sm2_port *p) { return p->name; }

void sm2_port_set_dte(sm2_port *p, const sm2_dte_out *out) { p->dte = *out; }

void sm2_port_init(sm2_port *p)
{
    if (p->init[0]) {
        char cmd[264];
        int n = snprintf(cmd, sizeof cmd, "%s%s\r",
                         (p->init[0] == 'A' || p->init[0] == 'a') && (p->init[1] == 'T' || p->init[1] == 't') ? "" : "AT",
                         p->init);
        LOGD(p->name, "init: %s", p->init);
        sm_hayes_from_dte(p->h, (const sm_u8 *)cmd, (sm_i32)n);
    }
}

void sm2_port_from_dte(sm2_port *p, const unsigned char *data, int n)
{
    sm_hayes_from_dte(p->h, data, (sm_i32)n);
}

void sm2_port_dtr(sm2_port *p, int on) { sm_hayes_dtr(p->h, on); }
int  sm2_port_dcd(const sm2_port *p) { return sm_hayes_dcd(p->h); }
int  sm2_port_ri(const sm2_port *p) { return sm_hayes_ri(p->h); }
int  sm2_port_dte_room(const sm2_port *p) { return (int)sm_hayes_dte_room(p->h); }
int  sm2_port_flow(const sm2_port *p) { return sm_hayes_flow(p->h); }
void sm2_port_set_dte_rate(sm2_port *p, long bps) { sm_hayes_set_dte_rate(p->h, (sm_i32)bps); }
int  sm2_port_offhook(const sm2_port *p) { return sm_hayes_offhook(p->h); }
int  sm2_port_online(const sm2_port *p) { return sm_hayes_online(p->h); }
int  sm2_port_listen_port(const sm2_port *p) { return p->has_listener ? sm2_exchange_listen_port(p->x, p->name) : -1; }
void sm2_port_quit_when_idle(sm2_port *p) { p->quit_when_idle = 1; }
