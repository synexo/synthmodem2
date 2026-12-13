/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * ecpeer: one V.42 stack (sm_ec) over a bare bit link, driven in lockstep over
 * stdin/stdout so test/js/ecinterop.js can put the JavaScript ErrorControl at
 * the far end.  Also, with "self", runs two C stacks against each other.
 *
 *   ecpeer originate|answer [v44|v42bis|nocomp] [declared] [rtt=MS]
 *   ecpeer self [v44|v42bis|nocomp] [kb=N] [errors=PPM]
 *
 * Input:  'S' + u16 n + n bit octets   20 ms: hear these, send n back
 *         'W' + u16 len + bytes        payload to send
 *         'Q'
 * Output per step: n bit octets, then "EV ..." lines and "END".
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "ec.h"
#ifdef _WIN32
#include <io.h>
#include <fcntl.h>
#endif

typedef struct { sm_proto base; const sm_bitlink *link; } fakepump;
static void fp_set(sm_proto *p, const sm_bitlink *l) { ((fakepump *)p)->link = l; }
static sm_proto_ops fp_ops;

static char evbuf[200000]; static long evlen;
static void addev(const char *s) { long n = (long)strlen(s); if (evlen + n + 1 < (long)sizeof evbuf) { memcpy(evbuf + evlen, s, (size_t)n); evlen += n; evbuf[evlen++] = '\n'; } }

typedef struct { int id; unsigned char *rx; long nrx, cap; int settled; char how[64]; } sink;
static void on_data(void *ctx, const u8 *b, i32 n)
{
    sink *k = (sink *)ctx;
    if (k->nrx + n > k->cap) { k->cap = (k->nrx + n) * 2 + 1024; k->rx = (unsigned char *)realloc(k->rx, (size_t)k->cap); }
    memcpy(k->rx + k->nrx, b, (size_t)n); k->nrx += n;
    if (k->id == 0) {
        static char line[2100]; i32 o, i;
        for (o = 0; o < n; o += 1000) {
            i32 m = n - o < 1000 ? n - o : 1000;
            strcpy(line, "EV data ");
            for (i = 0; i < m; i++) sprintf(line + 8 + 2 * i, "%02x", b[o + i]);
            addev(line);
        }
    }
}
static void on_settled(void *ctx, const char *ec, const char *comp)
{
    sink *k = (sink *)ctx; char line[96];
    k->settled = 1; sprintf(k->how, "%s %s", ec, comp ? comp : "-");
    if (k->id == 0) { sprintf(line, "EV settled %s", k->how); addev(line); }
}

static sm_compression parse_comp(int argc, char **argv, int from)
{
    int i; sm_compression c = SM_COMP_BOTH;
    for (i = from; i < argc; i++) {
        if (!strcmp(argv[i], "v44")) c = SM_COMP_V44;
        else if (!strcmp(argv[i], "v42bis")) c = SM_COMP_V42BIS;
        else if (!strcmp(argv[i], "nocomp")) c = SM_COMP_NONE;
    }
    return c;
}

static unsigned long rng = 1;
static unsigned rnd(void) { rng = rng * 1103515245UL + 12345UL; return (unsigned)((rng >> 16) & 0x7fff); }

static void fill(unsigned char *b, long n, int text)
{
    static const char *words[] = { "the ", "modem ", "line ", "carrier ", "data ", "train ", "V.42 ", "\r\n" };
    long i = 0;
    while (i < n) {
        if (text) { const char *w = words[rnd() % 8]; while (*w && i < n) b[i++] = (unsigned char)*w++; }
        else b[i++] = (unsigned char)rnd();
    }
}

static int self_test(int argc, char **argv)
{
    fakepump pa, pb; sink ka, kb; sm_ec_events ea, eb; sm_ec *a, *b;
    long kbytes = 8, ppm = 0, step, i; int ok;
    unsigned char *sa, *sb; long na, nb;
    sm_compression c = parse_comp(argc, argv, 2);
    for (i = 2; i < argc; i++) {
        if (!strncmp(argv[i], "kb=", 3)) kbytes = atol(argv[i] + 3);
        if (!strncmp(argv[i], "errors=", 7)) ppm = atol(argv[i] + 7);
    }
    memset(&pa, 0, sizeof pa); memset(&pb, 0, sizeof pb); memset(&ka, 0, sizeof ka); memset(&kb, 0, sizeof kb);
    ka.id = 1; kb.id = 2;
    pa.base.ops = pb.base.ops = &fp_ops;
    ea.on_data = eb.on_data = on_data; ea.on_settled = eb.on_settled = on_settled; ea.ctx = &ka; eb.ctx = &kb;
    a = sm_ec_new(SM_ORIGINATE, &pa.base, 9600, c, 0, 0, 0, &ea);
    b = sm_ec_new(SM_ANSWER, &pb.base, 9600, c, 0, 0, 0, &eb);
    na = nb = kbytes * 1024;
    sa = (unsigned char *)malloc((size_t)na); sb = (unsigned char *)malloc((size_t)nb);
    fill(sa, na / 2, 1); fill(sa + na / 2, na - na / 2, 0); fill(sb, nb, 1);
    for (step = 0; step < 50L * 600; step++) {
        for (i = 0; i < 192; i++) {          /* 9600 bit/s */
            int x = pa.link->next_bit(pa.link->ctx), y = pb.link->next_bit(pb.link->ctx);
            if (ppm && (long)(rnd() % 10000) * 100 < ppm) x ^= 1;
            if (ppm && (long)(rnd() % 10000) * 100 < ppm) y ^= 1;
            pb.link->feed_bit(pb.link->ctx, x); pa.link->feed_bit(pa.link->ctx, y);
        }
        sm_ec_tick(a, 20); sm_ec_tick(b, 20);
        if (step == 10) { sm_ec_write(a, sa, (i32)na); sm_ec_write(b, sb, (i32)nb); }
        if (kb.nrx >= na && ka.nrx >= nb) break;
    }
    ok = kb.nrx == na && ka.nrx == nb && !memcmp(kb.rx, sa, (size_t)na) && !memcmp(ka.rx, sb, (size_t)nb);
    printf("EC self %s: A[%s] B[%s] a->b %ld/%ld b->a %ld/%ld in %.2fs\n", ok ? "PASS" : "FAIL",
           ka.how, kb.how, kb.nrx, na, ka.nrx, nb, step / 50.0);
    sm_ec_free(a); sm_ec_free(b);
    return ok ? 0 : 1;
}

static int readn(void *p, size_t n) { return fread(p, 1, n, stdin) == n; }

int main(int argc, char **argv)
{
    fakepump pump; sink k; sm_ec_events ev; sm_ec *ec;
    int i, declared = 0; double rtt = 0;
    fp_ops.set_bit_link = fp_set;
    if (argc < 2) { fprintf(stderr, "usage: ecpeer originate|answer|self [opts]\n"); return 2; }
    if (!strcmp(argv[1], "self")) return self_test(argc, argv);
    for (i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "declared")) declared = 1;
        if (!strncmp(argv[i], "rtt=", 4)) rtt = atof(argv[i] + 4);
    }
#ifdef _WIN32
    _setmode(_fileno(stdin), _O_BINARY);   /* lockstep records are binary */
    _setmode(_fileno(stdout), _O_BINARY);
#endif
    memset(&pump, 0, sizeof pump); memset(&k, 0, sizeof k);
    pump.base.ops = &fp_ops;
    ev.on_data = on_data; ev.on_settled = on_settled; ev.ctx = &k;
    ec = sm_ec_new(!strcmp(argv[1], "answer") ? SM_ANSWER : SM_ORIGINATE, &pump.base, 9600,
                   parse_comp(argc, argv, 2), declared, 0, rtt, &ev);
    for (;;) {
        int t = getc(stdin);
        if (t == EOF || t == 'Q') break;
        if (t == 'S') {
            unsigned char lb[2], in[4096], out[4096]; unsigned n, j;
            if (!readn(lb, 2)) break;
            n = lb[0] | (lb[1] << 8);
            if (n && !readn(in, n)) break;
            evlen = 0;
            for (j = 0; j < n; j++) out[j] = (unsigned char)pump.link->next_bit(pump.link->ctx);
            for (j = 0; j < n; j++) pump.link->feed_bit(pump.link->ctx, in[j]);
            sm_ec_tick(ec, 20);
            fwrite(out, 1, n, stdout);
            fwrite(evbuf, 1, (size_t)evlen, stdout);
            fputs("END\n", stdout); fflush(stdout);
        } else if (t == 'W') {
            unsigned char lb[2]; static unsigned char buf[65536]; unsigned len;
            if (!readn(lb, 2)) break;
            len = lb[0] | (lb[1] << 8);
            if (len && !readn(buf, len)) break;
            sm_ec_write(ec, buf, (i32)len);
        }
    }
    sm_ec_free(ec);
    return 0;
}
