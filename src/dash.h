/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The operator dashboard: a web page the server serves itself, showing the
 * calls in progress, the ports and sound lines, the service pools, the
 * listeners and hunt groups, and the SIP and peer lines, refreshed every
 * second.  Each call has a button that hangs it up.
 *
 * Configuration, in [dashboard] (or --dashboard [[HOST:]PORT]):
 *   listen   = [HOST:]PORT   where the page is served (default 127.0.0.1:8080,
 *                            this machine only)
 *   password = TEXT          asked for by the browser (any user name).  Needed
 *                            to listen on anything but this machine.
 *
 * The page polls GET /api/status, a JSON snapshot, and hangs a call up with
 * POST /api/hangup?id=N, which must carry the header X-Synthmodem: 1 so a
 * page from another site cannot send it.  With no password it answers only
 * requests addressed to this machine by name (localhost, 127.0.0.1, [::1]),
 * so another site's page cannot reach it through a DNS trick either.
 */
#ifndef SM2_DASH_H
#define SM2_DASH_H

#include "config.h"
#include "exchange.h"

typedef struct sm2_dash sm2_dash;

/* From [dashboard]: NULL with err empty when there is no such section, NULL
 * with err saying why when a setting is wrong or it cannot listen. */
sm2_dash *sm2_dash_new(sm2_exchange *x, const sm2_cfg *cfg, char *err, int errlen);
void      sm2_dash_free(sm2_dash *d);
/* The TCP port it listens on (tests listen on port 0). */
int       sm2_dash_port(const sm2_dash *d);
/* The page's address, for the log and --check. */
const char *sm2_dash_url(const sm2_dash *d);

/* What [dashboard] says, without listening: 0, or -1 with err saying why.
 * url gets the page's address; *password whether one is set. */
int       sm2_dash_check(const sm2_cfg *cfg, char *url, int urllen, int *password,
                         char *err, int errlen);

/* The status as JSON, as GET /api/status sends it; a malloc'd string. */
char     *sm2_dash_json(sm2_exchange *x, long long started_ms);

#endif
