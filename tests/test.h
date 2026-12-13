/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A minimal test harness: CHECK records failures, the exit code reports them.
 */
#ifndef SM2_TEST_H
#define SM2_TEST_H
#include <stdio.h>

static int g_failures;

#define CHECK(cond) do { if (!(cond)) { \
    fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); g_failures++; } } while (0)

#define TEST_DONE() (g_failures ? (fprintf(stderr, "%d failure(s)\n", g_failures), 1) \
                                : (printf("all passed\n"), 0))
#endif
