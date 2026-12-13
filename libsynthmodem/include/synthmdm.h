/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 * libsynthmodem — a software modem library: V.21, Bell 103, V.22, V.22bis,
 * V.23, V.29, V.32, V.32bis, V.34 and V.90, with V.8 negotiation, V.25 automode
 * and V.42 error control with V.42bis / V.44 compression, plus a Hayes AT
 * command layer.
 *
 * C port of the SynthLink JavaScript modem (Copyright (C) 2026 Joseph Quinn,
 * GPL-3.0-or-later), whose components are separately credited in NOTICE.
 *
 * The library does no I/O.  The application feeds received line audio in and
 * takes transmit audio out, both as 8000 Hz linear samples (float, nominal
 * full scale +-1.0, or 16-bit through the helpers), in blocks of any size.
 * All timing is counted in samples, so the modem runs exactly the same in real
 * time, faster than real time, or slower (a 16-bit DOS machine).
 */
#ifndef SYNTHMODEM_H
#define SYNTHMODEM_H

#include <stddef.h>
#include <limits.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- portable fixed-width integers (C89: no stdint.h needed) ------------ */
#if INT_MAX >= 2147483647
typedef int            sm_i32;
typedef unsigned int   sm_u32;
#else
typedef long           sm_i32;
typedef unsigned long  sm_u32;
#endif
typedef unsigned char  sm_u8;
typedef short          sm_i16;

#define SM_SAMPLE_RATE  8000
#define SM_BLOCK        160     /* the modem's native block: 20 ms */

/* ---- protocols ----------------------------------------------------------- */
typedef enum {
    SM_NONE = -1,
    SM_V21 = 0, SM_BELL103, SM_V22, SM_V22BIS, SM_V23, SM_V29,
    SM_V32, SM_V32BIS, SM_V34, SM_V90,
    SM_NPROTO
} sm_protocol;

const char *sm_protocol_name(sm_protocol p);          /* "V22bis" ...       */
sm_protocol sm_protocol_from_name(const char *name);  /* case-insensitive   */
/* Compiled in?  A 16-bit build leaves out V.32/V.32bis, V.34 and V.90 (they
 * need more memory than real-mode DOS has); calls never negotiate them. */
int sm_protocol_available(sm_protocol p);

typedef enum { SM_ORIGINATE = 0, SM_ANSWER = 1 } sm_role;

typedef enum {
    SM_COMP_BOTH = 0, SM_COMP_V44, SM_COMP_V42BIS, SM_COMP_NONE
} sm_compression;

#define SM_MAXLIST 12

/* ---- per-call configuration (the JS config.modem.native) ---------------- */
typedef struct {
    int          nprefs;                 /* protocolPreference, best first   */
    sm_protocol  prefs[SM_MAXLIST];
    int          nmodes;                 /* v8ModulationModes (advertised)   */
    sm_protocol  modes[SM_MAXLIST];
    sm_protocol  force;                  /* start this without negotiating  */
    sm_protocol  advertise;              /* originate: advertise only this   */
    int          enable_v8;              /* 0: protocol's own start-up       */
    int          ec_enabled;             /* V.42                              */
    sm_compression compression;
    struct {
        int    enabled;
        double near_loss_db, near_delay_ms, far_loss_db, far_delay_ms, line_loss_db;
    } two_wire;
    double answer_tone_delay_ms;         /* 1000 */
    double answer_tone_duration_ms;      /* 3300 */
    double listen_window_ms;             /* 12000 */
    double cd_stable_ms;                 /* 500 (<0: default) */
    double training_ms[SM_NPROTO];       /* minimum fixed training           */
    int    skip_cd_verification;
    double silence_threshold;            /* RMS below this is silence        */
    sm_i32 silence_hangup_packets;       /* 750 x 20 ms                       */
    double carrier_loss_ms;              /* S10: 1400                         */
    /* diagnostics (0 = default behaviour) */
    sm_i32 v34_rate;                     /* force a V.34 rate, 0 = best      */
    double v34_phase4_trn_s;             /* 0 = default                       */
    int    v34_high_carrier_3429;
    int    v34_pre_emphasis_off;
    sm_i32 v90_rate;                     /* 0 = best                          */
    int    v90_sr;                       /* Sr + 1 (1..4); 0 = default        */
    int    v90_alaw;                     /* digital end: A-law codec          */
    int    v90_lookahead;                /* shaping lookahead + 1; 0 = 1      */
    int    v90_ucode_min;                /* lowest Ucode before DIL; 0 = 37   */
    int    v22_mag_only_detect;
} sm_config;

/* SynthLink's shipped defaults (vendor/synthlink-config.js), with `p` the
 * only protocol advertised. */
void sm_config_default(sm_config *c, sm_protocol p);
/* Advertise and prefer a list (best first). */
void sm_config_set_list(sm_config *c, const sm_protocol *list, int n);

/* ---- logging ------------------------------------------------------------- */
enum { SM_LOG_ERROR = 0, SM_LOG_WARN, SM_LOG_INFO, SM_LOG_DEBUG, SM_LOG_TRACE };
typedef void (*sm_log_fn)(void *ctx, int level, const char *tag, const char *msg);
void sm_set_logger(sm_log_fn fn, void *ctx, int level);

/* ---- the modem (ModemDSP) ----------------------------------------------- */
typedef struct sm_modem sm_modem;

typedef enum {
    SM_EVT_CONNECTED = 1,   /* data mode; info filled                         */
    SM_EVT_DATA,            /* received payload bytes                         */
    SM_EVT_FAILED,          /* handshake failed (reason)                      */
    SM_EVT_CARRIER_LOST,    /* lost carrier in data mode (reason)             */
    SM_EVT_SILENCE_HANGUP,  /* 15 s of line silence                           */
    SM_EVT_PHASE            /* the signal on the wire changed (describe)      */
} sm_event_type;

typedef struct {
    sm_protocol protocol;
    sm_i32      bps;
    const char *error_control;   /* "LAPM" or "NONE" */
    const char *compression;     /* "V.44", "V.42bis" or NULL */
} sm_connect_info;

typedef struct {
    int         phase;           /* 1..5 */
    const char *signal;          /* "ANSam", "CM", "data", "v42-detect" ... */
    sm_protocol protocol;
} sm_phase_info;

typedef struct {
    sm_event_type          type;
    const sm_u8           *data;     /* SM_EVT_DATA */
    sm_i32                 len;
    const char            *reason;   /* FAILED, CARRIER_LOST */
    const sm_connect_info *info;     /* CONNECTED */
    const sm_phase_info   *phase;    /* PHASE */
} sm_modem_event;

typedef void (*sm_modem_cb)(void *ctx, const sm_modem_event *ev);

sm_modem *sm_modem_new(sm_role role, const sm_config *cfg, sm_modem_cb cb, void *ctx);
void      sm_modem_free(sm_modem *m);
/* opts: SM_START_SKIP_V8 (straight to V.25 automode probes).
 * SM_START_SKIP_ANSAM is accepted and has no effect in this version. */
#define SM_START_SKIP_V8    1
#define SM_START_SKIP_ANSAM 2
void      sm_modem_start(sm_modem *m, int opts);
void      sm_modem_stop(sm_modem *m);
/* Transmit: n samples of line audio (any n). */
void      sm_modem_tx(sm_modem *m, float *out, sm_i32 n);
/* Receive: n samples of line audio (any n). */
void      sm_modem_rx(sm_modem *m, const float *in, sm_i32 n);
/* Payload to send once connected; returns bytes accepted. */
sm_i32    sm_modem_write(sm_modem *m, const sm_u8 *data, sm_i32 n);
sm_i32    sm_modem_tx_pending(const sm_modem *m);
int       sm_modem_connected(const sm_modem *m);
sm_protocol sm_modem_protocol(const sm_modem *m);
sm_i32    sm_modem_bps(const sm_modem *m);
/* Ask the running pump for a retrain (V.22bis, V.32bis, V.34, V.90) or a
 * rate renegotiation (V.32bis, V.34, V.90); returns 0 when it cannot. */
int       sm_modem_retrain(sm_modem *m);
int       sm_modem_renegotiate(sm_modem *m, sm_i32 bps);

/* 16-bit helpers. */
void sm_s16_to_float(const sm_i16 *in, float *out, sm_i32 n);
void sm_float_to_s16(const float *in, sm_i16 *out, sm_i32 n);
/* G.711 helpers, for applications that carry the line as mu-law / A-law. */
sm_u8  sm_linear_to_ulaw(float x);
float  sm_ulaw_to_linear(sm_u8 u);
sm_u8  sm_linear_to_alaw(float x);
float  sm_alaw_to_linear(sm_u8 a);

/* ---- Hayes AT command layer ----------------------------------------------- */
/* A DTE-facing command processor in front of an sm_modem: AT commands, S
 * registers, result codes, the +++ escape and data mode.  The application
 * owns the line: it is asked to seize it, ring the far end and hang up, and
 * it moves the audio. */
typedef struct sm_hayes sm_hayes;

/* dial() results */
#define SM_LINE_FAIL    0       /* no line: NO DIALTONE                     */
#define SM_LINE_UP      1       /* the far end is already on the line       */
#define SM_LINE_RINGING 2       /* call sm_hayes_line_up() when it answers  */
/* answer() (or dial()) result: a data call, a line that is already a byte
 * stream such as a telnet connection.  No modem runs: call sm_hayes_data_up()
 * when the connection is ready, then payload goes through to_line() and
 * sm_hayes_from_line().  dial() may instead return SM_LINE_RINGING and call
 * sm_hayes_data_up() in place of sm_hayes_line_up(). */
#define SM_LINE_DATA    3

typedef struct {
    /* Seize the line and call `number` (ATD; the dial string as typed, less
     * its T/P/W/,/; modifiers' leading T or P).  Return an SM_LINE_ value. */
    int  (*dial)(void *ctx, const char *number);
    /* Go off hook to answer (ATA, or S0 auto-answer). 0: cannot; 1: an
     * audio call (the modem starts); SM_LINE_DATA: a data call. */
    int  (*answer)(void *ctx);
    /* Go on hook. */
    void (*hangup)(void *ctx);
    /* Bytes for the DTE (result codes, echo, received data). */
    void (*to_dte)(void *ctx, const sm_u8 *data, sm_i32 n);
    /* Optional (may be NULL): every event of the modem underneath. */
    void (*event)(void *ctx, const sm_modem_event *ev);
    /* Data calls only (may be NULL otherwise): payload from the DTE for the
     * line.  Return how many bytes were taken; the rest stay queued and are
     * offered again (sm_hayes_dte_room() and CTS fall as the queue fills).
     * Do not hang up from inside it. */
    sm_i32 (*to_line)(void *ctx, const sm_u8 *data, sm_i32 n);
    /* Optional: AT&W or AT&Y changed the stored profiles; read them with
     * sm_hayes_profile_get() to keep them for the next run. */
    void (*profile_saved)(void *ctx);
} sm_hayes_io;

sm_hayes *sm_hayes_new(const sm_hayes_io *io, void *ctx);
void      sm_hayes_free(sm_hayes *h);
/* The configuration calls start from (two-wire, timings, diagnostics...).
 * AT commands change only what they name; AT&F and ATZ go back to it. */
void      sm_hayes_set_config(sm_hayes *h, const sm_config *base);
const sm_config *sm_hayes_config(const sm_hayes *h);  /* what the next call uses */
/* Bytes from the DTE (typed commands or, online, payload). */
void      sm_hayes_from_dte(sm_hayes *h, const sm_u8 *data, sm_i32 n);
/* Room in the DTE-to-line queue: stop sending payload when it reaches 0
 * (circuit 106, CTS, is sm_hayes_cts()). */
sm_i32    sm_hayes_dte_room(const sm_hayes *h);
int       sm_hayes_cts(const sm_hayes *h);
/* Line progress, from the application. */
void      sm_hayes_ring(sm_hayes *h);          /* an incoming ring cycle  */
/* Caller ID, as the line delivered it between the first and second ring.
 * Shown to the DTE under AT+VCID=1 (DATE, TIME, NMBR, NAME lines) or
 * AT+VCID=2 (the MDMF message in hex); nothing under +VCID=0 or off hook.
 * number: digits, "P" private or "O" unavailable (NULL or "" is "O");
 * name: up to 15 characters, "P", "O", or NULL or "" for none.  The date
 * and time are the local ones of the call. */
void      sm_hayes_caller_id(sm_hayes *h, const char *number, const char *name,
                             int month, int day, int hour, int minute);
/* DTR (circuit 108/2) from the DTE; assumed on until first called.  A drop
 * acts per AT&D: 0 ignore, 1 to command mode, 2 hang up (the default),
 * 3 hang up and reset as ATZ.  While it is off, S0 does not auto-answer. */
void      sm_hayes_dtr(sm_hayes *h, int on);
void      sm_hayes_line_up(sm_hayes *h);       /* the called end answered */
void      sm_hayes_line_busy(sm_hayes *h);     /* busy signal heard       */
void      sm_hayes_line_dropped(sm_hayes *h);  /* far end / line gone     */
/* A data call is connected (after dial() or answer() gave SM_LINE_RINGING or
 * SM_LINE_DATA): CONNECT <bps> goes to the DTE and the modem goes online.
 * bps is only what CONNECT reports.  Ignored if no call is waiting. */
void      sm_hayes_data_up(sm_hayes *h, sm_i32 bps);
/* Bytes received on a data call's line, for the DTE. */
void      sm_hayes_from_line(sm_hayes *h, const sm_u8 *data, sm_i32 n);
int       sm_hayes_data_call(const sm_hayes *h);
/* Audio, once off hook: same contract as sm_modem_tx / sm_modem_rx.  Off
 * hook with no modem running, tx gives silence.  The AT layer's clock (S7,
 * S12's guard time) runs on the transmitted samples. */
void      sm_hayes_tx(sm_hayes *h, float *out, sm_i32 n);
void      sm_hayes_rx(sm_hayes *h, const float *in, sm_i32 n);
/* Time with no audio flowing (on hook): advance the AT layer's clock. */
void      sm_hayes_tick(sm_hayes *h, sm_i32 ms);
int       sm_hayes_offhook(const sm_hayes *h);
int       sm_hayes_online(const sm_hayes *h);   /* data mode, not command mode */
sm_modem *sm_hayes_modem(sm_hayes *h);          /* NULL when no call */
/* The DTE's view of circuit 109 (DCD; &C) and 125 (RI). */
int       sm_hayes_dcd(const sm_hayes *h);
int       sm_hayes_ri(const sm_hayes *h);
/* The speaker settings, for an application that plays the call's audio:
 * M0 off, M1 on until carrier, M2 always, M3 on after dialling until
 * carrier; L0 to L3 quiet to loud. */
void      sm_hayes_speaker(const sm_hayes *h, int *mode, int *level);
/* Flow control between the DTE and the modem, AT&K: 0 none, 3 RTS/CTS (the
 * default), 4 XON/XOFF.  The application applies it to its serial port. */
int       sm_hayes_flow(const sm_hayes *h);
/* An S register's value (ATSn?), -1 if there is no such register.  For an
 * application that plays the dialling: S6 dial-tone wait, S8 comma pause,
 * S11 tone length. */
int       sm_hayes_sreg(const sm_hayes *h, int n);
/* The serial rate the application locked the DTE port at, 0 (the default) for
 * none.  ATW0 and ATW1 report it in CONNECT; ATW2 (the default) and a modem
 * with no locked rate report the line rate.  ATW1 also gives CARRIER <rate>
 * and PROTOCOL: LAPM or NONE before CONNECT. */
void      sm_hayes_set_dte_rate(sm_hayes *h, sm_i32 bps);
/* Profiles.  Two stored profiles (AT&W0/&W1, ATZ0/Z1) and the one AT&Y picks
 * for power-on, which a plain ATZ loads.  A profile travels as AT command text that rebuilds it from
 * factory settings.  which: 0 or 1 a stored profile, -1 (get only) the active
 * one.  Both return 0, or -1 if len is too small or the text is not valid. */
#define SM_HAYES_PROFILE_MAX 512
int       sm_hayes_profile_get(const sm_hayes *h, int which, char *buf, int len);
int       sm_hayes_profile_set(sm_hayes *h, int which, const char *text);
int       sm_hayes_power_on(const sm_hayes *h);
void      sm_hayes_set_power_on(sm_hayes *h, int which);
/* Hang up if off hook and load the power-on profile, as at power-on. */
void      sm_hayes_reset(sm_hayes *h);

const char *sm_version(void);

#ifdef __cplusplus
}
#endif
#endif
