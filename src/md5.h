/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * MD5 (RFC 1321), for SIP digest authentication only.
 */
#ifndef SM2_MD5_H
#define SM2_MD5_H

#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint32_t a, b, c, d;
    uint64_t len;
    unsigned char buf[64];
} sm2_md5;

void sm2_md5_init(sm2_md5 *m);
void sm2_md5_add(sm2_md5 *m, const void *d, size_t n);
void sm2_md5_done(sm2_md5 *m, unsigned char out[16]);
/* The digest of text as 32 lower-case hex digits. */
void sm2_md5_hex(const char *text, char out[33]);

#endif
