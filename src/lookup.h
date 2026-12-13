/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Name lookups that do not stop the loop.  A lookup can take seconds, and
 * every call in progress runs on the loop's thread, so the system's
 * resolver runs on a thread of its own and its answer comes back through a
 * socket pair the loop watches.  The thread touches nothing of the loop's.
 *
 * In virtual time a lookup holds the clock (sm2_loop_hold), as a TCP
 * connect does, so a caller does not give up before the answer could come.
 */
#ifndef SM2_LOOKUP_H
#define SM2_LOOKUP_H

#include "loop.h"

typedef struct sm2_lookup sm2_lookup;

/* ok: the name has an IPv4 address, ip (host byte order). */
typedef void (*sm2_lookup_fn)(void *ctx, int ok, unsigned long ip);

/* NULL when no thread could be started; fn is then never called. */
sm2_lookup *sm2_lookup_start(sm2_loop *loop, const char *name, sm2_lookup_fn fn, void *ctx);
/* Not interested any more: fn will not be called.  Not from inside fn. */
void        sm2_lookup_cancel(sm2_lookup *k);

#endif
