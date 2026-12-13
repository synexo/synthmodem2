/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * loopback: two modems in one process, wired back to back.  A calls, B
 * answers; once connected A sends a line and B echoes it.  The smallest
 * complete use of the sm_modem API.
 *
 *   loopback [PROTO]        PROTO: V21 Bell103 V22 V22bis V23 V29 V32 V32bis V34 V90
 */
#include <stdio.h>
#include <string.h>
#include "synthmdm.h"

typedef struct { const char *name; sm_modem *m; int up; char got[256]; int ngot; } end;

static void on_event(void *ctx, const sm_modem_event *e)
{
    end *x = (end *)ctx;
    switch (e->type) {
    case SM_EVT_CONNECTED:
        printf("%s: CONNECT %ld %s %s/%s\n", x->name, (long)e->info->bps, sm_protocol_name(e->info->protocol),
               e->info->error_control, e->info->compression ? e->info->compression : "-");
        x->up = 1;
        break;
    case SM_EVT_DATA:
        if (x->ngot + e->len < (sm_i32)sizeof x->got) { memcpy(x->got + x->ngot, e->data, (size_t)e->len); x->ngot += (int)e->len; }
        if (!strcmp(x->name, "B")) sm_modem_write(x->m, e->data, e->len);   /* echo: writing from a callback is allowed */
        break;
    case SM_EVT_FAILED: case SM_EVT_CARRIER_LOST:
        printf("%s: %s (%s)\n", x->name, e->type == SM_EVT_FAILED ? "failed" : "carrier lost", e->reason ? e->reason : "");
        break;
    default: break;
    }
}

int main(int argc, char **argv)
{
    static const char msg[] = "hello over the line\r\n";
    static end A, B;
    sm_protocol p = sm_protocol_from_name(argc > 1 ? argv[1] : "V34");
    sm_config cfg;
    float a2b[SM_BLOCK], b2a[SM_BLOCK];
    long blk, sent = -1;
    if (p == SM_NONE || !sm_protocol_available(p)) { fprintf(stderr, "protocol not available\n"); return 2; }

    A.name = "A"; B.name = "B";
    sm_config_default(&cfg, p);
    A.m = sm_modem_new(SM_ORIGINATE, &cfg, on_event, &A);
    B.m = sm_modem_new(SM_ANSWER, &cfg, on_event, &B);
    sm_modem_start(A.m, 0);
    sm_modem_start(B.m, 0);

    /* 20 ms a step; nothing here waits on a clock, so this runs flat out */
    for (blk = 0; blk < 50L * 60; blk++) {
        sm_modem_tx(A.m, a2b, SM_BLOCK);
        sm_modem_tx(B.m, b2a, SM_BLOCK);
        sm_modem_rx(B.m, a2b, SM_BLOCK);
        sm_modem_rx(A.m, b2a, SM_BLOCK);
        if (A.up && B.up && sent < 0) { sm_modem_write(A.m, (const sm_u8 *)msg, (sm_i32)strlen(msg)); sent = blk; }
        if (A.ngot >= (int)strlen(msg)) break;
    }
    A.got[A.ngot] = 0;
    printf("A heard back after %.2f s of line time: %s", blk / 50.0, A.ngot ? A.got : "(nothing)\n");
    sm_modem_free(A.m);
    sm_modem_free(B.m);
    return A.ngot >= (int)strlen(msg) && !memcmp(A.got, msg, strlen(msg)) ? 0 : 1;
}
