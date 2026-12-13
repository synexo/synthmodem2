/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 */
#include <stdio.h>
#include <stdarg.h>
#include "smcore.h"

double sm_jsround(double x) { return floor(x + 0.5); }

i32 sm_toi32(double x)
{
    double t;
    if (x != x || x > 1e300 || x < -1e300) return 0;
    t = x < 0 ? ceil(x) : floor(x);
    t = fmod(t, 4294967296.0);
    if (t < 0) t += 4294967296.0;
    if (t >= 2147483648.0) t -= 4294967296.0;
    return (i32)t;
}
/* V8's Math.hypot: scaled by the larger, Kahan-summed, so a threshold test
 * lands on the same side as the JavaScript's to the last bit. */
double sm_hypot(double a, double b)
{
    double max, n, sum, comp, summand, pre;
    a = fabs(a); b = fabs(b);
    if (a != a || b != b) return (a > 1e308 || b > 1e308) ? HUGE_VAL : a + b;
    max = a > b ? a : b;
    if (max > 1.79e308) return HUGE_VAL;
    if (max == 0) return 0;
    n = a / max; summand = n * n; sum = summand; comp = 0;
    n = b / max; summand = n * n - comp; pre = sum + summand;
    comp = (pre - sum) - summand; sum = pre;
    return sqrt(sum) * max;
}
double sm_sign(double x) { return x > 0 ? 1.0 : (x < 0 ? -1.0 : x); }
i32 sm_imod(i32 a, i32 m) { return a % m; }
i32 sm_pmod(i32 a, i32 m) { i32 r = a % m; return r < 0 ? r + m : r; }
#ifdef SM_OWN_POW
double sm_pow(double x, double y)
{
    if (y == floor(y) || x <= 0) return pow(x, y);   /* whole powers come out right */
    return exp(y * log(x));
}
#endif

double sm_db_gain(double db) { return sm_pow(10.0, db / 20.0); }
double sm_rms_at(double dbm0) { return SQRT1_2 * sm_pow(10.0, (dbm0 - FULL_SCALE_DBM0) / 20.0); }

double sm_rms(const float *x, i32 n)
{
    double s = 0; i32 i;
    for (i = 0; i < n; i++) s += (double)x[i] * x[i];
    return sqrt(s / n);
}

double sm_goertzel(const float *x, i32 n, double freq)
{
    double k = sm_jsround(n * freq / SR);
    double omega = TWO_PI * k / n;
    double coeff = 2 * cos(omega);
    double s1 = 0, s2 = 0, s; i32 i;
    for (i = 0; i < n; i++) { s = x[i] + coeff * s1 - s2; s2 = s1; s1 = s; }
    return sqrt(s1 * s1 + s2 * s2 - coeff * s1 * s2) / n;
}

void *sm_alloc(size_t n)
{
    void *p;
    if (n == 0) n = 1;
    if (n > SM_MAX_ALLOC) {
        fprintf(stderr, "synthmodem: %lu bytes is over one allocation\n", (unsigned long)n);
        abort();
    }
    p = calloc(1, n);
    if (!p) { fprintf(stderr, "synthmodem: out of memory (%lu)\n", (unsigned long)n); abort(); }
    return p;
}

void *sm_allocn(size_t esz, unsigned long n)
{
    /* computed in unsigned long: on 16-bit, esz * n in size_t would wrap to a small block */
    if ((unsigned long)esz * n > SM_MAX_ALLOC || (n && (unsigned long)esz * n / n != esz)) {
        fprintf(stderr, "synthmodem: %lu x %lu bytes is over one allocation (%lu)\n",
                n, (unsigned long)esz, (unsigned long)SM_MAX_ALLOC);
        abort();
    }
    return sm_alloc((size_t)(esz * n));
}

void *sm_realloc(void *p, size_t n)
{
    void *q;
    if (n > SM_MAX_ALLOC) {
        fprintf(stderr, "synthmodem: %lu bytes is over one allocation\n", (unsigned long)n);
        abort();
    }
    q = realloc(p, n ? n : 1);
    if (!q) { fprintf(stderr, "synthmodem: out of memory (%lu)\n", (unsigned long)n); abort(); }
    return q;
}

/* Grow a head/len/cap queue of `esz`-byte elements so one more fits: compacts
 * first, then doubles, never past one segment. */
static void *qgrow(void *d, i32 *head, i32 len, i32 *cap, size_t esz, i32 need)
{
    i32 nc;
    if (*head + len + need <= *cap) return d;
    if (*head > 0) {
        memmove(d, (char *)d + (size_t)*head * esz, (size_t)len * esz);
        *head = 0;
        if (len + need <= *cap) return d;
    }
    nc = *cap ? *cap : 16;
    while (nc < len + need) nc *= 2;
    if ((u32)nc * esz > SM_MAX_ALLOC) {
        nc = (i32)(SM_MAX_ALLOC / esz);
        if (nc < len + need) { fprintf(stderr, "synthmodem: queue overflow\n"); abort(); }
    }
    d = sm_realloc(d, (size_t)nc * esz);
    *cap = nc;
    return d;
}

void sm_bq_init(sm_bq *q) { q->d = 0; q->head = q->len = q->cap = 0; }
void sm_bq_free(sm_bq *q) { SM_FREE(q->d); q->head = q->len = q->cap = 0; }
void sm_bq_push(sm_bq *q, u8 v)
{
    q->d = (u8 *)qgrow(q->d, &q->head, q->len, &q->cap, 1, 1);
    q->d[q->head + q->len++] = v;
}
void sm_bq_pushn(sm_bq *q, const u8 *v, i32 n)
{
    if (n <= 0) return;
    q->d = (u8 *)qgrow(q->d, &q->head, q->len, &q->cap, 1, n);
    memcpy(q->d + q->head + q->len, v, (size_t)n);
    q->len += n;
}
int sm_bq_shift(sm_bq *q)
{
    int v;
    if (q->len <= 0) return -1;
    v = q->d[q->head++]; q->len--;
    if (!q->len) q->head = 0;
    return v;
}
void sm_bq_clear(sm_bq *q) { q->head = q->len = 0; }
void sm_bq_truncate(sm_bq *q, i32 n) { if (n < q->len) q->len = n < 0 ? 0 : n; }
void sm_bq_drop(sm_bq *q, i32 n)
{
    if (n >= q->len) { q->head = q->len = 0; return; }
    q->head += n; q->len -= n;
}

void sm_dq_init(sm_dq *q) { q->d = 0; q->head = q->len = q->cap = 0; }
void sm_dq_free(sm_dq *q) { SM_FREE(q->d); q->head = q->len = q->cap = 0; }
void sm_dq_push(sm_dq *q, double v)
{
    q->d = (double *)qgrow(q->d, &q->head, q->len, &q->cap, sizeof(double), 1);
    q->d[q->head + q->len++] = v;
}
double sm_dq_shift(sm_dq *q)
{
    double v;
    if (q->len <= 0) return 0;
    v = q->d[q->head++]; q->len--;
    if (!q->len) q->head = 0;
    return v;
}
void sm_dq_clear(sm_dq *q) { q->head = q->len = 0; }
void sm_dq_drop(sm_dq *q, i32 n)
{
    if (n >= q->len) { q->head = q->len = 0; return; }
    q->head += n; q->len -= n;
}

void sm_fq_init(sm_fq *q) { q->d = 0; q->head = q->len = q->cap = 0; }
void sm_fq_free(sm_fq *q) { SM_FREE(q->d); q->head = q->len = q->cap = 0; }
void sm_fq_pushn(sm_fq *q, const float *v, i32 n)
{
    if (n <= 0) return;
    q->d = (float *)qgrow(q->d, &q->head, q->len, &q->cap, sizeof(float), n);
    memcpy(q->d + q->head + q->len, v, (size_t)n * sizeof(float));
    q->len += n;
}
void sm_fq_drop(sm_fq *q, i32 n)
{
    if (n >= q->len) { q->head = q->len = 0; return; }
    q->head += n; q->len -= n;
}
void sm_fq_clear(sm_fq *q) { q->head = q->len = 0; }

void sm_iq_init(sm_iq *q) { q->d = 0; q->head = q->len = q->cap = 0; }
void sm_iq_free(sm_iq *q) { SM_FREE(q->d); q->head = q->len = q->cap = 0; }
void sm_iq_push(sm_iq *q, i32 v)
{
    q->d = (i32 *)qgrow(q->d, &q->head, q->len, &q->cap, sizeof(i32), 1);
    q->d[q->head + q->len++] = v;
}
i32 sm_iq_shift(sm_iq *q)
{
    i32 v;
    if (q->len <= 0) return 0;
    v = q->d[q->head++]; q->len--;
    if (!q->len) q->head = 0;
    return v;
}
void sm_iq_clear(sm_iq *q) { q->head = q->len = 0; }
void sm_iq_drop(sm_iq *q, i32 n)
{
    if (n >= q->len) { q->head = q->len = 0; return; }
    q->head += n; q->len -= n;
}

/* ---- logging ---------------------------------------------------------------- */
int sm_log_level = SM_LOG_WARN;
static sm_log_fn log_fn = 0;
static void *log_ctx = 0;

void sm_set_logger(sm_log_fn fn, void *ctx, int level)
{
    log_fn = fn; log_ctx = ctx; sm_log_level = level;
}

void sm_log(int level, const char *tag, const char *fmt, ...)
{
    char buf[256];
    va_list ap;
    if (level > sm_log_level) return;
    va_start(ap, fmt);
    vsprintf(buf, fmt, ap);   /* every format here is bounded well under 256 */
    va_end(ap);
    if (log_fn) log_fn(log_ctx, level, tag, buf);
    else {
        static const char *names[] = { "ERROR", "WARN", "INFO", "DEBUG", "TRACE" };
        fprintf(stderr, "[%s] [%s] %s\n", names[level < 0 ? 0 : level > 4 ? 4 : level], tag, buf);
    }
}

/* ---- protocols ------------------------------------------------------------------ */
void sm_proto_emit(sm_proto *p, sm_pevent *e)
{
    if (p->on_event) p->on_event(p->ev_ctx, p, e);
}

void sm_proto_emit_data(sm_proto *p, const u8 *buf, i32 n)
{
    sm_pevent e;
    memset(&e, 0, sizeof e);
    e.type = PEV_DATA; e.buf = buf; e.len = n;
    sm_proto_emit(p, &e);
}

void sm_proto_emit_simple(sm_proto *p, int type)
{
    sm_pevent e;
    memset(&e, 0, sizeof e);
    e.type = type; e.remote = -1;
    sm_proto_emit(p, &e);
}

void sm_proto_destroy(sm_proto *p)
{
    if (p && p->ops && p->ops->destroy) p->ops->destroy(p);
}

int sm_list_has(const sm_protocol *list, int n, sm_protocol p)
{
    int i;
    for (i = 0; i < n; i++) if (list[i] == p) return 1;
    return 0;
}

static const char *const PNAMES[SM_NPROTO] = {
    "V21", "Bell103", "V22", "V22bis", "V23", "V29", "V32", "V32bis", "V34", "V90"
};

const char *sm_protocol_name(sm_protocol p)
{
    return (p >= 0 && p < SM_NPROTO) ? PNAMES[p] : "none";
}

sm_protocol sm_protocol_from_name(const char *name)
{
    int i, k;
    for (i = 0; i < SM_NPROTO; i++) {
        const char *a = PNAMES[i];
        for (k = 0; a[k] && name[k]; k++) {
            int x = a[k], y = name[k];
            if (x >= 'A' && x <= 'Z') x += 32;
            if (y >= 'A' && y <= 'Z') y += 32;
            if (x != y) break;
        }
        if (!a[k] && !name[k]) return (sm_protocol)i;
    }
    return SM_NONE;
}

const char *sm_version(void) { return "libsynthmodem 1.0"; }

void sm_uart_init(sm_uart *u, int nbits) { sm_bq_init(&u->q); u->pos = 0; u->nbits = nbits; }
void sm_uart_free(sm_uart *u) { sm_bq_free(&u->q); u->pos = 0; }
void sm_uart_clear(sm_uart *u) { sm_bq_clear(&u->q); u->pos = 0; }
void sm_uart_write(sm_uart *u, const u8 *d, i32 n) { sm_bq_pushn(&u->q, d, n); }
int sm_uart_next(sm_uart *u)
{
    int b;
    if (!u->q.len) return -1;
    b = u->pos == 0 ? 0 : u->pos <= 8 ? (sm_bq_at(&u->q, 0) >> (u->pos - 1)) & 1 : 1;
    if (++u->pos >= u->nbits) { u->pos = 0; sm_bq_shift(&u->q); }
    return b;
}
i32 sm_uart_bits(const sm_uart *u) { return u->q.len * u->nbits - u->pos; }
