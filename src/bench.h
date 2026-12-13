/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The load benchmark (synthmodem2 --bench): how many modem calls one CPU
 * core carries in real time.  It places calls from modem ports to the echo
 * service, so each call is two emulated modems, keeps data flowing both
 * ways once they connect, and times a stretch of line time in virtual time.
 */
#ifndef SM2_BENCH_H
#define SM2_BENCH_H

#include <stdio.h>

typedef struct {
    int calls;               /* at once (1 to 256) */
    char mod[16];            /* +MS modulation the ports ask for: V22B, V32B, V34 ... */
    int secs;                /* seconds of line time to time, once all are up */
} sm2_bench_opts;

/* "CALLS[,MOD[,SECONDS]]", e.g. "16,V34,20"; NULL or "" for the defaults
 * (8 calls, V32B, 20 s).  0, or -1 with why in err. */
int sm2_bench_parse(const char *s, sm2_bench_opts *o, char *err, int errlen);
/* Run it and print the result to out.  0 when every call connected and
 * carried its data. */
int sm2_bench_run(const sm2_bench_opts *o, FILE *out);

#endif
