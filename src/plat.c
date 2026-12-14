/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Platform layer (see plat.h).
 */
#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#endif
#include "plat.h"

#ifdef _WIN32

#include <windows.h>
#include <io.h>
#include <stdio.h>
#include <string.h>

int sm2_plat_init(void)
{
    WSADATA w;
    return WSAStartup(MAKEWORD(2, 2), &w) == 0 ? 0 : -1;
}

void sm2_plat_done(void) { WSACleanup(); }

int sm2_console_is_terminal(void) { return _isatty(_fileno(stdin)) && _isatty(_fileno(stderr)); }

long long sm2_now_ms(void) { return (long long)GetTickCount64(); }

void sm2_sleep_ms(int ms) { Sleep((DWORD)(ms > 0 ? ms : 0)); }

/* Windows has no socketpair(): connect two ends over the loopback. */
int sm2_socketpair(sm2_sock sv[2])
{
    struct sockaddr_in a;
    int alen = sizeof a;
    SOCKET l = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP), c = INVALID_SOCKET, s = INVALID_SOCKET;
    if (l == INVALID_SOCKET) return -1;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(l, (struct sockaddr *)&a, sizeof a) || listen(l, 1) ||
        getsockname(l, (struct sockaddr *)&a, &alen)) goto fail;
    c = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (c == INVALID_SOCKET || connect(c, (struct sockaddr *)&a, sizeof a)) goto fail;
    s = accept(l, NULL, NULL);
    if (s == INVALID_SOCKET) goto fail;
    closesocket(l);
    sv[0] = s;
    sv[1] = c;
    return 0;
fail:
    if (c != INVALID_SOCKET) closesocket(c);
    closesocket(l);
    return -1;
}

void sm2_sock_close(sm2_sock s) { closesocket(s); }

int sm2_sock_nonblock(sm2_sock s)
{
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0 ? 0 : -1;
}

int sm2_sock_read(sm2_sock s, void *buf, int n) { return recv(s, (char *)buf, n, 0); }
int sm2_sock_write(sm2_sock s, const void *buf, int n) { return send(s, (const char *)buf, n, 0); }
int sm2_sock_would_block(void) { return WSAGetLastError() == WSAEWOULDBLOCK; }
void sm2_sock_shutdown_write(sm2_sock s) { shutdown(s, SD_SEND); }

#else  /* POSIX */

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#include <sys/socket.h>

int sm2_plat_init(void)
{
    signal(SIGPIPE, SIG_IGN);        /* a closed peer is an error return, not a signal */
    return 0;
}

void sm2_plat_done(void) { }

int sm2_console_is_terminal(void) { return isatty(STDIN_FILENO) && isatty(STDERR_FILENO); }

long long sm2_now_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

void sm2_sleep_ms(int ms)
{
    struct timespec t;
    if (ms <= 0) return;
    t.tv_sec = ms / 1000;
    t.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&t, NULL);
}

int sm2_socketpair(sm2_sock sv[2]) { return socketpair(AF_UNIX, SOCK_STREAM, 0, sv); }
void sm2_sock_close(sm2_sock s) { close(s); }

int sm2_sock_nonblock(sm2_sock s)
{
    int f = fcntl(s, F_GETFL, 0);
    return f < 0 ? -1 : fcntl(s, F_SETFL, f | O_NONBLOCK);
}

/* read/write rather than recv/send, so a pty or a pipe works too. */
int sm2_sock_read(sm2_sock s, void *buf, int n) { return (int)read(s, buf, (size_t)n); }
int sm2_sock_write(sm2_sock s, const void *buf, int n) { return (int)write(s, buf, (size_t)n); }
int sm2_sock_would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR; }
void sm2_sock_shutdown_write(sm2_sock s) { shutdown(s, SHUT_WR); }

#endif

/* ---- directories ---- */
#ifdef _WIN32
#  include <direct.h>
#  include <errno.h>
int sm2_mkdir(const char *path) { return _mkdir(path) == 0 || errno == EEXIST ? 0 : -1; }
#else
#  include <sys/stat.h>
int sm2_mkdir(const char *path) { return mkdir(path, 0777) == 0 || errno == EEXIST ? 0 : -1; }
#endif
