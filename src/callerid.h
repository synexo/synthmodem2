/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Caller ID: the number and name a call carries from the caller to the port
 * it rings, which shows them between the first and second ring (AT+VCID).
 * A number is digits with + * #, "P" when the caller withheld it, or ""
 * when nobody knows; a name is up to 15 plain characters, "" for none.
 */
#ifndef SM2_CALLERID_H
#define SM2_CALLERID_H

#define SM2_CID_NUMBER_MAX 20
#define SM2_CID_NAME_MAX   15

/* For the config file: 0 when the value is usable (a number may be written
 * with spaces, dashes, dots and brackets), -1 not. */
int  sm2_cid_number_ok(const char *v);
int  sm2_cid_name_ok(const char *v);
/* From what a network said: what fits, or "" (an out-of-area caller). */
void sm2_cid_number_from(char *out, int len, const char *v);
void sm2_cid_name_from(char *out, int len, const char *v);

#endif
