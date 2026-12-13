/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * V.42 in the modem (ErrorControl.js): the error-control stack run over a data
 * pump's synchronous bit stream.  The stack itself is a port of BinModem's
 * crates/ec (see NOTICE and ec_*.c).
 */
#ifndef SM_EC_H
#define SM_EC_H
#include "smcore.h"

typedef struct sm_ec sm_ec;

typedef struct {
    void (*on_data)(void *ctx, const u8 *buf, i32 n);
    void (*on_settled)(void *ctx, const char *ec, const char *compression);
    void *ctx;
} sm_ec_events;

sm_ec *sm_ec_new(sm_role role, sm_proto *pump, i32 bps, sm_compression comp,
                 int declared_lapm, double far_late_ms, double round_trip_ms,
                 const sm_ec_events *ev);
void   sm_ec_free(sm_ec *ec);
void   sm_ec_relink(sm_ec *ec, sm_proto *pump);
void   sm_ec_heard(sm_ec *ec, const u8 *buf, i32 n);
void   sm_ec_tick(sm_ec *ec, double ms);
void   sm_ec_write(sm_ec *ec, const u8 *d, i32 n);
i32    sm_ec_tx_pending(sm_ec *ec);
const char *sm_ec_stage(sm_ec *ec);
int    sm_ec_settled(sm_ec *ec);

#endif
