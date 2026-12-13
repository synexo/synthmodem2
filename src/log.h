/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Logging to stderr, shared with libsynthmodem's logger so both read alike.
 * Levels are the library's: SM_LOG_ERROR .. SM_LOG_TRACE.
 */
#ifndef SM2_LOG_H
#define SM2_LOG_H

#include "synthmdm.h"

void sm2_log_init(int level);        /* also installs the library's logger */
int  sm2_log_level(void);
int  sm2_log_level_from_name(const char *name);   /* -1 if unknown */
void sm2_log(int level, const char *tag, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

#define LOGE(tag, ...) sm2_log(SM_LOG_ERROR, tag, __VA_ARGS__)
#define LOGW(tag, ...) sm2_log(SM_LOG_WARN, tag, __VA_ARGS__)
#define LOGI(tag, ...) sm2_log(SM_LOG_INFO, tag, __VA_ARGS__)
#define LOGD(tag, ...) sm2_log(SM_LOG_DEBUG, tag, __VA_ARGS__)

#endif
