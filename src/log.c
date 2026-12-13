/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Logging (see log.h).
 */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "log.h"
#include "plat.h"

static int g_level = SM_LOG_INFO;
static long long g_start;

static const char *const NAMES[] = { "error", "warn", "info", "debug", "trace" };

static void emit(int level, const char *tag, const char *msg)
{
    long long t = sm2_now_ms() - g_start;
    if (level > g_level) return;
    if (level < 0) level = 0;
    if (level > SM_LOG_TRACE) level = SM_LOG_TRACE;
    fprintf(stderr, "%6lld.%03lld %-5s %-8s %s\n", t / 1000, t % 1000, NAMES[level],
            tag ? tag : "", msg);
    fflush(stderr);
}

static void from_library(void *ctx, int level, const char *tag, const char *msg)
{
    (void)ctx;
    emit(level, tag, msg);
}

void sm2_log_init(int level)
{
    g_level = level;
    g_start = sm2_now_ms();
    sm_set_logger(from_library, NULL, level);
}

int sm2_log_level(void) { return g_level; }

int sm2_log_level_from_name(const char *name)
{
    int i;
    for (i = 0; i <= SM_LOG_TRACE; i++)
        if (strcmp(name, NAMES[i]) == 0) return i;
    return -1;
}

void sm2_log(int level, const char *tag, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    if (level > g_level) return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    emit(level, tag, buf);
}
