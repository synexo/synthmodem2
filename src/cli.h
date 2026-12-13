/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Settings on the command line.  Every setting a configuration file can hold
 * can be given instead as --SECTION.KEY=VALUE (a section's second word is
 * one more dot: --port.vcom.dte=pty:/tmp/vmodem0), or as --set
 * SECTION.KEY=VALUE, and the common ones have short forms:
 *
 *   --port NAME[=DTE]               [port NAME] dte
 *   --number NUMBER=TARGET          a phonebook entry (-n)
 *   --listen [HOST:]PORT=TARGET[,raw][,bypass][,callers=N]
 *                                   network callers reach TARGET
 *   --peer [HOST:]PORT[=TARGET]     peer lines: [peer] listen and target
 *   --sip [HOST:]PORT[=TARGET]      SIP: [sip] listen and target
 *   --log LEVEL                     [general] log
 *   --record DIR                    [record] dir
 *
 * They go into a configuration of their own, which is then laid over the
 * file's: a setting both give with different values is an error, so the
 * command line never quietly overrides the file or the other way round.
 */
#ifndef SM2_CLI_H
#define SM2_CLI_H

#include "config.h"

/* Read the option at argv[*i] into cli.  1 when it was a setting (*i moved
 * past any value it took), 0 when it is some other option, -1 with err set
 * when it was a setting but a wrong one. */
int sm2_cli_option(sm2_cfg *cli, int argc, char **argv, int *i, char *err, int errlen);

/* Set one SECTION.KEY=VALUE in cli: 0, or -1 with err set. */
int sm2_cli_set(sm2_cfg *cli, const char *spec, char *err, int errlen);

/* Lay cli over cfg, read from `file` (NULL: none).  0, or -1 with err naming
 * the first setting the two give differently. */
int sm2_cli_merge(sm2_cfg *cfg, const sm2_cfg *cli, const char *file, char *err, int errlen);

#endif
