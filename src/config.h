/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The configuration file: INI style.
 *
 *   ; comment            # comment too
 *   [general]
 *   log = info           ; a ';' or '#' after a blank ends the line
 *   [port console]       a section's name may have a second word
 *   dte = stdio
 *   [phonebook]
 *   5551234 = telnet:bbs.example.com:23
 *
 * Section and key names compare without case; values are kept as written,
 * trimmed.  Entries keep their file order (the phonebook relies on it).
 */
#ifndef SM2_CONFIG_H
#define SM2_CONFIG_H

typedef struct sm2_cfg sm2_cfg;

sm2_cfg    *sm2_cfg_new(void);
void        sm2_cfg_free(sm2_cfg *c);

/* 0 on success; on failure err holds "file:line: what". */
int         sm2_cfg_load_file(sm2_cfg *c, const char *path, char *err, int errlen);
int         sm2_cfg_load_string(sm2_cfg *c, const char *text, const char *name,
                                char *err, int errlen);

/* Add or replace a value; adds the section if it is new. */
void        sm2_cfg_set(sm2_cfg *c, const char *section, const char *key, const char *value);
const char *sm2_cfg_get(const sm2_cfg *c, const char *section, const char *key, const char *def);
/* def when absent; *bad set (if given) when present but not a number. */
long        sm2_cfg_get_int(const sm2_cfg *c, const char *section, const char *key,
                            long def, int *bad);

/* Sections in file order, and the entries of one section. */
int         sm2_cfg_nsections(const sm2_cfg *c);
const char *sm2_cfg_section(const sm2_cfg *c, int i);
int         sm2_cfg_nentries(const sm2_cfg *c, const char *section);
int         sm2_cfg_entry(const sm2_cfg *c, const char *section, int i,
                          const char **key, const char **value);

/* Case-insensitive comparison of section names, for callers. */
int         sm2_strcaseeq(const char *a, const char *b);

#endif
