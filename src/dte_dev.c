/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Serial, pseudo-terminal and TCP DTEs (see dte.h).  Each is a byte stream
 * the loop can watch: a file descriptor on POSIX, a socket for TCP, and on
 * Windows a serial port read by a thread into a socket pair.
 */
#ifndef _WIN32
#  define _XOPEN_SOURCE 600
#  define _DEFAULT_SOURCE 1
#  define _DARWIN_C_SOURCE 1
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "dte.h"
#include "log.h"
#include "net.h"

#ifdef _WIN32
#  include <windows.h>
#  include <process.h>
#else
#  include <errno.h>
#  include <fcntl.h>
#  include <termios.h>
#  include <unistd.h>
#  include <sys/ioctl.h>
#endif

#define OUTCAP 65536
#define TICK_MS 20      /* serial lines, flow control, reading again after a pause */

enum { K_SERIAL, K_PTY, K_TCP };

struct sm2_dte {
    int kind;
    sm2_loop *loop;
    sm2_port *port;
    char tag[96];
    sm2_sock fd;              /* the byte stream; SM2_BAD_SOCK while a TCP DTE has no client */
    sm2_sock lsock;           /* tcp: the listener */
    unsigned char out[OUTCAP];
    int oh, ol, wwatch;
    int lines, ticker, last_dcd, last_dsr;
    int flow;                 /* serial: the AT&K setting applied to the port, -1 before the first */
    int paused;               /* not reading: the modem has no room for more */
#ifdef _WIN32
    HANDLE com;               /* serial */
    sm2_sock feed;            /* the reader thread's end of the pair */
    HANDLE thread;
    volatile LONG stop;
    OVERLAPPED wov;
    int wbusy;
    unsigned char wbuf[1024];
#else
    int keep_slave;           /* pty: held open so the master never sees EIO */
    char link[256];
    struct termios old;
    int have_old;
#endif
};

/* ---- output ---- */

static void on_writable(void *ctx, sm2_sock s);

#ifdef _WIN32
/* One overlapped write at a time; finished ones are collected here. */
static void com_flush(sm2_dte *d)
{
    DWORD done;
    if (d->wbusy) {
        if (!GetOverlappedResult(d->com, &d->wov, &done, FALSE)) {
            if (GetLastError() == ERROR_IO_INCOMPLETE) return;
            done = 0;
        }
        CloseHandle(d->wov.hEvent);
        d->wbusy = 0;
    }
    while (d->ol > 0) {
        int n = 0;
        while (n < (int)sizeof d->wbuf && n < d->ol) { d->wbuf[n] = d->out[(d->oh + n) % OUTCAP]; n++; }
        d->oh = (d->oh + n) % OUTCAP;
        d->ol -= n;
        memset(&d->wov, 0, sizeof d->wov);
        d->wov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
        if (WriteFile(d->com, d->wbuf, (DWORD)n, NULL, &d->wov)) {
            CloseHandle(d->wov.hEvent);
            continue;
        }
        if (GetLastError() == ERROR_IO_PENDING) { d->wbusy = 1; return; }
        CloseHandle(d->wov.hEvent);
        LOGW(d->tag, "write failed");
        d->ol = 0;
    }
}
#endif

static void flush(sm2_dte *d)
{
#ifdef _WIN32
    if (d->kind == K_SERIAL) { com_flush(d); return; }
#endif
    while (d->ol > 0 && d->fd != SM2_BAD_SOCK) {
        int chunk = d->ol < OUTCAP - d->oh ? d->ol : OUTCAP - d->oh;
        int n = sm2_sock_write(d->fd, d->out + d->oh, chunk);
        if (n < 0 && sm2_sock_would_block()) break;
        if (n <= 0) { d->ol = 0; break; }
        d->oh = (d->oh + n) % OUTCAP;
        d->ol -= n;
    }
    if (d->fd == SM2_BAD_SOCK) d->ol = 0;
    if (d->ol > 0 && !d->wwatch) { sm2_loop_watch_write(d->loop, d->fd, on_writable, d); d->wwatch = 1; }
    else if (d->ol == 0 && d->wwatch) { sm2_loop_unwatch_write(d->loop, d->fd); d->wwatch = 0; }
}

static void on_writable(void *ctx, sm2_sock s) { (void)s; flush((sm2_dte *)ctx); }

static void out(void *ctx, const unsigned char *data, int n)
{
    sm2_dte *d = (sm2_dte *)ctx;
    if (d->kind == K_TCP && d->fd == SM2_BAD_SOCK) return;    /* nobody attached */
    while (n-- > 0 && d->ol < OUTCAP) {
        d->out[(d->oh + d->ol) % OUTCAP] = *data++;
        d->ol++;
    }
    flush(d);
}

static int room(void *ctx) { return OUTCAP - ((sm2_dte *)ctx)->ol; }

/* ---- input ---- */

static void tcp_detach(sm2_dte *d);

/* Read no more than the modem can take.  When it is full we stop reading, and
 * the bytes wait in the device: a serial port with flow control then holds the
 * other side back, and TCP closes its window.  The ticker reads again. */
static void on_input(void *ctx, sm2_sock s)
{
    sm2_dte *d = (sm2_dte *)ctx;
    unsigned char buf[1024];
    int want = sm2_port_dte_room(d->port), n;
    if (want <= 0) {
        if (!d->paused) { sm2_loop_unwatch_read(d->loop, s); d->paused = 1; LOGD(d->tag, "modem full: input waits"); }
        return;
    }
    n = sm2_sock_read(s, buf, want < (int)sizeof buf ? want : (int)sizeof buf);
    if (n < 0 && sm2_sock_would_block()) return;
    if (n <= 0) {
        if (d->kind == K_TCP) { tcp_detach(d); return; }
#ifndef _WIN32
        if (n < 0 && errno == EIO) return;          /* a pty with nobody on the other end */
#endif
        LOGE(d->tag, "the device stopped answering; no more input from it");
        sm2_loop_unwatch(d->loop, s);
        if (d->wwatch) { d->wwatch = 0; }
        return;
    }
    sm2_port_from_dte(d->port, buf, n);
}

/* ---- TCP: one client at a time ---- */

static void tcp_detach(sm2_dte *d)
{
    LOGI(d->tag, "DTE disconnected");
    sm2_loop_unwatch(d->loop, d->fd);
    sm2_sock_close(d->fd);
    d->fd = SM2_BAD_SOCK;
    d->paused = 0;
    d->wwatch = 0;
    d->ol = 0;
    sm2_port_dtr(d->port, 0);
}

static void tcp_accept(void *ctx, sm2_sock l)
{
    sm2_dte *d = (sm2_dte *)ctx;
    char peer[80];
    sm2_sock s = sm2_tcp_accept(l, peer, sizeof peer);
    if (s == SM2_BAD_SOCK) return;
    if (d->fd != SM2_BAD_SOCK) {
        LOGI(d->tag, "%s: a DTE is already attached", peer);
        sm2_sock_close(s);
        return;
    }
    LOGI(d->tag, "DTE %s connected", peer);
    d->fd = s;
    d->oh = d->ol = 0;
    d->paused = 0;
    sm2_loop_watch(d->loop, s, on_input, d);
    sm2_port_dtr(d->port, 1);
}

/* ---- serial control lines ---- */

#ifdef _WIN32
static void set_dtr_pin(sm2_dte *d, int on) { EscapeCommFunction(d->com, on ? SETDTR : CLRDTR); }
static int  get_dsr_pin(sm2_dte *d)
{
    DWORD st = 0;
    return GetCommModemStatus(d->com, &st) ? (st & MS_DSR_ON) != 0 : 1;
}
#else
static void set_dtr_pin(sm2_dte *d, int on)
{
    int bit = TIOCM_DTR;
    ioctl(d->fd, on ? TIOCMBIS : TIOCMBIC, &bit);
}
static int get_dsr_pin(sm2_dte *d)
{
    int st = 0;
    return ioctl(d->fd, TIOCMGET, &st) == 0 ? (st & TIOCM_DSR) != 0 : 1;
}
#endif

/* AT&K on the serial port: 0 none, 3 RTS/CTS, 4 XON/XOFF.  With RTS/CTS the
 * driver holds our output while the other side drops its RTS (our CTS), and
 * drops our RTS while our input waits unread. */
#ifdef _WIN32
static void apply_flow(sm2_dte *d, int k)
{
    DCB dcb;
    memset(&dcb, 0, sizeof dcb);
    dcb.DCBlength = sizeof dcb;
    if (!GetCommState(d->com, &dcb)) return;
    dcb.fOutxCtsFlow = k == 3;
    dcb.fRtsControl = k == 3 ? RTS_CONTROL_HANDSHAKE : RTS_CONTROL_ENABLE;
    dcb.fOutX = dcb.fInX = k == 4;
    dcb.XonChar = 0x11;
    dcb.XoffChar = 0x13;
    dcb.XonLim = 512;
    dcb.XoffLim = 512;
    if (!SetCommState(d->com, &dcb)) LOGW(d->tag, "cannot set flow control");
}
#else
static void apply_flow(sm2_dte *d, int k)
{
    struct termios t;
    if (tcgetattr(d->fd, &t)) return;
    t.c_cflag &= ~(tcflag_t)CRTSCTS;
    t.c_iflag &= ~(tcflag_t)(IXON | IXOFF | IXANY);
    if (k == 3) t.c_cflag |= CRTSCTS;
    if (k == 4) t.c_iflag |= IXON | IXOFF;
    t.c_cc[VSTART] = 0x11;
    t.c_cc[VSTOP] = 0x13;
    if (tcsetattr(d->fd, TCSANOW, &t)) LOGW(d->tag, "cannot set flow control: %s", strerror(errno));
}
#endif

static void dte_tick(void *ctx, long long now)
{
    sm2_dte *d = (sm2_dte *)ctx;
    (void)now;
    if (d->paused && d->fd != SM2_BAD_SOCK && sm2_port_dte_room(d->port) >= 256) {
        d->paused = 0;
        sm2_loop_watch(d->loop, d->fd, on_input, d);
    }
    if (d->kind != K_SERIAL) return;
    {
        int k = sm2_port_flow(d->port);
        if (k != d->flow) {
            apply_flow(d, k);
            if (d->flow >= 0) LOGI(d->tag, "flow control %s", k == 3 ? "RTS/CTS" : k == 4 ? "XON/XOFF" : "off");
            d->flow = k;
        }
    }
    if (d->lines) {
        int dcd = sm2_port_dcd(d->port), dsr = get_dsr_pin(d);
        if (dcd != d->last_dcd) { set_dtr_pin(d, dcd); d->last_dcd = dcd; }
        if (dsr != d->last_dsr) { sm2_port_dtr(d->port, dsr); d->last_dsr = dsr; }
    }
#ifdef _WIN32
    if (d->wbusy || d->ol) com_flush(d);
#endif
}

/* ---- opening ---- */

#ifdef _WIN32

static unsigned __stdcall com_reader(void *arg)
{
    sm2_dte *d = (sm2_dte *)arg;
    OVERLAPPED ov;
    unsigned char buf[512];
    memset(&ov, 0, sizeof ov);
    ov.hEvent = CreateEventA(NULL, TRUE, FALSE, NULL);
    while (!d->stop) {
        DWORD n = 0;
        ResetEvent(ov.hEvent);
        if (!ReadFile(d->com, buf, sizeof buf, NULL, &ov)) {
            if (GetLastError() != ERROR_IO_PENDING) break;
        }
        if (!GetOverlappedResult(d->com, &ov, &n, TRUE)) break;
        if (n && sm2_sock_write(d->feed, buf, (int)n) != (int)n) break;
    }
    CloseHandle(ov.hEvent);
    shutdown(d->feed, SD_SEND);
    return 0;
}

static int open_serial(sm2_dte *d, const char *dev, long baud, char *err, int errlen)
{
    char path[300];
    DCB dcb;
    COMMTIMEOUTS to;
    sm2_sock sv[2];

    snprintf(path, sizeof path, strncmp(dev, "\\\\.\\", 4) ? "\\\\.\\%s" : "%s", dev);
    d->com = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, NULL);
    if (d->com == INVALID_HANDLE_VALUE) {
        snprintf(err, (size_t)errlen, "%s: cannot open (error %lu)", dev, (unsigned long)GetLastError());
        return -1;
    }
    memset(&dcb, 0, sizeof dcb);
    dcb.DCBlength = sizeof dcb;
    GetCommState(d->com, &dcb);
    dcb.BaudRate = (DWORD)baud;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fParity = FALSE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fOutX = dcb.fInX = FALSE;
    dcb.fNull = FALSE;
    dcb.fAbortOnError = FALSE;
    if (!SetCommState(d->com, &dcb)) {
        snprintf(err, (size_t)errlen, "%s: cannot set %ld baud", dev, baud);
        CloseHandle(d->com);
        return -1;
    }
    /* a read returns as soon as anything has arrived */
    memset(&to, 0, sizeof to);
    to.ReadIntervalTimeout = MAXDWORD;
    to.ReadTotalTimeoutMultiplier = MAXDWORD;
    to.ReadTotalTimeoutConstant = 1000;
    SetCommTimeouts(d->com, &to);
    if (sm2_socketpair(sv)) { snprintf(err, (size_t)errlen, "socket pair failed"); CloseHandle(d->com); return -1; }
    d->fd = sv[0];
    d->feed = sv[1];
    sm2_sock_nonblock(d->fd);
    d->thread = (HANDLE)_beginthreadex(NULL, 0, com_reader, d, 0, NULL);
    return 0;
}

static int open_pty(sm2_dte *d, const char *link, char *err, int errlen)
{
    (void)d; (void)link;
    snprintf(err, (size_t)errlen, "pty: is not available on Windows; use a com0com pair with dte = serial:COMn");
    return -1;
}

#else  /* POSIX */

static speed_t baud_const(long b)
{
    switch (b) {
    case 300: return B300; case 1200: return B1200; case 2400: return B2400;
    case 4800: return B4800; case 9600: return B9600; case 19200: return B19200;
    case 38400: return B38400;
#ifdef B57600
    case 57600: return B57600;
#endif
#ifdef B115200
    case 115200: return B115200;
#endif
#ifdef B230400
    case 230400: return B230400;
#endif
    default: return (speed_t)0;
    }
}

static void make_raw(struct termios *t)
{
    t->c_iflag &= ~(tcflag_t)(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);
    t->c_oflag &= ~(tcflag_t)OPOST;
    t->c_lflag &= ~(tcflag_t)(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t->c_cflag &= ~(tcflag_t)(CSIZE | PARENB);
    t->c_cflag |= CS8 | CREAD;
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
}

static int open_serial(sm2_dte *d, const char *dev, long baud, char *err, int errlen)
{
    struct termios t;
    speed_t sp = baud_const(baud);
    if (!sp) { snprintf(err, (size_t)errlen, "baud %ld: not a standard rate", baud); return -1; }
    d->fd = open(dev, O_RDWR | O_NOCTTY | O_NONBLOCK);
    if (d->fd < 0) { snprintf(err, (size_t)errlen, "%s: %s", dev, strerror(errno)); d->fd = SM2_BAD_SOCK; return -1; }
    if (tcgetattr(d->fd, &t)) {
        snprintf(err, (size_t)errlen, "%s: not a serial device", dev);
        close(d->fd); d->fd = SM2_BAD_SOCK;
        return -1;
    }
    d->old = t;
    d->have_old = 1;
    make_raw(&t);
    t.c_cflag |= CLOCAL;     /* never wait on the other side's lines; "lines" reads them by hand */
    t.c_cflag &= ~(tcflag_t)CRTSCTS;
    cfsetispeed(&t, sp);
    cfsetospeed(&t, sp);
    tcsetattr(d->fd, TCSANOW, &t);
    tcflush(d->fd, TCIOFLUSH);
    return 0;
}

static int open_pty(sm2_dte *d, const char *link, char *err, int errlen)
{
    struct termios t;
    const char *slave;
    int m = posix_openpt(O_RDWR | O_NOCTTY);
    if (m < 0 || grantpt(m) || unlockpt(m) || !(slave = ptsname(m))) {
        snprintf(err, (size_t)errlen, "pty: %s", strerror(errno));
        if (m >= 0) close(m);
        return -1;
    }
    d->keep_slave = open(slave, O_RDWR | O_NOCTTY);
    if (d->keep_slave >= 0 && tcgetattr(d->keep_slave, &t) == 0) {
        make_raw(&t);
        tcsetattr(d->keep_slave, TCSANOW, &t);
    }
    fcntl(m, F_SETFL, fcntl(m, F_GETFL, 0) | O_NONBLOCK);
    d->fd = m;
    if (link && link[0]) {
        unlink(link);                         /* a stale link from an earlier run */
        if (symlink(slave, link)) {
            snprintf(err, (size_t)errlen, "pty: cannot make %s: %s", link, strerror(errno));
            close(m); d->fd = SM2_BAD_SOCK;
            if (d->keep_slave >= 0) close(d->keep_slave);
            return -1;
        }
        snprintf(d->link, sizeof d->link, "%s", link);
    }
    LOGI(d->tag, "pseudo-terminal %s%s%s", slave, link && link[0] ? " linked as " : "", link ? link : "");
    return 0;
}

#endif

static int is_yes(const char *v) { return sm2_strcaseeq(v, "yes") || sm2_strcaseeq(v, "on") || sm2_strcaseeq(v, "true") || !strcmp(v, "1"); }

sm2_dte *sm2_dte_open(sm2_loop *loop, sm2_port *port, const char *spec,
                      const sm2_cfg *cfg, const char *section, char *err, int errlen)
{
    sm2_dte *d = (sm2_dte *)calloc(1, sizeof *d);
    const char *arg = strchr(spec, ':');
    sm2_dte_out o;
    long baud = 38400;
    int bad = 0;

    if (!d) abort();
    d->loop = loop;
    d->port = port;
    d->fd = d->lsock = SM2_BAD_SOCK;
#ifdef _WIN32
    d->com = INVALID_HANDLE_VALUE;
    d->feed = SM2_BAD_SOCK;
#else
    d->keep_slave = -1;
#endif
    snprintf(d->tag, sizeof d->tag, "%s", sm2_port_name(port));
    if (cfg && section) {
        baud = sm2_cfg_get_int(cfg, section, "baud", 38400, &bad);
        if (bad || baud <= 0) { snprintf(err, (size_t)errlen, "[%s] baud: not a rate", section); goto fail; }
        d->lines = is_yes(sm2_cfg_get(cfg, section, "lines", "no"));
    }
    if (!arg || !arg[1]) { snprintf(err, (size_t)errlen, "dte = %s: use serial:DEVICE, pty:LINK or tcp:[HOST:]PORT", spec); goto fail; }
    arg++;

    if (!strncmp(spec, "serial:", 7)) {
        d->kind = K_SERIAL;
        if (open_serial(d, arg, baud, err, errlen)) goto fail;
        d->flow = -1;
        sm2_port_set_dte_rate(port, baud);    /* a locked rate, for ATW0 and ATW1 */
        LOGI(d->tag, "serial port %s at %ld baud%s", arg, baud, d->lines ? ", with DTR and DCD" : "");
    } else if (!strncmp(spec, "pty:", 4)) {
        d->kind = K_PTY;
        d->lines = 0;
        if (open_pty(d, arg, err, errlen)) goto fail;
    } else if (!strncmp(spec, "tcp:", 4)) {
        char host[256], why[200];
        int p;
        d->kind = K_TCP;
        d->lines = 0;
        if (sm2_parse_hostport(arg, host, sizeof host, &p)) {
            snprintf(err, (size_t)errlen, "dte = %s: use tcp:[HOST:]PORT", spec);
            goto fail;
        }
        d->lsock = sm2_tcp_listen(host, p, why, sizeof why);
        if (d->lsock == SM2_BAD_SOCK) { snprintf(err, (size_t)errlen, "dte = %s: %s", spec, why); goto fail; }
        LOGI(d->tag, "waiting for a DTE on %s port %d", host[0] ? host : "every address", sm2_sock_local_port(d->lsock));
        sm2_loop_watch(loop, d->lsock, tcp_accept, d);
        sm2_port_dtr(port, 0);               /* nobody attached yet */
    } else {
        snprintf(err, (size_t)errlen, "dte = %s: use stdio, serial:DEVICE, pty:LINK or tcp:[HOST:]PORT", spec);
        goto fail;
    }

    o.write = out;
    o.room = room;
    o.ctx = d;
    sm2_port_set_dte(port, &o);
    if (d->fd != SM2_BAD_SOCK) sm2_loop_watch(loop, d->fd, on_input, d);
    d->last_dcd = -1;
    d->last_dsr = -1;
    d->ticker = sm2_loop_add_ticker(loop, TICK_MS, dte_tick, d);
    return d;
fail:
    free(d);
    return NULL;
}

int sm2_dte_listen_port(const sm2_dte *d)
{
    return d && d->lsock != SM2_BAD_SOCK ? sm2_sock_local_port(d->lsock) : -1;
}

void sm2_dte_free(sm2_dte *d)
{
    if (!d) return;
    if (d->ticker) sm2_loop_remove_ticker(d->loop, d->ticker);
    if (d->lsock != SM2_BAD_SOCK) { sm2_loop_unwatch(d->loop, d->lsock); sm2_sock_close(d->lsock); }
    if (d->fd != SM2_BAD_SOCK) sm2_loop_unwatch(d->loop, d->fd);
#ifdef _WIN32
    if (d->kind == K_SERIAL) {
        d->stop = 1;
        CancelIoEx(d->com, NULL);
        if (d->thread) { WaitForSingleObject(d->thread, 2000); CloseHandle(d->thread); }
        if (d->wbusy) CloseHandle(d->wov.hEvent);
        CloseHandle(d->com);
        sm2_sock_close(d->feed);
    }
    if (d->fd != SM2_BAD_SOCK) sm2_sock_close(d->fd);
#else
    if (d->fd != SM2_BAD_SOCK) {
        if (d->kind == K_SERIAL && d->have_old) tcsetattr(d->fd, TCSANOW, &d->old);
        close(d->fd);
    }
    if (d->keep_slave >= 0) close(d->keep_slave);
    if (d->link[0]) unlink(d->link);
#endif
    free(d);
}
