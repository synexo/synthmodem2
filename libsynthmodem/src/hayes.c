/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * Hayes AT command layer over sm_modem.  The +MS, +ES, +DS, +DS44, +ER and +DR
 * readings follow SynthLink's typed AT line (public/main.js); the basic
 * command set, S registers and result codes are the Hayes / V.250 ones.
 *
 * Caller ID (+VCID, and #CID as many modems spell it) is shown between the
 * first and second ring, in the Rockwell text form or as the Bell 202 MDMF
 * message in hex; the application hands over what the line said.
 *
 * A call can also be a data call: the line is already a byte stream (a telnet
 * or TCP connection), so no modem runs and payload goes straight between the
 * DTE and the application (sm_hayes_data_up, to_line, sm_hayes_from_line).
 */
#include "smcore.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

#define LINE_MAX_  256
#define QCAP       4096          /* DTE-to-line queue; small enough for DOS */
#define NSREG      32

enum { HS_IDLE, HS_DIALING, HS_TRAINING, HS_ONLINE, HS_ONLINE_CMD };
enum { R_OK = 0, R_CONNECT = 1, R_RING = 2, R_NOCARRIER = 3, R_ERROR = 4,
       R_NODIALTONE = 6, R_BUSY = 7, R_NOANSWER = 8 };
static const char *const RTEXT[] = { "OK", "CONNECT", "RING", "NO CARRIER", "ERROR", "", "NO DIALTONE", "BUSY", "NO ANSWER" };

/* what AT commands set; AT&F restores it from the base configuration */
typedef struct {
    int echo, verbose, quiet, xlevel, dcd_mode, dtr_mode;
    int speaker, volume;          /* M and L: the application plays the call audio */
    int flow;                     /* &K: 0 none, 3 RTS/CTS, 4 XON/XOFF; the application applies it */
    int wmode;                    /* W: what a connection reports (0 DTE rate, 1 carrier and protocol, 2 line rate) */
    int s[NSREG];
    sm_protocol carrier; int automode; sm_i32 min_bps, max_bps;
    int es_orig, es_ofb, es_afb;
    int ds_dir, ds44_dir;
    int report_er, report_dr;
    int vcid;                     /* +VCID: caller ID 0 off, 1 as text, 2 as the raw message */
} prof;

struct sm_hayes {
    sm_hayes_io io; void *ctx;
    sm_config base, cfg;
    prof p, stored[2];
    int power_on;                 /* &Y: the stored profile ATZ and power-on load */
    int loading;                  /* reading a profile's text: no output, no calls */
    int state, offhook, line_up;
    int data;                     /* a data call: no modem, bytes to and from the application */
    int dtr_off;                  /* the DTE dropped DTR (circuit 108/2) */
    sm_modem *m;
    int pend_drop, pend_code;     /* a modem callback asked to hang up */
    /* command line */
    char line[LINE_MAX_]; int len; char last[LINE_MAX_]; int prev_a;
    /* clock, in ms, with the sample remainder */
    sm_i32 now, frac, dial_at, ri_until;
    /* +++ escape */
    int esc_n; sm_i32 esc_last, dte_last;
    /* DTE-to-line queue */
    sm_u8 q[QCAP]; sm_i32 qh, ql;
    sm_i32 bps;
    sm_i32 dte_rate;              /* the serial rate the application locked, 0 for none */
    int lapm;                     /* the call's error control, for W1 */
};

/* V.250 +MS carrier tokens, with the ladder automode 1 walks down */
static const struct { const char *tok; sm_protocol p; } CARRIERS[] = {
    { "B103", SM_BELL103 }, { "V21", SM_V21 }, { "V22", SM_V22 }, { "V22B", SM_V22BIS },
    { "V23C", SM_V23 }, { "V29", SM_V29 }, { "V32", SM_V32 }, { "V32B", SM_V32BIS },
    { "V34", SM_V34 }, { "V90", SM_V90 }
};
#define NCARRIERS ((int)(sizeof CARRIERS / sizeof CARRIERS[0]))
static const sm_protocol LADDER[] = { SM_V90, SM_V34, SM_V32BIS, SM_V32, SM_V22BIS, SM_V22, SM_V23, SM_V21 };
#define NLADDER ((int)(sizeof LADDER / sizeof LADDER[0]))
static const sm_i32 V34_RATES_MAX = 33600, V90_MIN = 28000, V90_MAX = 56000;

static sm_i32 top_rate(sm_protocol p)
{
    switch (p) {
    case SM_BELL103: case SM_V21: return 300;
    case SM_V22: case SM_V23: return 1200;
    case SM_V22BIS: return 2400;
    case SM_V29: case SM_V32: return 9600;
    case SM_V32BIS: return 14400;
    case SM_V34: return V34_RATES_MAX;
    default: return V90_MAX;
    }
}

static int ci_eq(const char *a, const char *b)
{
    while (*a && *b && toupper((unsigned char)*a) == toupper((unsigned char)*b)) { a++; b++; }
    return !*a && !*b;
}

static void out(sm_hayes *h, const char *s, int n)
{
    if (h->io.to_dte && n > 0 && !h->loading) h->io.to_dte(h->ctx, (const sm_u8 *)s, n);
}
static void outs(sm_hayes *h, const char *s) { out(h, s, (int)strlen(s)); }
static void crlf(sm_hayes *h)
{
    char e[2]; e[0] = (char)h->p.s[3]; e[1] = (char)h->p.s[4];
    out(h, e, 2);
}
/* an information line (+MS: ..., ATI): framed like a verbose result */
static void info(sm_hayes *h, const char *s) { crlf(h); outs(h, s); crlf(h); }

static void result_text(sm_hayes *h, int code, const char *text)
{
    char e[8];
    if (h->p.quiet) return;
    if (h->p.verbose) { crlf(h); outs(h, text); crlf(h); }
    else { sprintf(e, "%d", code); outs(h, e); e[0] = (char)h->p.s[3]; out(h, e, 1); }
}
static void result(sm_hayes *h, int code)
{
    /* X0 has neither NO DIALTONE nor BUSY; X1 lacks both too; X2 adds the first, X3 the second */
    if (code == R_NODIALTONE && (h->p.xlevel < 2 || h->p.xlevel == 3)) code = R_NOCARRIER;
    if (code == R_BUSY && h->p.xlevel < 3) code = R_NOCARRIER;
    result_text(h, code, RTEXT[code]);
}

static int connect_code(sm_i32 bps)
{
    switch (bps) {
    case 1200: return 5; case 2400: return 10; case 4800: return 11; case 9600: return 12;
    case 7200: return 13; case 12000: return 14; case 14400: return 15;
    default: return 1;
    }
}

/* ---- profile and configuration ------------------------------------------------ */
/* S0 rings to answer, S2 escape, S3 CR, S4 LF, S5 BS, S6 dial-tone wait, S7 call
 * set-up time, S8 comma pause, S9 carrier detect, S10 carrier loss, S11 tone
 * duration, S12 escape guard time; S18 test timer, S25 DTR delay, S30
 * inactivity, S38 hang-up delay. */
static const int FACTORY_S[NSREG] = { 0, 0, 43, 13, 10, 8, 2, 50, 2, 6, 14, 95, 50, 0, 0, 0,
                                      0, 0, 0, 0, 0, 0, 0, 0, 0, 5, 1, 0, 0, 0, 0, 0 };
static void factory(prof *p)
{
    memset(p, 0, sizeof *p);
    memcpy(p->s, FACTORY_S, sizeof FACTORY_S);
    p->echo = 1; p->verbose = 1; p->xlevel = 4; p->dcd_mode = 1; p->dtr_mode = 2;
    p->speaker = 1; p->volume = 2;
    p->flow = 3; p->wmode = 2;
    p->carrier = sm_protocol_available(SM_V90) ? SM_V90 : SM_V22BIS;   /* the best this build has */
    p->automode = 1; p->min_bps = 300; p->max_bps = top_rate(p->carrier);
    p->es_orig = 3; p->es_ofb = 0; p->es_afb = 2;
    p->ds_dir = 3; p->ds44_dir = 3;
}

/* the sm_config a call runs: the base, with what AT commands chose */
static void build_cfg(sm_hayes *h)
{
    sm_config *c = &h->cfg;
    const prof *p = &h->p;
    int k, from = -1;
    *c = h->base;
    if (p->automode) {
        sm_protocol l[SM_MAXLIST]; int n = 0;
        for (k = 0; k < NLADDER; k++) if (LADDER[k] == p->carrier) from = k;
        if (from < 0) { l[n++] = p->carrier; }
        else for (k = from; k < NLADDER; k++) l[n++] = LADDER[k];
        sm_config_set_list(c, l, n);
        c->enable_v8 = 1;
    } else {
        c->nprefs = c->nmodes = 1; c->prefs[0] = c->modes[0] = p->carrier;
        c->enable_v8 = p->carrier == SM_V34 || p->carrier == SM_V90;
    }
    if (p->carrier == SM_V34 && p->max_bps < V34_RATES_MAX) c->v34_rate = p->max_bps;
    if (p->carrier == SM_V90 && p->max_bps < V90_MAX) c->v90_rate = p->max_bps;
    c->ec_enabled = p->es_orig >= 2;
    c->compression = p->ds_dir && p->ds44_dir ? SM_COMP_BOTH : p->ds44_dir ? SM_COMP_V44
                   : p->ds_dir ? SM_COMP_V42BIS : SM_COMP_NONE;
    c->carrier_loss_ms = p->s[10] >= 255 ? 1e9 : p->s[10] * 100.0;
}

/* ---- call control ---------------------------------------------------------------- */
static void q_clear(sm_hayes *h) { h->qh = h->ql = 0; }

static void drop_modem(sm_hayes *h)
{
    if (h->m) { sm_modem_stop(h->m); sm_modem_free(h->m); h->m = 0; }
    q_clear(h);
}

/* back on hook, with the result the DTE sees */
static void on_hook(sm_hayes *h, int code)
{
    int was = h->offhook;
    drop_modem(h);
    h->state = HS_IDLE; h->offhook = 0; h->line_up = 0; h->data = 0;
    h->pend_drop = 0; h->esc_n = 0; h->p.s[1] = 0;
    if (was && h->io.hangup) h->io.hangup(h->ctx);
    if (code >= 0) result(h, code);
}

/* W0 and W1 name the serial rate in CONNECT when the application locked one; W1 and
 * W2 name the line rate otherwise. W1 first reports the carrier and the protocol. */
static void connect_result(sm_hayes *h)
{
    char b[32];
    sm_i32 shown = h->p.wmode != 2 && h->dte_rate > 0 ? h->dte_rate : h->bps;
    if (h->p.wmode == 1 && h->bps > 0 && h->p.verbose && !h->p.quiet) {
        sprintf(b, "CARRIER %ld", (long)h->bps); info(h, b);
        info(h, h->lapm ? "PROTOCOL: LAPM" : "PROTOCOL: NONE");
    }
    if (h->p.xlevel == 0 || shown <= 0) { result(h, R_CONNECT); return; }
    sprintf(b, "CONNECT %ld", (long)shown);
    result_text(h, connect_code(shown), b);
}

static void modem_event(void *ctx, const sm_modem_event *e)
{
    sm_hayes *h = (sm_hayes *)ctx;
    if (h->io.event) h->io.event(h->ctx, e);
    switch (e->type) {
    case SM_EVT_CONNECTED: {
        char b[48];
        const sm_connect_info *in = e->info;
        int lapm = in->error_control && !strcmp(in->error_control, "LAPM");
        h->bps = in->bps; h->lapm = lapm;
        if (h->p.report_er) { sprintf(b, "+ER: %s", lapm ? "LAPM" : "NONE"); info(h, b); }
        if (h->p.report_dr) {
            const char *c = lapm && in->compression ? in->compression : "";
            sprintf(b, "+DR: %s", !strcmp(c, "V.44") ? "V44" : !strcmp(c, "V.42bis") ? "V42B" : "NONE");
            info(h, b);
        }
        connect_result(h);
        h->state = HS_ONLINE; h->esc_n = 0; h->dte_last = h->now;
        break;
    }
    case SM_EVT_DATA:
        if (h->state == HS_ONLINE && h->io.to_dte) h->io.to_dte(h->ctx, e->data, e->len);
        break;   /* in online command mode received data is discarded, as a Hayes modem does */
    case SM_EVT_FAILED: case SM_EVT_CARRIER_LOST: case SM_EVT_SILENCE_HANGUP:
        h->pend_drop = 1; h->pend_code = R_NOCARRIER;   /* freed after the call returns */
        break;
    default: break;
    }
}

static void start_modem(sm_hayes *h, sm_role role)
{
    build_cfg(h);
    h->m = sm_modem_new(role, &h->cfg, modem_event, h);
    sm_modem_start(h->m, 0);
    h->state = HS_TRAINING;
    h->line_up = 1;
}

static void do_answer(sm_hayes *h)
{
    int r = h->io.answer ? h->io.answer(h->ctx) : 1;
    if (!r) { result(h, R_NOCARRIER); return; }
    h->offhook = 1; h->p.s[1] = 0; h->ri_until = h->now;
    h->dial_at = h->now;
    /* a data call: no modem; wait (under S7) for the application's sm_hayes_data_up */
    if (r == SM_LINE_DATA) { h->state = HS_DIALING; return; }
    start_modem(h, SM_ANSWER);
}

static void do_dial(sm_hayes *h, const char *s)
{
    char num[LINE_MAX_];
    int n = 0, r;
    while (*s == ' ') s++;
    if (*s == 'T' || *s == 't' || *s == 'P' || *s == 'p') s++;   /* tone / pulse: one line */
    while (*s && n < LINE_MAX_ - 1) num[n++] = *s++;
    while (n && (num[n - 1] == ' ' || num[n - 1] == ';')) n--;  /* ';' would mean voice: dial anyway */
    num[n] = 0;
    h->offhook = 1; h->dial_at = h->now; h->state = HS_DIALING;
    r = h->io.dial ? h->io.dial(h->ctx, num) : SM_LINE_FAIL;
    if (r == SM_LINE_FAIL) { on_hook(h, R_NODIALTONE); return; }
    if (r == SM_LINE_UP) start_modem(h, SM_ORIGINATE);
}

/* ---- the command interpreter ---------------------------------------------------- */
static int num_arg(const char **sp, int def)
{
    const char *s = *sp; int v = 0, any = 0;
    while (isdigit((unsigned char)*s)) { v = v * 10 + (*s - '0'); s++; any = 1; if (v > 9999) return -1; }
    *sp = s;
    return any ? v : def;
}

static int show_ms(sm_hayes *h)
{
    char b[64]; int k;
    for (k = 0; k < NCARRIERS; k++) if (CARRIERS[k].p == h->p.carrier) break;
    sprintf(b, "+MS: %s,%d,%ld,%ld", CARRIERS[k].tok, h->p.automode, (long)h->p.min_bps, (long)h->p.max_bps);
    info(h, b);
    return 1;
}

/* AT+MS=<carrier>[,<automode>[,<min>[,<max>]]]: omitted fields keep the carrier's defaults */
static int set_ms(sm_hayes *h, char *a)
{
    char *f[4]; int n = 0, k, auto_ = 1;
    sm_protocol p = SM_NONE;
    long mn, mx;
    f[n++] = a;
    while (*a) { if (*a == ',') { *a = 0; if (n == 4) return 0; f[n++] = a + 1; } a++; }
    for (k = 0; k < n; k++) if (!*f[k]) return 0;
    for (k = 0; k < NCARRIERS; k++) if (ci_eq(f[0], CARRIERS[k].tok)) p = CARRIERS[k].p;
    if (p == SM_NONE || !sm_protocol_available(p)) return 0;
    if (p == SM_BELL103 || p == SM_V29) auto_ = 0;   /* no V.8 code point to negotiate them with */
    if (n > 1) { if (strcmp(f[1], "0") && strcmp(f[1], "1")) return 0; auto_ = f[1][0] - '0'; }
    if (auto_ && (p == SM_BELL103 || p == SM_V29)) return 0;
    if (!auto_ && (p == SM_V34 || p == SM_V90)) return 0;      /* their start-up is V.8 */
    mn = n > 2 ? atol(f[2]) : 300;
    mx = n > 3 ? atol(f[3]) : top_rate(p);
    for (k = 2; k < n; k++) { const char *d = f[k]; while (*d) if (!isdigit((unsigned char)*d++)) return 0; }
    if (mx > top_rate(p) || mn > mx || mn < 0) return 0;
    if (p == SM_V90 && mx < V90_MIN) return 0;
    if (p == SM_V34 && n > 3 && (mx % 2400 || mx < 2400)) return 0;
    h->p.carrier = p; h->p.automode = auto_; h->p.min_bps = mn; h->p.max_bps = mx;
    return 1;
}

static int digits_list(char *a, int *v, int max)
{
    int n = 0;
    for (;;) {
        if (!isdigit((unsigned char)*a) || n == max) return -1;
        v[n++] = (int)strtol(a, &a, 10);
        if (!*a) return n;
        if (*a++ != ',') return -1;
    }
}

/* +VCID and #CID: ? reads, =? lists, =0..2 sets */
static int caller_id_cmd(sm_hayes *h, const char *name, const char *a)
{
    char b[24];
    if (!strcmp(a, "?")) { sprintf(b, "%s: %d", name, h->p.vcid); info(h, b); return 1; }
    if (!strcmp(a, "=?")) { sprintf(b, "%s: (0-2)", name); info(h, b); return 1; }
    if (a[0] != '=' || a[1] < '0' || a[1] > '2' || a[2]) return 0;
    h->p.vcid = a[1] - '0';
    return 1;
}

/* one extended command, "+NAME...", up to its ';' (already cut) */
static int extended(sm_hayes *h, char *c)
{
    char name[12]; int n = 0, v[4], k;
    char *a;
    c++;
    while (isalnum((unsigned char)*c) && n < 11) name[n++] = (char)toupper((unsigned char)*c++);
    name[n] = 0;
    while (*c == ' ') c++;
    a = c;
    if (!strcmp(name, "MS")) {
        if (!strcmp(a, "?")) return show_ms(h);
        if (!strcmp(a, "=?")) { info(h, "+MS: (B103,V21,V22,V22B,V23C,V29,V32,V32B,V34,V90),(0,1),(0-56000),(0-56000)"); return 1; }
        return *a == '=' && set_ms(h, a + 1);
    }
    if (!strcmp(name, "ES")) {
        char b[32];
        if (!strcmp(a, "?")) { sprintf(b, "+ES: %d,%d,%d", h->p.es_orig, h->p.es_ofb, h->p.es_afb); info(h, b); return 1; }
        if (!strcmp(a, "=?")) { info(h, "+ES: (1,3),(0),(1,2)"); return 1; }
        if (*a != '=' || (n = digits_list(a + 1, v, 3)) < 1) return 0;
        /* buffered (1) or V.42 with detection (3); the fallbacks follow from it */
        if (v[0] != 1 && v[0] != 3) return 0;
        if (n > 1 && v[1] != 0) return 0;
        if (n > 2 && v[2] != 1 && v[2] != 2) return 0;
        h->p.es_orig = v[0]; h->p.es_ofb = 0; h->p.es_afb = n > 2 ? v[2] : (v[0] == 3 ? 2 : 1);
        return 1;
    }
    if (!strcmp(name, "DS") || !strcmp(name, "DS44")) {
        int *dir = name[2] ? &h->p.ds44_dir : &h->p.ds_dir;
        char b[32];
        if (!strcmp(a, "?")) { sprintf(b, "+%s: %d", name, *dir); info(h, b); return 1; }
        if (!strcmp(a, "=?")) { sprintf(b, "+%s: (0,3)", name); info(h, b); return 1; }
        if (*a != '=' || (n = digits_list(a + 1, v, 4)) < 1) return 0;
        if (v[0] != 0 && v[0] != 3) return 0;      /* this modem compresses both ways or neither */
        *dir = v[0];
        return 1;
    }
    if (!strcmp(name, "ER") || !strcmp(name, "DR")) {
        int *r = name[0] == 'E' ? &h->p.report_er : &h->p.report_dr;
        char b[32];
        if (!strcmp(a, "?")) { sprintf(b, "+%s: %d", name, *r); info(h, b); return 1; }
        if (!strcmp(a, "=?")) { sprintf(b, "+%s: (0,1)", name); info(h, b); return 1; }
        if (strcmp(a, "=0") && strcmp(a, "=1")) return 0;
        *r = a[1] - '0';
        return 1;
    }
    if (!strcmp(name, "VCID")) return caller_id_cmd(h, "+VCID", a);
    if (!strcmp(name, "GMI")) { info(h, "SynthLink"); return !*a; }
    if (!strcmp(name, "GMM")) { info(h, "libsynthmodem"); return !*a; }
    if (!strcmp(name, "GMR")) { info(h, sm_version()); return !*a; }
    if (!strcmp(name, "GCAP")) { info(h, "+GCAP: +MS,+ES,+DS,+DS44,+ER,+DR,+VCID"); return !*a; }
    if (!strcmp(name, "SMRN")) {     /* ours: renegotiate the rate of the call up now */
        long b = 0;
        if (*a == '=') { for (k = 1; a[k]; k++) if (!isdigit((unsigned char)a[k])) return 0; b = atol(a + 1); }
        else if (*a) return 0;
        return h->m && sm_modem_connected(h->m) && sm_modem_renegotiate(h->m, (sm_i32)b);
    }
    return 0;
}

/* One profile as AT command text that rebuilds it from factory settings:
 * what &V shows and what an application keeps between runs. */
static void profile_text(const prof *p, char *b)
{
    int k, n, j;
    for (j = 0; j < NCARRIERS; j++) if (CARRIERS[j].p == p->carrier) break;
    n = sprintf(b, "E%dQ%dV%dX%d&C%d&D%d&K%dM%dL%dW%d", p->echo, p->quiet, p->verbose, p->xlevel,
                p->dcd_mode, p->dtr_mode, p->flow, p->speaker, p->volume, p->wmode);
    for (k = 0; k < NSREG; k++)
        if (k != 1 && p->s[k] != FACTORY_S[k]) n += sprintf(b + n, "S%d=%d", k, p->s[k]);
    n += sprintf(b + n, "+MS=%s,%d,%ld,%ld;+ES=%d,%d,%d;+DS=%d;+DS44=%d;+ER=%d;+DR=%d",
                 j < NCARRIERS ? CARRIERS[j].tok : "V22B", p->automode, (long)p->min_bps, (long)p->max_bps,
                 p->es_orig, p->es_ofb, p->es_afb, p->ds_dir, p->ds44_dir, p->report_er, p->report_dr);
    if (p->vcid) sprintf(b + n, ";+VCID=%d", p->vcid);   /* only when set: older saved text stays the same */
}

static void show_one(sm_hayes *h, const char *title, const prof *p)
{
    char b[SM_HAYES_PROFILE_MAX]; int k, n = 0;
    info(h, title);
    sprintf(b, "E%d Q%d V%d X%d &C%d &D%d &K%d M%d L%d W%d", p->echo, p->quiet, p->verbose, p->xlevel,
            p->dcd_mode, p->dtr_mode, p->flow, p->speaker, p->volume, p->wmode);
    outs(h, b); crlf(h);
    for (k = 0; k < NSREG; k++) {
        if (k > 12 && p->s[k] == FACTORY_S[k]) continue;   /* the rest only when set */
        n += sprintf(b + n, "S%02d:%03d ", k, p->s[k]);
        if (n > 60) { outs(h, b); crlf(h); n = 0; }
    }
    if (n) { outs(h, b); crlf(h); }
    for (k = 0; k < NCARRIERS; k++) if (CARRIERS[k].p == p->carrier) break;
    n = sprintf(b, "+MS: %s,%d,%ld,%ld  +ES: %d,%d,%d  +DS: %d  +DS44: %d  +ER: %d  +DR: %d",
                k < NCARRIERS ? CARRIERS[k].tok : "?", p->automode, (long)p->min_bps, (long)p->max_bps,
                p->es_orig, p->es_ofb, p->es_afb, p->ds_dir, p->ds44_dir, p->report_er, p->report_dr);
    if (p->vcid) sprintf(b + n, "  +VCID: %d", p->vcid);
    outs(h, b); crlf(h);
}

static void show_profile(sm_hayes *h)
{
    show_one(h, "ACTIVE PROFILE:", &h->p);
    show_one(h, h->power_on ? "STORED PROFILE 0:" : "STORED PROFILE 0 (&Y0):", &h->stored[0]);
    show_one(h, h->power_on ? "STORED PROFILE 1 (&Y1):" : "STORED PROFILE 1:", &h->stored[1]);
}

/* returns: 1 ok (send OK), 0 error, 2 handled (no final OK: a call started or the result is sent) */
static int run_line(sm_hayes *h, char *s)
{
    int online = h->state == HS_ONLINE_CMD;
    while (*s) {
        int c = toupper((unsigned char)*s++), v;
        if (c == ' ') continue;
        switch (c) {
        case 'A':
            if (h->offhook || h->loading) return 0;
            do_answer(h); return 2;
        case 'D':
            if (h->offhook || h->loading) return 0;
            do_dial(h, s); return 2;
        case 'E': v = num_arg((const char **)&s, 0); if (v > 1) return 0; h->p.echo = v; break;
        case 'Q': v = num_arg((const char **)&s, 0); if (v > 1) return 0; h->p.quiet = v; break;
        case 'V': v = num_arg((const char **)&s, 0); if (v > 1) return 0; h->p.verbose = v; break;
        case 'X': v = num_arg((const char **)&s, 0); if (v > 4) return 0; h->p.xlevel = v; break;
        case 'M': v = num_arg((const char **)&s, 0); if (v > 3) return 0; h->p.speaker = v; break;
        case 'L': v = num_arg((const char **)&s, 0); if (v > 3) return 0; h->p.volume = v; break;
        case 'W': v = num_arg((const char **)&s, 0); if (v > 2) return 0; h->p.wmode = v; break;
        case 'P': case 'T': case 'B': case 'N': case 'Y':
            if (num_arg((const char **)&s, 0) < 0) return 0;
            break;   /* dial mode and the like: nothing to act on here */
        case 'H':
            v = num_arg((const char **)&s, 0);
            if (v > 1 || h->loading) return 0;
            if (v == 0 && h->offhook) on_hook(h, -1);
            break;
        case 'O':
            v = num_arg((const char **)&s, 0);
            if (!online || v > 1 || h->loading) return 0;
            if (v == 1 && (!h->m || !sm_modem_retrain(h->m))) return 0;   /* a data call has nothing to retrain */
            h->state = HS_ONLINE; h->esc_n = 0; h->dte_last = h->now;
            if (h->m && sm_modem_bps(h->m)) h->bps = sm_modem_bps(h->m);   /* a renegotiation may have moved it */
            connect_result(h);
            return 2;
        case 'Z':
            v = num_arg((const char **)&s, -1);
            if (v > 1 || h->loading) return 0;
            if (h->offhook) on_hook(h, -1);
            h->p = h->stored[v < 0 ? h->power_on : v];
            return 1;
        case 'I': {
            char b[64];
            v = num_arg((const char **)&s, 0);
            if (v == 0) info(h, "libsynthmodem");
            else if (v == 3) info(h, sm_version());
            else if (v == 4) {
                int k, n = 0;
                for (k = 0; k < NCARRIERS; k++)
                    if (sm_protocol_available(CARRIERS[k].p)) n += sprintf(b + n, "%s ", sm_protocol_name(CARRIERS[k].p));
                info(h, b);
            } else return 0;
            break;
        }
        case 'S': {
            int r = num_arg((const char **)&s, -1);
            if (r < 0 || r >= NSREG) return 0;
            if (*s == '?') { char b[8]; s++; sprintf(b, "%03d", h->p.s[r]); info(h, b); }
            else if (*s == '=') {
                s++; v = num_arg((const char **)&s, -1);
                if (v < 0 || v > 255) return 0;
                if (r == 1) return 0;          /* the ring count is the modem's */
                h->p.s[r] = v;
            } else return 0;
            break;
        }
        case '&': {
            int c2 = toupper((unsigned char)*s);
            if (!c2) return 0;
            s++;
            v = num_arg((const char **)&s, 0);
            switch (c2) {
            case 'C': if (v > 1) return 0; h->p.dcd_mode = v; break;
            case 'F': if (v) return 0; factory(&h->p); break;
            case 'V': if (v || h->loading) return 0; show_profile(h); break;
            case 'W':
                if (v > 1 || h->loading) return 0;
                h->stored[v] = h->p;
                if (h->io.profile_saved) h->io.profile_saved(h->ctx);
                break;
            case 'Y':
                if (v > 1 || h->loading) return 0;
                h->power_on = v;
                if (h->io.profile_saved) h->io.profile_saved(h->ctx);
                break;
            case 'D': if (v > 3) return 0; h->p.dtr_mode = v; break;
            case 'K': if (v != 0 && v != 3 && v != 4) return 0; h->p.flow = v; break;
            case 'S': case 'Q': case 'R': break;   /* nothing to steer */
            default: return 0;
            }
            break;
        }
        case '+': {
            char *e = s - 1, *semi = strchr(s, ';');
            if (semi) *semi = 0;
            if (!extended(h, e)) return 0;
            s = semi ? semi + 1 : e + strlen(e);
            break;
        }
        case '#': {                   /* #CID, the older spelling of +VCID */
            char *semi = strchr(s, ';');
            if (toupper((unsigned char)s[0]) != 'C' || toupper((unsigned char)s[1]) != 'I' ||
                toupper((unsigned char)s[2]) != 'D') return 0;
            if (semi) *semi = 0;
            if (!caller_id_cmd(h, "#CID", s + 3)) return 0;
            s = semi ? semi + 1 : s + strlen(s);
            break;
        }
        case ';': break;
        default: return 0;
        }
    }
    return 1;
}

static void command(sm_hayes *h, const char *raw)
{
    char buf[LINE_MAX_];
    int r;
    while (*raw == ' ' || *raw == '\n') raw++;
    if (!*raw) return;   /* a bare CR: a modem says nothing */
    strncpy(buf, raw, LINE_MAX_ - 1); buf[LINE_MAX_ - 1] = 0;
    if (toupper((unsigned char)buf[0]) != 'A' || toupper((unsigned char)buf[1]) != 'T') { result(h, R_ERROR); return; }
    strcpy(h->last, buf);
    r = run_line(h, buf + 2);
    if (r == 1) result(h, R_OK);
    else if (r == 0) result(h, R_ERROR);
}

/* ---- public entry points --------------------------------------------------------- */
sm_hayes *sm_hayes_new(const sm_hayes_io *io, void *ctx)
{
    sm_hayes *h = SM_NEW(sm_hayes);
    h->io = *io; h->ctx = ctx;
    sm_config_default(&h->base, sm_protocol_available(SM_V90) ? SM_V90 : SM_V22BIS);
    factory(&h->p);
    h->stored[0] = h->stored[1] = h->p;
    build_cfg(h);
    return h;
}

void sm_hayes_free(sm_hayes *h)
{
    if (!h) return;
    drop_modem(h);
    free(h);
}

void sm_hayes_set_config(sm_hayes *h, const sm_config *base) { h->base = *base; build_cfg(h); }
const sm_config *sm_hayes_config(const sm_hayes *h) { build_cfg((sm_hayes *)h); return &h->cfg; }

static void queue_dte(sm_hayes *h, const sm_u8 *d, sm_i32 n)
{
    while (n-- > 0 && h->ql < QCAP) { h->q[(h->qh + h->ql) % QCAP] = *d++; h->ql++; }
}

/* A data call's queued payload goes to the application, as much as it takes. */
static void flush_data(sm_hayes *h)
{
    while (h->data && h->ql && h->io.to_line) {
        sm_i32 run = SM_MIN(h->ql, QCAP - h->qh), took = h->io.to_line(h->ctx, h->q + h->qh, run);
        if (took <= 0) break;
        if (took > run) took = run;
        h->qh = (h->qh + took) % QCAP; h->ql -= took;
        if (took < run) break;
    }
}

/* online: payload, watching for S2 three times between guard times */
static void online_byte(sm_hayes *h, sm_u8 c)
{
    sm_i32 guard = (sm_i32)h->p.s[12] * 20;
    int esc = h->p.s[2];
    if (esc < 128 && c == esc &&
        ((h->esc_n == 0 && h->now - h->dte_last >= guard) ||
         (h->esc_n > 0 && h->esc_n < 3 && h->now - h->esc_last < guard))) {
        h->esc_n++; h->esc_last = h->now;
    } else h->esc_n = 0;
    h->dte_last = h->now;
    queue_dte(h, &c, 1);
}

void sm_hayes_from_dte(sm_hayes *h, const sm_u8 *d, sm_i32 n)
{
    sm_i32 i;
    if (h->state == HS_ONLINE) {
        for (i = 0; i < n; i++) online_byte(h, d[i]);
        flush_data(h);
        return;
    }
    for (i = 0; i < n; i++) {
        int c = d[i];
        /* any key aborts a call that is still being set up, but not the LF
         * (or NUL) that follows the dial command's CR: DOS's ECHO ATDT>COM1
         * and terminals that send CR LF would otherwise abort every call */
        if (h->state == HS_DIALING || h->state == HS_TRAINING) {
            if (c == '\n' || c == h->p.s[4] || c == 0) continue;
            on_hook(h, R_NOCARRIER);
            h->len = 0;
            continue;
        }
        if (c == h->p.s[3]) {
            if (h->p.echo) out(h, (const char *)&d[i], 1);
            h->line[h->len] = 0; h->len = 0;
            command(h, h->line);
            h->prev_a = 0;
            continue;
        }
        if (c == h->p.s[5] || c == 127) {
            if (h->len) { h->len--; if (h->p.echo) outs(h, "\b \b"); }
            continue;
        }
        if (c == '\n' || c == 0) continue;
        if (h->p.echo) out(h, (const char *)&d[i], 1);
        /* A/ repeats the last command without a CR */
        if (c == '/' && h->len == 1 && toupper((unsigned char)h->line[0]) == 'A') {
            char again[LINE_MAX_];
            h->len = 0;
            crlf(h);
            strcpy(again, h->last);
            if (again[0]) command(h, again); else result(h, R_ERROR);
            continue;
        }
        if (h->len < LINE_MAX_ - 1) h->line[h->len++] = (char)c;
    }
}

sm_i32 sm_hayes_dte_room(const sm_hayes *h) { return QCAP - h->ql; }
int    sm_hayes_cts(const sm_hayes *h) { return QCAP - h->ql >= 256; }

void sm_hayes_ring(sm_hayes *h)
{
    if (h->offhook) return;
    h->p.s[1]++;
    h->ri_until = h->now + 2000;
    result(h, R_RING);
    if (h->dtr_off && h->p.dtr_mode >= 2) return;    /* no auto-answer with DTR off */
    if (h->p.s[0] && h->p.s[1] >= h->p.s[0]) do_answer(h);
}

/* Printable ASCII only, at most max characters. */
static void cid_clean(char *d, const char *s, int max)
{
    int n = 0;
    if (s) for (; *s && n < max; s++) if (*s >= 0x20 && *s < 0x7F) d[n++] = *s;
    d[n] = 0;
}

static int cid_hex(char *d, const sm_u8 *m, int n)
{
    static const char HEX[] = "0123456789ABCDEF";
    int k;
    for (k = 0; k < n; k++) { d[2 * k] = HEX[m[k] >> 4]; d[2 * k + 1] = HEX[m[k] & 15]; }
    d[2 * n] = 0;
    return 2 * n;
}

/* An MDMF parameter: the value, or its absence reason (P private, O unavailable). */
static int mdmf_param(sm_u8 *m, int at, int type, int why_type, const char *v)
{
    int k, n = (int)strlen(v);
    if (n == 1 && (v[0] == 'P' || v[0] == 'O')) type = why_type;
    m[at++] = (sm_u8)type;
    m[at++] = (sm_u8)n;
    for (k = 0; k < n; k++) m[at++] = (sm_u8)v[k];
    return at;
}

void sm_hayes_caller_id(sm_hayes *h, const char *number, const char *name,
                        int month, int day, int hour, int minute)
{
    char nm[24], na[24], b[64], hex[2 * 80 + 1];
    sm_u8 m[80];
    int n, k, sum;
    if (!h->p.vcid || h->offhook) return;
    cid_clean(nm, number, 20);
    cid_clean(na, name, 15);
    if (!nm[0]) strcpy(nm, "O");
    if (month < 1 || month > 12 || day < 1 || day > 31 || hour < 0 || hour > 23 || minute < 0 || minute > 59) {
        month = day = 1;
        hour = minute = 0;
    }
    if (h->p.vcid == 1) {
        crlf(h);
        sprintf(b, "DATE = %02d%02d", month, day); outs(h, b); crlf(h);
        sprintf(b, "TIME = %02d%02d", hour, minute); outs(h, b); crlf(h);
        outs(h, "NMBR = "); outs(h, nm); crlf(h);
        if (na[0]) { outs(h, "NAME = "); outs(h, na); crlf(h); }
        return;
    }
    /* the MDMF message as it crosses the line, checksum and all (Bellcore GR-30) */
    m[0] = 0x80;
    n = 2;
    m[n++] = 1; m[n++] = 8;
    sprintf(b, "%02d%02d%02d%02d", month, day, hour, minute);
    for (k = 0; k < 8; k++) m[n++] = (sm_u8)b[k];
    n = mdmf_param(m, n, 2, 4, nm);
    if (na[0]) n = mdmf_param(m, n, 7, 8, na);
    m[1] = (sm_u8)(n - 2);
    for (sum = 0, k = 0; k < n; k++) sum += m[k];
    m[n++] = (sm_u8)(-sum & 0xFF);
    cid_hex(hex, m, n);
    crlf(h); outs(h, hex); crlf(h);
}

void sm_hayes_dtr(sm_hayes *h, int on)
{
    int was_off = h->dtr_off;
    h->dtr_off = !on;
    if (!on && !was_off) {
        switch (h->p.dtr_mode) {
        case 1:                                   /* &D1: back to command mode */
            if (h->state == HS_ONLINE) { h->esc_n = 0; h->state = HS_ONLINE_CMD; result(h, R_OK); }
            break;
        case 2:                                   /* &D2: hang up */
            if (h->offhook) on_hook(h, R_NOCARRIER);
            break;
        case 3:                                   /* &D3: hang up and reset, as ATZ */
            if (h->offhook) on_hook(h, -1);
            h->p = h->stored[h->power_on];
            break;
        default: break;                           /* &D0: ignored */
        }
    }
}

void sm_hayes_line_up(sm_hayes *h)
{
    if (h->state == HS_DIALING) start_modem(h, SM_ORIGINATE);
}

void sm_hayes_line_busy(sm_hayes *h)
{
    if (h->state == HS_DIALING) on_hook(h, R_BUSY);
}

void sm_hayes_line_dropped(sm_hayes *h)
{
    if (h->offhook) on_hook(h, R_NOCARRIER);
    else h->p.s[1] = 0;       /* the caller gave up ringing */
}

static void after_audio(sm_hayes *h)
{
    if (h->pend_drop) { on_hook(h, h->pend_code); return; }
    /* S7: how long a call may take to come up */
    if ((h->state == HS_DIALING || h->state == HS_TRAINING) && h->p.s[7] &&
        h->now - h->dial_at >= (sm_i32)h->p.s[7] * 1000) {
        on_hook(h, R_NOCARRIER);   /* NO ANSWER belongs to the @ modifier, which this modem has not */
        return;
    }
    if (h->state == HS_ONLINE && h->esc_n == 3 && h->now - h->esc_last >= (sm_i32)h->p.s[12] * 20) {
        h->esc_n = 0; h->state = HS_ONLINE_CMD;
        result(h, R_OK);
    }
    flush_data(h);
    /* feed the modem a quarter second ahead, so DTE flow control means something */
    if (h->m && h->ql && sm_modem_connected(h->m)) {
        sm_i32 bps = sm_modem_bps(h->m), lim = SM_MAX(64, bps / 32), room = lim - sm_modem_tx_pending(h->m);
        while (room > 0 && h->ql) {
            sm_i32 run = SM_MIN(SM_MIN(room, h->ql), QCAP - h->qh);
            sm_modem_write(h->m, h->q + h->qh, run);
            h->qh = (h->qh + run) % QCAP; h->ql -= run; room -= run;
        }
    }
}

static void advance(sm_hayes *h, sm_i32 samples)
{
    h->frac += samples;
    h->now += h->frac / 8;
    h->frac %= 8;
}

void sm_hayes_tx(sm_hayes *h, float *out_, sm_i32 n)
{
    if (h->m) sm_modem_tx(h->m, out_, n);
    else memset(out_, 0, sizeof(float) * (size_t)n);
    advance(h, n);
    after_audio(h);
}

void sm_hayes_rx(sm_hayes *h, const float *in, sm_i32 n)
{
    if (h->m) sm_modem_rx(h->m, in, n);
    after_audio(h);
}

void sm_hayes_tick(sm_hayes *h, sm_i32 ms)
{
    h->now += ms;
    after_audio(h);
}

void sm_hayes_data_up(sm_hayes *h, sm_i32 bps)
{
    if (h->state != HS_DIALING || h->m) return;
    h->data = 1; h->line_up = 1;
    h->bps = bps > 0 ? bps : 0;
    connect_result(h);
    h->state = HS_ONLINE; h->esc_n = 0; h->dte_last = h->now;
}

void sm_hayes_from_line(sm_hayes *h, const sm_u8 *d, sm_i32 n)
{
    /* in online command mode received data is discarded, as for a modem call */
    if (h->data && h->state == HS_ONLINE && h->io.to_dte && n > 0) h->io.to_dte(h->ctx, d, n);
}

int sm_hayes_data_call(const sm_hayes *h) { return h->data; }

int sm_hayes_offhook(const sm_hayes *h) { return h->offhook; }
int sm_hayes_online(const sm_hayes *h) { return h->state == HS_ONLINE; }
sm_modem *sm_hayes_modem(sm_hayes *h) { return h->m; }
int sm_hayes_dcd(const sm_hayes *h)
{
    return !h->p.dcd_mode || h->state == HS_ONLINE || h->state == HS_ONLINE_CMD;
}
int sm_hayes_ri(const sm_hayes *h) { return !h->offhook && h->now < h->ri_until; }

void sm_hayes_speaker(const sm_hayes *h, int *mode, int *level)
{
    if (mode) *mode = h->p.speaker;
    if (level) *level = h->p.volume;
}

int  sm_hayes_flow(const sm_hayes *h) { return h->p.flow; }
int  sm_hayes_sreg(const sm_hayes *h, int n) { return n >= 0 && n < NSREG ? h->p.s[n] : -1; }
void sm_hayes_set_dte_rate(sm_hayes *h, sm_i32 bps) { h->dte_rate = bps > 0 ? bps : 0; }

int sm_hayes_profile_get(const sm_hayes *h, int which, char *buf, int len)
{
    char b[SM_HAYES_PROFILE_MAX];
    const prof *p;
    if (which < -1 || which > 1 || !buf || len <= 0) return -1;
    p = which < 0 ? &h->p : &h->stored[which];
    profile_text(p, b);
    if ((int)strlen(b) >= len) return -1;
    strcpy(buf, b);
    return 0;
}

int sm_hayes_profile_set(sm_hayes *h, int which, const char *text)
{
    char b[SM_HAYES_PROFILE_MAX];
    prof keep;
    int r;
    if (which < 0 || which > 1 || !text || strlen(text) >= sizeof b) return -1;
    strcpy(b, text);
    if ((b[0] == 'A' || b[0] == 'a') && (b[1] == 'T' || b[1] == 't')) memmove(b, b + 2, strlen(b + 2) + 1);
    keep = h->p;
    factory(&h->p);
    h->loading = 1;
    r = run_line(h, b);
    h->loading = 0;
    if (r == 1) h->stored[which] = h->p;
    h->p = keep;
    return r == 1 ? 0 : -1;
}

int sm_hayes_power_on(const sm_hayes *h) { return h->power_on; }

void sm_hayes_set_power_on(sm_hayes *h, int which)
{
    if (which == 0 || which == 1) h->power_on = which;
}

void sm_hayes_reset(sm_hayes *h)
{
    if (h->offhook) on_hook(h, -1);
    h->p = h->stored[h->power_on];
}
