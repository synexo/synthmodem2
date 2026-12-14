/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Platform layer: sockets, a monotonic clock, sleeping.  Everything the main
 * loop waits on is a socket (on POSIX, any file descriptor), so devices that
 * Windows cannot poll, such as the console, are fed through a socket pair by
 * a reader thread.
 */
#ifndef SM2_PLAT_H
#define SM2_PLAT_H

#ifdef _WIN32
#  ifndef _WIN32_WINNT
#    define _WIN32_WINNT 0x0600      /* Vista: WSAPoll, inet_pton */
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
typedef SOCKET sm2_sock;
#  define SM2_BAD_SOCK INVALID_SOCKET
#else
typedef int sm2_sock;
#  define SM2_BAD_SOCK (-1)
#endif

int       sm2_plat_init(void);       /* 0 on success */
void      sm2_plat_done(void);
/* Someone is typing at a terminal: stdin and stderr both are one. */
int       sm2_console_is_terminal(void);
long long sm2_now_ms(void);          /* monotonic milliseconds */
void      sm2_sleep_ms(int ms);

/* A connected pair of stream sockets, both ends blocking. */
int       sm2_socketpair(sm2_sock sv[2]);
void      sm2_sock_close(sm2_sock s);
int       sm2_sock_nonblock(sm2_sock s);
/* recv/send on a socket (or POSIX fd); -1 on error, 0 on EOF for reads. */
int       sm2_sock_read(sm2_sock s, void *buf, int n);
int       sm2_sock_write(sm2_sock s, const void *buf, int n);
int       sm2_sock_would_block(void);  /* the last error was EAGAIN-like */
/* Send no more: the far end reads end of file, and may still send to us. */
void      sm2_sock_shutdown_write(sm2_sock s);

/* Make a directory; 0 if it exists now. */
int       sm2_mkdir(const char *path);

#endif
