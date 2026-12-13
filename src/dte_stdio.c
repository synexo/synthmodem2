/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * The console as a DTE (see dte.h).  On Windows the console cannot be
 * polled, so a thread reads it into a socket pair that the loop watches.
 */
#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dte.h"
#include "log.h"

#ifdef _WIN32
#  include <windows.h>
#  include <process.h>
#else
#  include <termios.h>
#  include <unistd.h>
#endif

struct sm2_dte_stdio {
    sm2_loop *loop;
    sm2_port *port;
    sm2_sock in;           /* what the loop watches */
    int tty;
#ifdef _WIN32
    sm2_sock feed;         /* the reader thread's end */
    HANDLE thread;
    DWORD old_mode;
#else
    struct termios old;
#endif
};

static void out(void *ctx, const unsigned char *data, int n)
{
    (void)ctx;
    fwrite(data, 1, (size_t)n, stdout);
    fflush(stdout);
}

static void on_input(void *ctx, sm2_sock s)
{
    sm2_dte_stdio *d = (sm2_dte_stdio *)ctx;
    unsigned char buf[512];
    int n = sm2_sock_read(s, buf, sizeof buf), i;

    if (n < 0 && sm2_sock_would_block()) return;
    if (n <= 0) {
        LOGD("console", "input ended");
        sm2_loop_unwatch(d->loop, s);
        sm2_port_quit_when_idle(d->port);
        return;
    }
    /* A script's lines end in LF; the modem wants CR.  Data mode is left as is. */
    if (!d->tty && !sm2_port_online(d->port))
        for (i = 0; i < n; i++)
            if (buf[i] == '\n') buf[i] = '\r';
    sm2_port_from_dte(d->port, buf, n);
}

#ifdef _WIN32

static unsigned __stdcall reader(void *arg)
{
    sm2_dte_stdio *d = (sm2_dte_stdio *)arg;
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    char buf[512];
    DWORD n;
    while (ReadFile(h, buf, sizeof buf, &n, NULL) && n > 0)
        if (sm2_sock_write(d->feed, buf, (int)n) != (int)n) break;
    shutdown(d->feed, SD_SEND);      /* the loop sees end of input */
    return 0;
}

sm2_dte_stdio *sm2_dte_stdio_new(sm2_loop *loop, sm2_port *port)
{
    sm2_dte_stdio *d = (sm2_dte_stdio *)calloc(1, sizeof *d);
    sm2_sock sv[2];
    HANDLE h = GetStdHandle(STD_INPUT_HANDLE);
    sm2_dte_out o;
    if (!d) abort();
    if (sm2_socketpair(sv)) { LOGE("console", "socket pair failed"); free(d); return NULL; }
    d->loop = loop;
    d->port = port;
    d->in = sv[0];
    d->feed = sv[1];
    d->tty = GetConsoleMode(h, &d->old_mode) != 0;
    if (d->tty)   /* keys as typed, no local echo (the modem echoes); Ctrl-C still works */
        SetConsoleMode(h, (d->old_mode & ~(DWORD)(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT)) | ENABLE_PROCESSED_INPUT);
    sm2_sock_nonblock(d->in);
    o.write = out;
    o.room = NULL;
    o.ctx = d;
    sm2_port_set_dte(port, &o);
    sm2_loop_watch(loop, d->in, on_input, d);
    d->thread = (HANDLE)_beginthreadex(NULL, 0, reader, d, 0, NULL);
    return d;
}

void sm2_dte_stdio_free(sm2_dte_stdio *d)
{
    if (!d) return;
    sm2_loop_unwatch(d->loop, d->in);
    if (d->tty) SetConsoleMode(GetStdHandle(STD_INPUT_HANDLE), d->old_mode);
    sm2_sock_close(d->in);
    sm2_sock_close(d->feed);          /* the thread's next write fails and it ends */
    if (d->thread) CloseHandle(d->thread);
    free(d);
}

#else  /* POSIX */

sm2_dte_stdio *sm2_dte_stdio_new(sm2_loop *loop, sm2_port *port)
{
    sm2_dte_stdio *d = (sm2_dte_stdio *)calloc(1, sizeof *d);
    sm2_dte_out o;
    if (!d) abort();
    d->loop = loop;
    d->port = port;
    d->in = STDIN_FILENO;
    d->tty = isatty(STDIN_FILENO);
    if (d->tty && tcgetattr(STDIN_FILENO, &d->old) == 0) {
        struct termios t = d->old;
        /* keys as typed, no local echo (the modem echoes); Ctrl-C still works */
        t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | IEXTEN);
        t.c_iflag &= ~(tcflag_t)(ICRNL | INLCR | IXON);
        t.c_cc[VMIN] = 1;
        t.c_cc[VTIME] = 0;
        tcsetattr(STDIN_FILENO, TCSANOW, &t);
    } else {
        d->tty = 0;
    }
    o.write = out;
    o.room = NULL;
    o.ctx = d;
    sm2_port_set_dte(port, &o);
    sm2_loop_watch(loop, d->in, on_input, d);
    return d;
}

void sm2_dte_stdio_free(sm2_dte_stdio *d)
{
    if (!d) return;
    sm2_loop_unwatch(d->loop, d->in);
    if (d->tty) tcsetattr(STDIN_FILENO, TCSANOW, &d->old);
    free(d);
}

#endif
