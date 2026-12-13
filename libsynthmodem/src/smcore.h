/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * Internal core: portable numerics matching JavaScript's, growable buffers,
 * the protocol interface every pump implements, and logging.
 *
 * Portability rules for every file: C89, declarations at block start, no
 * object over 64 KiB (16-bit DOS segments), sm_i32 for anything that can pass
 * 32767, and doubles wherever the JavaScript used a Number.
 */
#ifndef SMCORE_H
#define SMCORE_H

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "synthmdm.h"

#define SR        8000
#define SM_PI     3.14159265358979323846
#define TWO_PI    (2.0 * SM_PI)
#define SQRT1_2   0.70710678118654752440
#define SQRT2     1.41421356237309504880

typedef sm_i32 i32;
typedef sm_u32 u32;
typedef sm_u8  u8;
typedef unsigned short u16;

/* ---- numerics as JavaScript does them ------------------------------------ */
double sm_jsround(double x);                  /* Math.round */
i32    sm_toi32(double x);                     /* JS ToInt32 (x | 0) */
#define JSROUND(x)   sm_jsround(x)
#define IROUND(x)    ((i32)sm_jsround(x))
#define IFLOOR(x)    ((i32)floor(x))
#define SM_MIN(a,b)  ((a) < (b) ? (a) : (b))
#define SM_MAX(a,b)  ((a) > (b) ? (a) : (b))
#define SM_ABS(a)    ((a) < 0 ? -(a) : (a))
double sm_hypot(double a, double b);
double sm_sign(double x);                    /* Math.sign */
i32    sm_imod(i32 a, i32 m);                /* a % m, JS sign rules (= C)   */
i32    sm_pmod(i32 a, i32 m);                /* ((a % m) + m) % m            */
double sm_rms(const float *x, i32 n);
double sm_goertzel(const float *x, i32 n, double freq);  /* Primitives.goertzel */
double sm_db_gain(double db);                /* 10^(db/20) */

/* ---- line level (LineLevel.js) ------------------------------------------- */
#define FULL_SCALE_DBM0  3.17
#define LINE_DBM0        (-10.0)
double sm_rms_at(double dbm0);
#define LINE_RMS   sm_rms_at(LINE_DBM0)
#define TONE_AMP   (sm_rms_at(LINE_DBM0) * SQRT2)

/* ---- memory -------------------------------------------------------------- */
void *sm_alloc(size_t n);                   /* zeroed; aborts on failure */
void *sm_realloc(void *p, size_t n);
void *sm_allocn(size_t esz, unsigned long n);   /* n elements; checked against SM_MAX_ALLOC */
#define SM_NEW(T)        ((T *)sm_alloc(sizeof(T)))
#define SM_NEWN(T, n)    ((T *)sm_allocn(sizeof(T), (unsigned long)(n)))
#define SM_FREE(p)       do { if (p) { free(p); (p) = 0; } } while (0)

/* SM_SEG64: no object over one 64 KiB segment, as on every 16-bit x86 build.
 * Automatic where int is 16 bits; -DSM_SEG64=1 elsewhere runs those limits
 * (and the smaller rings sized for them) on a 32-bit host, for testing. */
#ifndef SM_SEG64
#if UINT_MAX <= 65535u
#define SM_SEG64 1
#else
#define SM_SEG64 0
#endif
#endif
#if SM_SEG64
#define SM_MAX_ALLOC 65000u
#else
#define SM_MAX_ALLOC 0x7fffffffu
#endif

/* V.32/V.32bis, V.34 and V.90 need over 600 KB a modem: more than real-mode
 * DOS has.  A 16-bit protected-mode build (a DOS extender: -DSM_DOSX) has it. */
#ifndef SM_HIGH_SPEED
#if SM_SEG64 && !defined(SM_DOSX)
#define SM_HIGH_SPEED 0
#else
#define SM_HIGH_SPEED 1
#endif
#endif

/* Borland C++'s 16-bit pow() (as run under DOSBox, where it was found) drops
 * the fraction of an exponent past 1: pow(2, 3.375) gives 8.  There, sm_pow
 * takes non-integer powers through exp and log; elsewhere it is pow itself. */
#if defined(__BORLANDC__) && !defined(_WIN32)
#define SM_OWN_POW 1
double sm_pow(double x, double y);
#else
#define sm_pow pow
#endif

/* ---- growable arrays (JS arrays used as queues and lists) --------------- */
/* A byte queue: push at the tail, shift from the head. */
typedef struct { u8 *d; i32 head, len, cap; } sm_bq;
void sm_bq_init(sm_bq *q);
void sm_bq_free(sm_bq *q);
void sm_bq_push(sm_bq *q, u8 v);
void sm_bq_pushn(sm_bq *q, const u8 *v, i32 n);
int  sm_bq_shift(sm_bq *q);                  /* -1 when empty */
#define sm_bq_at(q, i) ((q)->d[(q)->head + (i)])
void sm_bq_clear(sm_bq *q);
void sm_bq_truncate(sm_bq *q, i32 n);        /* keep the first n */
void sm_bq_drop(sm_bq *q, i32 n);            /* remove the first n */

/* A list of doubles / floats / ints with push and shift. */
typedef struct { double *d; i32 head, len, cap; } sm_dq;
void   sm_dq_init(sm_dq *q);
void   sm_dq_free(sm_dq *q);
void   sm_dq_push(sm_dq *q, double v);
double sm_dq_shift(sm_dq *q);
#define sm_dq_at(q, i) ((q)->d[(q)->head + (i)])
void   sm_dq_clear(sm_dq *q);
void   sm_dq_drop(sm_dq *q, i32 n);

typedef struct { float *d; i32 head, len, cap; } sm_fq;
void   sm_fq_init(sm_fq *q);
void   sm_fq_free(sm_fq *q);
void   sm_fq_pushn(sm_fq *q, const float *v, i32 n);
#define sm_fq_at(q, i) ((q)->d[(q)->head + (i)])
void   sm_fq_drop(sm_fq *q, i32 n);
void   sm_fq_clear(sm_fq *q);

typedef struct { i32 *d; i32 head, len, cap; } sm_iq;
void   sm_iq_init(sm_iq *q);
void   sm_iq_free(sm_iq *q);
void   sm_iq_push(sm_iq *q, i32 v);
i32    sm_iq_shift(sm_iq *q);
#define sm_iq_at(q, i) ((q)->d[(q)->head + (i)])
void   sm_iq_clear(sm_iq *q);
void   sm_iq_drop(sm_iq *q, i32 n);

/* Start-stop characters waiting to go, kept as octets (not bits) so a large
 * write fits a 16-bit segment: start bit, eight data bits low first, then
 * stop bits to fill a frame of nbits. */
typedef struct { sm_bq q; int pos, nbits; } sm_uart;
void   sm_uart_init(sm_uart *u, int nbits);
void   sm_uart_free(sm_uart *u);
void   sm_uart_clear(sm_uart *u);
void   sm_uart_write(sm_uart *u, const u8 *d, i32 n);
int    sm_uart_next(sm_uart *u);              /* -1 when empty */
i32    sm_uart_bits(const sm_uart *u);         /* bits still to go */

/* ---- logging --------------------------------------------------------------- */
extern int sm_log_level;
void sm_log(int level, const char *tag, const char *fmt, ...);
/* C89 has no variadic macros: callers use sm_log directly, guarded by a cheap
 * level test so a disabled level formats nothing. */
#define LOG_ON(lvl)     ((lvl) <= sm_log_level)

/* ---- the bit link (V.42 over a pump's synchronous bit stream) ---------- */
typedef struct sm_bitlink {
    int  (*next_bit)(void *ctx);
    void (*feed_bit)(void *ctx, int b);
    void *ctx;
} sm_bitlink;

/* ---- protocols ------------------------------------------------------------- */
struct sm_proto;

enum {
    PEV_DATA = 1,      /* bytes received (start-stop framed)              */
    PEV_BIT,           /* one demodulated bit (V.21 for V.8)               */
    PEV_READY,         /* start-up done: bps, remote (-1 unknown,0,1)       */
    PEV_LISTENING,
    PEV_REMOTE,        /* remote carrier detected: rms                      */
    PEV_RETRAIN,       /* V.90: retrain on a fresh instance: why            */
    PEV_RETRAINED,     /* a retrain or renegotiation finished: bps          */
    PEV_FALLBACK       /* V.90 -> V.34: instance, to                         */
};

typedef struct {
    int          type;
    const u8    *buf;
    i32          len;
    int          bit;
    i32          bps;
    int          remote;      /* READY: -1 undefined, 0 false, 1 true */
    double       rms;
    const char  *why;
    struct sm_proto *instance;
    sm_protocol  to;
} sm_pevent;

typedef void (*sm_pevent_fn)(void *ctx, struct sm_proto *src, const sm_pevent *ev);

typedef struct {
    const char *signal;       /* NULL = nothing to name */
    int         phase;
} sm_desc;

/* Tri-state getters return -1 for "undefined" (the JS property absent). */
typedef struct sm_proto_ops {
    void (*destroy)(struct sm_proto *p);
    void (*generate)(struct sm_proto *p, float *out, i32 n);
    void (*receive)(struct sm_proto *p, const float *in, i32 n);
    void (*write)(struct sm_proto *p, const u8 *d, i32 n);
    i32  (*tx_pending)(struct sm_proto *p);              /* -1: none */
    int  (*carrier_detected)(struct sm_proto *p);        /* -1: none */
    int  (*carrier_on)(struct sm_proto *p);              /* -1: none */
    int  (*far_end_idle)(struct sm_proto *p);            /* -1: none */
    int  (*carrying)(struct sm_proto *p);                /* -1: none */
    const char *(*lost)(struct sm_proto *p);             /* NULL: none */
    int  (*describe)(struct sm_proto *p, sm_desc *d);    /* NULL op: none */
    void (*set_bit_link)(struct sm_proto *p, const sm_bitlink *l);
    void (*set_v8_complete)(struct sm_proto *p, int v);
    void (*set_lead_silence)(struct sm_proto *p, double ms);
    i32  (*bps)(struct sm_proto *p);
    double (*round_trip_ms)(struct sm_proto *p);
    void (*resume_from)(struct sm_proto *p, struct sm_proto *old);
    int  (*retrain)(struct sm_proto *p);                 /* NULL: cannot */
    int  (*renegotiate)(struct sm_proto *p, i32 bps);    /* NULL: cannot */
} sm_proto_ops;

typedef struct sm_proto {
    const sm_proto_ops *ops;
    sm_pevent_fn        on_event;
    void               *ev_ctx;
    sm_protocol         id;
    const sm_config    *cfg;
    struct sm_proto    *next_dead;   /* deferred-free list */
    int                 own_flags;   /* the owner's listener bookkeeping */
} sm_proto;

void sm_proto_emit(sm_proto *p, sm_pevent *e);
void sm_proto_emit_data(sm_proto *p, const u8 *buf, i32 n);
void sm_proto_emit_simple(sm_proto *p, int type);
void sm_proto_destroy(sm_proto *p);

/* constructors */
sm_proto *sm_v21_new(sm_role role, const sm_config *cfg);
sm_proto *sm_bell103_new(sm_role role, const sm_config *cfg);
sm_proto *sm_v23_new(sm_role role, const sm_config *cfg);
sm_proto *sm_v22_new(sm_role role, const sm_config *cfg);
sm_proto *sm_v22bis_new(sm_role role, const sm_config *cfg);
sm_proto *sm_v29_new(sm_role role, const sm_config *cfg);
sm_proto *sm_v32_new(sm_role role, const sm_config *cfg);
sm_proto *sm_v32bis_new(sm_role role, const sm_config *cfg);
sm_proto *sm_v34_new(sm_role role, const sm_config *cfg);
sm_proto *sm_v90_new(sm_role role, const sm_config *cfg);
sm_proto *sm_proto_new(sm_protocol id, sm_role role, const sm_config *cfg);

int sm_list_has(const sm_protocol *list, int n, sm_protocol p);

#endif
