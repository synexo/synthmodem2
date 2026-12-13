/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * SIP lines: modem audio to and from the phone network, through a SIP
 * provider, an ATA (an analogue telephone adapter such as a Linksys SPA,
 * with a real modem plugged in) or another SIP device.  Each call emulates
 * one modem here; the far modem is real.  The audio is G.711 (mu-law or
 * A-law) in RTP, 20 ms a packet, with no voice processing: a modem line
 * wants every sample.
 *
 * Answer side: a call that arrives (an ATA dialling us, or a provider's
 * number registered to us) becomes a caller on the exchange, which rings
 * the call's target: the telnet gateway, a BBS's ports or hunt group, the
 * echo.  Call side: a number that the phonebook maps to sip:... becomes a
 * SIP call out, through an account or straight to a host.
 *
 * Configuration it reads:
 *   [sip]               listen = [HOST:]PORT   SIP over UDP here (5060)
 *                       public = HOST      the address to tell callers behind
 *                                          NAT (default: this machine's address
 *                                          toward each caller)
 *                       rtp = 10000-10999  UDP ports for the audio
 *                       target = NUMBER    what calls in ring (default: the
 *                                          number they dialled)
 *                       calls = 8          calls in at once
 *                       calls_per_source = 4   from one address at once
 *                       jitter = 60        ms of audio held against the
 *                                          network's jitter
 *   [sip account NAME]  server = HOST[:PORT]   the provider
 *                       user, password     the login
 *                       domain = HOST      the account's domain (default: server)
 *                       proxy = HOST[:PORT]    send through here instead
 *                       register = no      yes: register, so calls to the
 *                                          account's number reach us
 *                       expires = 600      seconds a registration asks for
 *                       target = NUMBER    what its calls ring (default: [sip] target)
 *
 * Phonebook targets:
 *   sip:NUMBER@ACCOUNT        through an account, by its name
 *   sip:USER@HOST[:PORT]      straight to a host (an ATA, a SIP server)
 *   sip:HOST[:PORT]           to a host, with the dialled number as the user
 */
#ifndef SM2_SIP_H
#define SM2_SIP_H

#include "call.h"
#include "config.h"

struct sm2_exchange;
typedef struct sm2_sip sm2_sip;

/* cfg NULL: defaults, on any free port (calls out only).  NULL (err says
 * why) if a section is wrong or a socket cannot open. */
sm2_sip  *sm2_sip_new(struct sm2_exchange *x, const sm2_cfg *cfg, char *err, int errlen);
void      sm2_sip_free(sm2_sip *s);
int       sm2_sip_port(const sm2_sip *s);              /* the bound UDP port */
/* Whether a sip: target can be dialled: 0, or -1 with err saying why. */
int       sm2_sip_check(const sm2_sip *s, const char *addr, char *err, int errlen);
/* The answer-side end of a call out; NULL (err says why) if the address
 * does not resolve.  number: what was dialled, the user when addr has none;
 * cid_number, cid_name: the caller's ID for From ("P" withholds it). */
sm2_end  *sm2_sip_call(sm2_sip *s, const char *addr, const char *number,
                       const char *cid_number, const char *cid_name, char *err, int errlen);
void      sm2_sip_joined(sm2_end *e);                  /* after the exchange joined it */
/* For tests and --check: an account's registration is in force. */
int       sm2_sip_registered(const sm2_sip *s, const char *account);
/* Account i, for the dashboard: 0, or -1 past the last.  registers: it
 * registers with its server; registered: it is registered now. */
int       sm2_sip_account_info(const sm2_sip *s, int i, const char **name, const char **server,
                               int *registers, int *registered);
int       sm2_sip_naccounts(const sm2_sip *s);

#endif
