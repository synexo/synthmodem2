/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Full-stack in-process regression (after tools/tests/dsptest2.js): two modems
 * wired audio to audio, the answerer playing a line-buffered echo BBS.  The run
 * is lockstep and in simulated time, so it is deterministic and fast.
 *
 *   smtest [-v] [-n noise_dbm0] [-l loss_db] [-2] [-nov8] [-noec] PROTO|all [seconds]
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "synthmdm.h"
/* Borland's 16-bit pow() drops an exponent's fraction past 1 (see smcore.h) */
#if defined(__BORLANDC__) && !defined(_WIN32)
#define POW(x, y) exp((y) * log(x))
#else
#define POW pow
#endif

#if defined(__BORLANDC__) && !defined(_WIN32)
unsigned _stklen = 16384U;     /* Borland's 4 KB default is less than the modem's deepest calls */
#endif

typedef struct {
    sm_modem *m;
    int up;
    char rx[8192]; int nrx;
    char line[256]; int nline;
    int is_bbs;
    char how[96];
} end_t;

static const char BANNER[] =
    "\x1b[2J\x1b[H  +======================================+\r\n"
    "  |  SYNTHLINK TEST BBS                  |\r\n"
    "  +======================================+\r\n"
    "Type anything; I echo it.\r\nBBS> ";

static unsigned long rng = 12345;
static unsigned rnd(void) { rng = rng * 1103515245UL + 12345UL; return (unsigned)((rng >> 16) & 0x7fff); }
static double gauss(void)
{
    double u1 = (rnd() + 1.0) / 32769.0, u2 = (rnd() + 1.0) / 32769.0;
    return sqrt(-2 * log(u1)) * cos(6.283185307179586 * u2);
}

static void cb(void *ctx, const sm_modem_event *e)
{
    end_t *t = (end_t *)ctx;
    sm_i32 i;
    switch (e->type) {
    case SM_EVT_CONNECTED:
        t->up = 1;
        sprintf(t->how, "%s %ld %s%s%s", sm_protocol_name(e->info->protocol), (long)e->info->bps,
                e->info->error_control, e->info->compression ? "/" : "",
                e->info->compression ? e->info->compression : "");
        if (t->is_bbs) sm_modem_write(t->m, (const sm_u8 *)BANNER, (sm_i32)strlen(BANNER));
        break;
    case SM_EVT_DATA:
        for (i = 0; i < e->len; i++) {
            int b = e->data[i];
            if (t->nrx < (int)sizeof t->rx - 1) t->rx[t->nrx++] = (char)b;
            if (t->is_bbs) {
                if (b == 13 || b == 10) {
                    char out[400];
                    t->line[t->nline] = 0;
                    sprintf(out, "\r\nyou said: %s\r\nBBS> ", t->line);
                    t->nline = 0;
                    sm_modem_write(t->m, (const sm_u8 *)out, (sm_i32)strlen(out));
                } else if (b >= 32 && t->nline < 200) t->line[t->nline++] = (char)b;
            }
        }
        break;
    case SM_EVT_FAILED:
        fprintf(stderr, "  [%s] handshake failed: %s\n", t->is_bbs ? "answer" : "originate", e->reason);
        break;
    case SM_EVT_CARRIER_LOST:
        fprintf(stderr, "  [%s] carrier lost: %s\n", t->is_bbs ? "answer" : "originate", e->reason);
        break;
    default: break;
    }
}

static int has(const end_t *t, const char *s)
{
    int n = (int)strlen(s), i;
    for (i = 0; i + n <= t->nrx; i++) if (!memcmp(t->rx + i, s, (size_t)n)) return 1;
    return 0;
}

static double budget(sm_protocol p)
{
    switch (p) {
    case SM_BELL103: case SM_V21: return 25;
    case SM_V23: case SM_V22: case SM_V22BIS: return 15;
    case SM_V32: case SM_V32BIS: return 24;
    case SM_V34: return 22;
    case SM_V90: return 20;
    default: return 15;
    }
}

static int noise_on = 0, nov8 = 0, noec = 0, twowire = 0;
static double noise_amp = 0, loss = 1;

static void deliver(sm_modem *dst, const float *f, int n)
{
    float tmp[160];
    int o = 0, i;
    for (i = 0; i < n; i++) {
        double v = f[i] * loss;
        if (noise_on) v += noise_amp * gauss();
        tmp[i] = (float)v;
    }
    while (o < n) {
        int k = 1 + (int)(rnd() % 60);
        if (o + k > n) k = n - o;
        sm_modem_rx(dst, tmp + o, k);
        o += k;
    }
}

static int run(sm_protocol p, double secs)
{
    sm_config c;
    static end_t A, B;        /* 17 KB: too much for a 16-bit stack */
    float fa[160], fb[160];
    long blocks = (long)(secs * 50), b;
    long typed_at = -1, t_up = -1;
    int ok = 0;
    memset(&A, 0, sizeof A); memset(&B, 0, sizeof B);
    rng = 12345;   /* each call cut the same way, alone or after others */
    sm_config_default(&c, p);
    if (nov8) c.enable_v8 = 0;
    if (noec) c.ec_enabled = 0;
    if (twowire) c.two_wire.enabled = 1;
    A.m = sm_modem_new(SM_ORIGINATE, &c, cb, &A);
    B.m = sm_modem_new(SM_ANSWER, &c, cb, &B); B.is_bbs = 1;
    sm_modem_start(A.m, 0); sm_modem_start(B.m, 0);
    for (b = 0; b < blocks; b++) {
        sm_modem_tx(A.m, fa, 160);
        sm_modem_tx(B.m, fb, 160);
        deliver(B.m, fa, 160);
        deliver(A.m, fb, 160);
        if (A.up && B.up && typed_at < 0) { typed_at = b + 60; t_up = b; }
        if (typed_at >= 0 && b == typed_at) sm_modem_write(A.m, (const sm_u8 *)"hi\r", 3);
        if (has(&A, "SYNTHLINK TEST BBS") && has(&A, "you said: hi")) { ok = 1; break; }
    }
    printf("RESULT(%s): %s  connect[A=%d B=%d] banner=%d echo=%d rx=%dB %.2fs up@%.2fs  A:%s B:%s\n",
           sm_protocol_name(p), ok ? "PASS" : "FAIL", A.up, B.up, has(&A, "SYNTHLINK TEST BBS"),
           has(&A, "you said: hi"), A.nrx, b / 50.0, t_up / 50.0, A.how, B.how);
    sm_modem_free(A.m); sm_modem_free(B.m);
    return ok;
}

static void logger(void *ctx, int level, const char *tag, const char *msg)
{
    (void)ctx;
    printf("  %d [%s] %s\n", level, tag, msg);   /* stdout: DOS cannot redirect stderr */
    fflush(stdout);
}

int main(int argc, char **argv)
{
    int i, fails = 0, verbose = 0;
    const char *which = "V21";
    double secs = 0;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        else if (!strcmp(argv[i], "-vv")) verbose = 2;
        else if (!strcmp(argv[i], "-n") && i + 1 < argc) {
            noise_on = 1; noise_amp = 0.7071 * POW(10, (atof(argv[++i]) - 3.17) / 20);
        } else if (!strcmp(argv[i], "-l") && i + 1 < argc) loss = POW(10, -atof(argv[++i]) / 20);
        else if (!strcmp(argv[i], "-nov8")) nov8 = 1;
        else if (!strcmp(argv[i], "-noec")) noec = 1;
        else if (!strcmp(argv[i], "-2")) twowire = 1;
        else if (argv[i][0] >= '0' && argv[i][0] <= '9') secs = atof(argv[i]);
        else which = argv[i];
    }
    sm_set_logger(verbose ? logger : 0, 0, verbose == 2 ? SM_LOG_DEBUG : verbose ? SM_LOG_INFO : SM_LOG_ERROR);
    if (!strcmp(which, "all")) {
        static const sm_protocol all[] = { SM_V21, SM_BELL103, SM_V22, SM_V22BIS, SM_V23, SM_V29, SM_V32, SM_V32BIS, SM_V34, SM_V90 };
        for (i = 0; i < 10; i++) if (sm_protocol_available(all[i]) && !run(all[i], secs ? secs : budget(all[i]))) fails++;
    } else {
        sm_protocol p = sm_protocol_from_name(which);
        if (p == SM_NONE) { fprintf(stderr, "unknown protocol %s\n", which); return 2; }
        if (!run(p, secs ? secs : budget(p))) fails++;
    }
    return fails ? 1 : 0;
}
