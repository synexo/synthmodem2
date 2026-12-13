/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn (SynthLink, JavaScript original)
 *
 * smconsole: a text console for libsynthmodem's AT command layer.  Two Hayes
 * modems, A and B, share a simulated telephone line; the keyboard drives one
 * at a time.  Dialling from one rings the other.  With --echo, B auto-answers
 * and echoes what it receives, so one terminal can test a whole call.
 *
 * Console commands, typed at the start of a line:
 *   ~a ~b        drive modem A / B          ~q        quit
 *   ~w TEXT      wait until the driven modem has printed TEXT (60 s limit)
 *   ~s SECS      let SECS seconds of line time pass        ~?   this help
 *   ~~TEXT       send the line ~TEXT (a tilde at the start of a line)
 *   ~+           the +++ escape with its guard times (a typed line would end in CR)
 * Scripts can be piped in: newlines become CR, # starts a comment line, and ~w
 * makes them deterministic.
 *
 * Two instances can call each other instead (not on DOS, which has no sockets):
 * one runs `smconsole --listen PORT`, the other `smconsole --net` and dials it
 * with ATD HOST:PORT (or any number, given --peer HOST:PORT).  Each then drives one modem, and the
 * line is a TCP connection carrying 16-bit audio in lockstep: every 20 ms block
 * waits for the far end's, so a call is the same on a slow link, just slower.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include "synthmdm.h"
/* Borland's 16-bit pow() drops an exponent's fraction past 1 (see smcore.h) */
#if defined(__BORLANDC__) && !defined(_WIN32)
#define POW(x, y) exp((y) * log(x))
#else
#define POW pow
#endif

#if defined(_WIN32)
#  include <winsock2.h>     /* before windows.h, which would pull in the old winsock.h */
#  include <windows.h>
#  include <conio.h>
#  include <io.h>
#  define PLAT_WIN 1
#  define HAVE_NET 1
#  if defined(_MSC_VER) || defined(__WATCOMC__)
#    pragma comment(lib, "ws2_32.lib")
#  endif
typedef SOCKET sock_t;
#  define BADSOCK INVALID_SOCKET
#  define closesock closesocket
#elif defined(__DOS__) || defined(__MSDOS__) || defined(MSDOS)
#  include <conio.h>
#  include <io.h>
#  define PLAT_DOS 1
#else
#  include <unistd.h>
#  include <termios.h>
#  include <signal.h>
#  include <sys/time.h>
#  include <sys/select.h>
#  include <sys/socket.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <arpa/inet.h>
#  include <netdb.h>
#  define PLAT_POSIX 1
#  define HAVE_NET 1
typedef int sock_t;
#  define BADSOCK (-1)
#  define closesock close
#endif

#if defined(__BORLANDC__) && !defined(_WIN32)
unsigned _stklen = 16384U;     /* Borland's 4 KB default is less than the modem's deepest calls */
#endif

/* ---- platform: clock, keyboard, sleep ---------------------------------------- */
static int stdin_tty;

#ifdef PLAT_POSIX
static struct termios saved_tio;
static int tio_saved;
static void term_restore(void) { if (tio_saved) tcsetattr(0, TCSANOW, &saved_tio); }
static void term_raw(void)
{
    struct termios t;
    if (!stdin_tty || tcgetattr(0, &saved_tio)) return;
    tio_saved = 1;
    t = saved_tio;
    t.c_lflag &= ~(tcflag_t)(ICANON | ECHO | ISIG);
    t.c_iflag &= ~(tcflag_t)(ICRNL | IXON);
    t.c_cc[VMIN] = 0; t.c_cc[VTIME] = 0;
    tcsetattr(0, TCSANOW, &t);
    atexit(term_restore);
}
static long wall_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, 0);
    return (long)(tv.tv_sec % 1000000L) * 1000L + (long)(tv.tv_usec / 1000);
}
/* -1: nothing now, -2: end of input */
static void nap(void) { struct timeval tv; tv.tv_sec = 0; tv.tv_usec = 2000; select(0, 0, 0, 0, &tv); }
static int key_poll(int wait_ms)
{
    fd_set r; struct timeval tv; unsigned char c; int n;
    FD_ZERO(&r); FD_SET(0, &r);
    tv.tv_sec = 0; tv.tv_usec = wait_ms * 1000L;
    if (select(1, &r, 0, 0, &tv) <= 0) return -1;
    n = (int)read(0, &c, 1);
    if (n == 1) return c;
    return n == 0 && !stdin_tty ? -2 : -1;
}
#elif defined(PLAT_WIN)
static void term_raw(void) {}
static long wall_ms(void) { return (long)GetTickCount(); }
static void nap(void) { Sleep(2); }
static int key_poll(int wait_ms)
{
    if (stdin_tty) {
        if (_kbhit()) return _getch();
        if (wait_ms) Sleep((DWORD)wait_ms);
        return -1;
    } else {
        DWORD avail = 0; HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
        if (GetFileType(in) == FILE_TYPE_PIPE) {
            if (!PeekNamedPipe(in, 0, 0, 0, &avail, 0)) return -2;
            if (!avail) { if (wait_ms) Sleep((DWORD)wait_ms); return -1; }
        }
        { int c = getchar(); return c == EOF ? -2 : c; }
    }
}
#else /* DOS */
static void term_raw(void) {}
static long wall_ms(void) { return (long)((double)clock() * 1000.0 / CLOCKS_PER_SEC); }
static void nap(void) {}
static int key_poll(int wait_ms)
{
    (void)wait_ms;
    if (stdin_tty) return kbhit() ? getch() : -1;
    { int c = getchar(); return c == EOF ? -2 : c; }
}
#endif

/* ---- the simulated line -------------------------------------------------------- */
typedef struct port {
    char name;
    sm_hayes *h;
    struct port *other;
    int echo;                 /* an echo responder in place of a person */
    unsigned char back[2048]; int nback;
    char seen[8192]; int nseen;   /* output since the last ~w began */
    int col0;                 /* the next byte starts a line (for the tag) */
} port;

static port P[2];
static int focus = 0, phases, verbose, fast;
static int ringing = -1;      /* index of the port being rung */
static int line_up;           /* both ends on the line */
static long ring_clock;
static double noise_amp;
static long sim_ms;
static int net;               /* --net, --listen or --peer: one modem, its line over TCP */

static void put(const char *s, int n) { fwrite(s, 1, (size_t)n, stdout); fflush(stdout); }

static double gauss(void)
{
    double u = (rand() + 1.0) / (RAND_MAX + 2.0), v = (rand() + 1.0) / (RAND_MAX + 2.0);
    return sqrt(-2 * log(u)) * cos(6.283185307179586 * v);
}

static void port_out(void *ctx, const sm_u8 *d, sm_i32 n)
{
    port *p = (port *)ctx;
    sm_i32 i;
    if (p->echo && sm_hayes_online(p->h)) {
        for (i = 0; i < n && p->nback < (int)sizeof p->back; i++) p->back[p->nback++] = d[i];
        return;
    }
    for (i = 0; i < n; i++) {
        if (p->nseen == (int)sizeof p->seen - 1) {
            memmove(p->seen, p->seen + 4096, (size_t)(p->nseen - 4096));
            p->nseen -= 4096;
        }
        p->seen[p->nseen++] = (char)d[i];
    }
    p->seen[p->nseen] = 0;
    if (p == &P[focus]) { put((const char *)d, (int)n); return; }
    if (p->echo) return;
    for (i = 0; i < n; i++) {
        char tag[8];
        if (d[i] == '\r' || d[i] == '\n') { p->col0 = 1; continue; }
        if (p->col0) { sprintf(tag, "\r\n[%c] ", p->name); put(tag, 6); p->col0 = 0; }
        put((const char *)&d[i], 1);
    }
}

/* ---- the network line: two instances, one modem each ------------------------------ */
#ifdef HAVE_NET
/* Messages: a type byte, a 16-bit little-endian length, the payload. */
#define M_HELLO 'C'           /* the caller, first: MAGIC */
#define M_ANSWER 'K'          /* the called modem went off hook: audio starts */
#define M_AUDIO 'A'           /* one block, SM_BLOCK little-endian 16-bit samples */
#define M_HANGUP 'H'
#define M_BUSY 'B'
#define MAGIC "synthmodem-line 1"
enum { NS_IDLE, NS_CALLING, NS_RINGING, NS_UP };

static sock_t lsock = BADSOCK, csock = BADSOCK;
static int nstate, fail_pending;
static char peer_default[128];
static unsigned char rbuf[1024]; static int rlen;

static void net_close(void)
{
    if (csock != BADSOCK) closesock(csock);
    csock = BADSOCK; nstate = NS_IDLE; rlen = 0;
}

static int net_send(int type, const unsigned char *d, int n)
{
    unsigned char b[3 + 2 * SM_BLOCK];
    int off = 0, r;
    b[0] = (unsigned char)type; b[1] = (unsigned char)(n & 255); b[2] = (unsigned char)(n >> 8);
    if (n) memcpy(b + 3, d, (size_t)n);
    while (off < n + 3) {
        r = (int)send(csock, (const char *)b + off, n + 3 - off, 0);
        if (r <= 0) return 0;
        off += r;
    }
    return 1;
}

/* Wait up to wait_ms for one whole message: 1 got it, 0 not yet, -1 the line is gone. */
static int net_recv(int *type, unsigned char *d, int *n, long wait_ms)
{
    for (;;) {
        fd_set rs; struct timeval tv; int r, len;
        if (rlen >= 3) {
            len = rbuf[1] | (rbuf[2] << 8);
            if (len > (int)sizeof rbuf - 3) return -1;
            if (rlen >= 3 + len) {
                *type = rbuf[0]; *n = len;
                memcpy(d, rbuf + 3, (size_t)len);
                memmove(rbuf, rbuf + 3 + len, (size_t)(rlen - 3 - len));
                rlen -= 3 + len;
                return 1;
            }
        }
        FD_ZERO(&rs); FD_SET(csock, &rs);
        tv.tv_sec = wait_ms / 1000; tv.tv_usec = (wait_ms % 1000) * 1000;
        if (select((int)csock + 1, &rs, 0, 0, &tv) <= 0) return 0;
        r = (int)recv(csock, (char *)rbuf + rlen, (int)sizeof rbuf - rlen, 0);
        if (r <= 0) return -1;
        rlen += r;
    }
}

static int net_listen(int port)
{
    struct sockaddr_in a;
    int one = 1;
    lsock = socket(AF_INET, SOCK_STREAM, 0);
    if (lsock == BADSOCK) return 0;
    setsockopt(lsock, SOL_SOCKET, SO_REUSEADDR, (const char *)&one, sizeof one);
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_ANY); a.sin_port = htons((unsigned short)port);
    if (bind(lsock, (struct sockaddr *)&a, sizeof a) != 0 || listen(lsock, 2) != 0) return 0;
    return 1;
}

/* "host:port" or "host"; the default port is 6400 */
static sock_t net_connect(const char *spec)
{
    char host[128]; const char *c = strrchr(spec, ':');
    int port = c ? atoi(c + 1) : 6400, one = 1;
    struct sockaddr_in a; struct hostent *he; sock_t s;
    size_t hl = c ? (size_t)(c - spec) : strlen(spec);
    if (hl >= sizeof host) return BADSOCK;
    memcpy(host, spec, hl); host[hl] = 0;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET; a.sin_port = htons((unsigned short)port);
    a.sin_addr.s_addr = inet_addr(host);
    if (a.sin_addr.s_addr == INADDR_NONE) {
        if (!(he = gethostbyname(host)) || he->h_addrtype != AF_INET) return BADSOCK;
        memcpy(&a.sin_addr, he->h_addr_list[0], 4);
    }
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == BADSOCK) return BADSOCK;
    if (connect(s, (struct sockaddr *)&a, sizeof a) != 0) { closesock(s); return BADSOCK; }
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
    return s;
}

/* A dial string names a host when it has a dot, a colon or a letter. */
static int is_host(const char *n)
{
    for (; *n; n++) if (*n == '.' || *n == ':' || (*n >= 'a' && *n <= 'z') || (*n >= 'A' && *n <= 'Z')) return 1;
    return 0;
}

static int net_dial(port *p, const char *number)
{
    const char *to = is_host(number) ? number : peer_default;
    char b[200];
    if (!*to) { put("\r\n{no --peer, and the number is not a host}", 44); return SM_LINE_FAIL; }
    sprintf(b, "\r\n{%c dials %.60s}", p->name, to);
    if (phases) put(b, (int)strlen(b));
    csock = net_connect(to);
    if (csock == BADSOCK) { fail_pending = 1; return SM_LINE_RINGING; }   /* NO CARRIER at the next block */
    if (!net_send(M_HELLO, (const unsigned char *)MAGIC, (int)strlen(MAGIC))) { net_close(); fail_pending = 1; }
    else nstate = NS_CALLING;
    return SM_LINE_RINGING;
}

static void net_hangup(void)
{
    if (csock == BADSOCK) return;
    net_send(M_HANGUP, 0, 0);
    net_close();
}

/* calls arriving, and the far end's control messages while there is no audio */
static void net_service(port *p)
{
    unsigned char d[1024]; int type, n, r;
    if (fail_pending) { fail_pending = 0; sm_hayes_line_dropped(p->h); }
    if (lsock != BADSOCK) {
        fd_set rs; struct timeval tv;
        FD_ZERO(&rs); FD_SET(lsock, &rs); tv.tv_sec = 0; tv.tv_usec = 0;
        if (select((int)lsock + 1, &rs, 0, 0, &tv) > 0) {
            sock_t s = accept(lsock, 0, 0);
            int one = 1;
            if (s != BADSOCK) {
                if (csock != BADSOCK || sm_hayes_offhook(p->h)) {     /* one call at a time */
                    unsigned char h[3]; h[0] = M_BUSY; h[1] = h[2] = 0;
                    send(s, (const char *)h, 3, 0); closesock(s);
                } else {
                    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&one, sizeof one);
                    csock = s; nstate = NS_CALLING;   /* until its hello: not yet ringing */
                    ring_clock = sim_ms - 6000;
                }
            }
        }
    }
    while (csock != BADSOCK && nstate != NS_UP) {
        r = net_recv(&type, d, &n, 0);
        if (r == 0) break;
        if (r < 0 || type == M_HANGUP) { net_close(); sm_hayes_line_dropped(p->h); break; }
        if (type == M_HELLO && n == (int)strlen(MAGIC) && !memcmp(d, MAGIC, (size_t)n) && !sm_hayes_offhook(p->h))
            nstate = NS_RINGING;
        else if (type == M_ANSWER) { nstate = NS_UP; sm_hayes_line_up(p->h); }
        else if (type == M_BUSY) { net_close(); sm_hayes_line_busy(p->h); }
    }
    if (nstate == NS_RINGING && sim_ms - ring_clock >= 6000) { ring_clock = sim_ms; sm_hayes_ring(p->h); }
}

/* one 20 ms block with the far end in another process */
static void net_step(void)
{
    static float out[SM_BLOCK], in[SM_BLOCK];
    static sm_i16 pcm[SM_BLOCK];
    unsigned char d[1024];
    port *p = &P[0];
    int i, type, n, r;
    net_service(p);
    if (sm_hayes_offhook(p->h)) sm_hayes_tx(p->h, out, SM_BLOCK);
    else { memset(out, 0, sizeof out); sm_hayes_tick(p->h, 20); }
    memset(in, 0, sizeof in);
    if (nstate == NS_UP) {
        sm_float_to_s16(out, pcm, SM_BLOCK);
        for (i = 0; i < SM_BLOCK; i++) {
            d[2 * i] = (unsigned char)(pcm[i] & 255); d[2 * i + 1] = (unsigned char)((pcm[i] >> 8) & 255);
        }
        r = net_send(M_AUDIO, d, 2 * SM_BLOCK) ? 0 : -1;
        while (r == 0) {        /* the far end's block of the same instant */
            r = net_recv(&type, d, &n, 30000);
            if (r == 1 && type != M_AUDIO) r = type == M_HANGUP ? -1 : 0;
            else if (r == 0) r = -1;          /* 30 s of silence from a peer in a call: gone */
        }
        if (r < 0) { net_close(); sm_hayes_line_dropped(p->h); }
        else {
            for (i = 0; i < SM_BLOCK; i++)
                pcm[i] = 2 * i + 1 < n ? (sm_i16)(d[2 * i] | (d[2 * i + 1] << 8)) : 0;
            sm_s16_to_float(pcm, in, SM_BLOCK);
        }
    }
    if (sm_hayes_offhook(p->h)) {
        if (noise_amp) for (i = 0; i < SM_BLOCK; i++) in[i] += (float)(noise_amp * gauss());
        sm_hayes_rx(p->h, in, SM_BLOCK);
    }
    if (p->nback) {
        sm_i32 room = sm_hayes_dte_room(p->h), m = p->nback < room ? p->nback : room;
        sm_hayes_from_dte(p->h, p->back, m);
        memmove(p->back, p->back + m, (size_t)(p->nback - m));
        p->nback -= (int)m;
    }
    sim_ms += 20;
}
#endif

static int port_dial(void *ctx, const char *number)
{
    port *p = (port *)ctx;
    char b[128];
#ifdef HAVE_NET
    if (net) return net_dial(p, number);
#endif
    sprintf(b, "\r\n{%c dials %.60s}", p->name, number);
    if (phases) put(b, (int)strlen(b));
    if (sm_hayes_offhook(p->other->h)) return SM_LINE_RINGING;   /* the next block hears it busy */
    ringing = (int)(p->other - P);
    ring_clock = sim_ms;
    sm_hayes_ring(p->other->h);
    return SM_LINE_RINGING;
}

static int port_answer(void *ctx)
{
    port *p = (port *)ctx;
#ifdef HAVE_NET
    if (net) {
        if (nstate == NS_RINGING) {
            if (net_send(M_ANSWER, 0, 0)) nstate = NS_UP; else net_close();
        }
        return 1;
    }
#endif
    if (ringing == (int)(p - P)) {
        ringing = -1; line_up = 1;
        sm_hayes_line_up(p->other->h);
    }
    return 1;
}

static void port_hangup(void *ctx)
{
    port *p = (port *)ctx;
#ifdef HAVE_NET
    if (net) { net_hangup(); return; }
#endif
    if (ringing == (int)(p->other - P)) { ringing = -1; sm_hayes_line_dropped(p->other->h); }
    if (line_up) { line_up = 0; sm_hayes_line_dropped(p->other->h); }
}

static void port_event(void *ctx, const sm_modem_event *e)
{
    port *p = (port *)ctx;
    if (!phases) return;
    if (e->type == SM_EVT_PHASE)
        fprintf(stderr, "{%c %6.2fs %s phase %d %s}\n", p->name, sim_ms / 1000.0,
                sm_protocol_name(e->phase->protocol), e->phase->phase, e->phase->signal ? e->phase->signal : "");
    else if (e->type == SM_EVT_FAILED || e->type == SM_EVT_CARRIER_LOST)
        fprintf(stderr, "{%c %6.2fs %s: %s}\n", p->name, sim_ms / 1000.0,
                e->type == SM_EVT_FAILED ? "failed" : "carrier lost", e->reason ? e->reason : "");
}

static void logger(void *ctx, int level, const char *tag, const char *msg)
{
    (void)ctx; (void)level;
    fprintf(stderr, "[%7.2fs %s] %s\n", sim_ms / 1000.0, tag, msg);
}

/* one 20 ms block of line time */
static void step(void)
{
    static float out[2][SM_BLOCK], in[SM_BLOCK];
    int k, i;
    /* a caller that dialled a busy line: the far end is off hook and not ringing */
    for (k = 0; k < 2; k++) {
        port *p = &P[k];
        if (sm_hayes_offhook(p->h) && !line_up && ringing != (int)(p->other - P) && sm_hayes_offhook(p->other->h)
            && !sm_hayes_modem(p->h))
            sm_hayes_line_busy(p->h);
    }
    if (ringing >= 0 && sim_ms - ring_clock >= 6000) { ring_clock = sim_ms; sm_hayes_ring(P[ringing].h); }
    for (k = 0; k < 2; k++) {
        if (sm_hayes_offhook(P[k].h)) sm_hayes_tx(P[k].h, out[k], SM_BLOCK);
        else { memset(out[k], 0, sizeof out[k]); sm_hayes_tick(P[k].h, 20); }
    }
    for (k = 0; k < 2; k++) {
        if (!sm_hayes_offhook(P[k].h)) continue;
        for (i = 0; i < SM_BLOCK; i++)
            in[i] = (float)((line_up ? out[1 - k][i] : 0.0f) + (noise_amp ? noise_amp * gauss() : 0.0));
        sm_hayes_rx(P[k].h, in, SM_BLOCK);
    }
    for (k = 0; k < 2; k++) if (P[k].nback) {
        sm_i32 room = sm_hayes_dte_room(P[k].h), n = P[k].nback < room ? P[k].nback : room;
        sm_hayes_from_dte(P[k].h, P[k].back, n);
        memmove(P[k].back, P[k].back + n, (size_t)(P[k].nback - n));
        P[k].nback -= (int)n;
    }
    sim_ms += 20;
}

static void line_step(void)
{
#ifdef HAVE_NET
    if (net) { net_step(); return; }
#endif
    step();
}

static void help(void)
{
    static const char *t =
        "\r\nsmconsole: ~a / ~b drive modem A or B, ~w TEXT waits for TEXT, ~s N passes N s, ~+ escapes, ~q quits."
        "\r\nTry: ATDT5551234 on A, ATA on B (or start with --echo).  AT&V shows settings.\r\n";
    static const char *tn =
        "\r\nsmconsole, one modem on a network line: ATD HOST:PORT calls another smconsole --listen;"
        "\r\n~w TEXT waits for TEXT, ~s N passes N s, ~+ escapes, ~q quits.  AT&V shows settings.\r\n";
    if (net) t = tn;
    put(t, (int)strlen(t));
}

static void usage(void)
{
    fprintf(stderr,
        "usage: smconsole [--echo] [--fast] [--phases] [-v] [--noise DBM0] [--twowire]\n"
        "  --echo      modem B auto-answers (S0=1) and echoes what it receives\n"
        "  --fast      run the line as fast as the CPU allows, not in real time\n"
        "  --phases    report each modem's handshake phases on stderr\n"
        "  -v          the modems' log on stderr\n"
        "  --noise N   white noise on the line at N dBm0 (e.g. -50)\n"
        "  --twowire   2-wire line model (echo and loss) at each modem\n");
    fprintf(stderr,
        "  --net       one modem on a network line: ATD HOST[:PORT] calls another smconsole\n"
        "  --listen P  the same, and it answers calls on TCP port P\n"
        "  --peer H:P  one modem; any number dialled calls H:P (ATD HOST:PORT works too)\n"
        "  on a network line, --echo makes this modem the auto-answering echo\n");
}

int main(int argc, char **argv)
{
    sm_hayes_io io;
    sm_config base;
    char meta[256]; int nmeta = -1, line_start = 1, eof = 0, failed = 0, prev_cr = 0;
    long wait_until = -1, pass_until = -1, t0;
    int escape = 0;
    char wait_for[200];
    int k, echo_b = 0, twowire = 0, listen_port = 0, nports = 2;

    for (k = 1; k < argc; k++) {
        if (!strcmp(argv[k], "--echo")) echo_b = 1;
        else if (!strcmp(argv[k], "--fast")) fast = 1;
        else if (!strcmp(argv[k], "--phases")) phases = 1;
        else if (!strcmp(argv[k], "-v")) verbose = 1;
        else if (!strcmp(argv[k], "--twowire")) twowire = 1;
        else if (!strcmp(argv[k], "--noise") && k + 1 < argc)
            noise_amp = sqrt(0.5) * POW(10.0, (atof(argv[++k]) - 3.17) / 20.0);
#ifdef HAVE_NET
        else if (!strcmp(argv[k], "--net")) net = 1;
        else if (!strcmp(argv[k], "--listen") && k + 1 < argc) { net = 1; listen_port = atoi(argv[++k]); }
        else if (!strcmp(argv[k], "--peer") && k + 1 < argc) {
            net = 1; strncpy(peer_default, argv[++k], sizeof peer_default - 1);
        }
#else
        else if (!strcmp(argv[k], "--net") || !strcmp(argv[k], "--listen") || !strcmp(argv[k], "--peer")) {
            fprintf(stderr, "smconsole: no network line in this build\n");
            return 2;
        }
#endif
        else { usage(); return 2; }
    }
#ifdef HAVE_NET
    if (net) {
#  ifdef PLAT_WIN
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { fprintf(stderr, "smconsole: no Winsock\n"); return 2; }
#  else
        signal(SIGPIPE, SIG_IGN);     /* a peer gone mid-send is a dropped line, not a crash */
#  endif
        if (listen_port && !net_listen(listen_port)) {
            fprintf(stderr, "smconsole: cannot listen on port %d\n", listen_port);
            return 2;
        }
        nports = 1;
    }
#endif
    if (verbose) sm_set_logger(logger, 0, SM_LOG_INFO);
    stdin_tty = isatty(0);
    term_raw();

    memset(&io, 0, sizeof io);
    io.dial = port_dial; io.answer = port_answer; io.hangup = port_hangup;
    io.to_dte = port_out; io.event = port_event;
    sm_config_default(&base, SM_V90);
    base.two_wire.enabled = twowire;
    for (k = 0; k < nports; k++) {
        P[k].name = (char)('A' + k);
        P[k].other = &P[1 - k];
        P[k].col0 = 1;
        P[k].h = sm_hayes_new(&io, &P[k]);
        sm_hayes_set_config(P[k].h, &base);
    }
    if (echo_b) {
        static const sm_u8 s0[] = "ATS0=1S2=128&W\r";   /* answer; never take +++ from the line; ATZ keeps it */
        port *e = &P[nports - 1];     /* B, or the one modem on a network line */
        e->echo = 1;
        sm_hayes_from_dte(e->h, s0, (sm_i32)strlen((const char *)s0));
    }
    if (stdin_tty) help();
    t0 = wall_ms();

    for (;;) {
        int c, flat = fast || !stdin_tty;
#ifdef HAVE_NET
        if (net && nstate != NS_UP) flat = 0;   /* no call up: nothing to hurry, and the far end runs in real time */
#endif
        /* line time: real time, or flat out with --fast or while a script waits */
        if (flat) { line_step(); t0 = wall_ms() - sim_ms; }
        else {
            long due = wall_ms() - t0;
            int n = 0;
            while (sim_ms < due && n++ < 25) line_step();
            if (sim_ms >= due) nap();
            if (sim_ms < due - 1000) t0 += due - sim_ms;   /* a slow CPU: fall behind gracefully */
        }
        if (wait_until >= 0) {
            if (strstr(P[focus].seen, wait_for)) { wait_until = -1; P[focus].nseen = 0; P[focus].seen[0] = 0; continue; }
            if (sim_ms >= wait_until) {
                fprintf(stderr, "\n[smconsole: timed out waiting for \"%s\"]\n", wait_for);
                failed = 1; wait_until = -1;
            }
            continue;
        }
        if (pass_until >= 0) { if (sim_ms >= pass_until) pass_until = -1; continue; }
        if (escape == 1) {
            static const sm_u8 plus[] = "+++";
            sm_hayes_from_dte(P[focus].h, plus, 3);
            escape = 0; pass_until = sim_ms + 1200;
            continue;
        }
        if (eof == 2) break;
        if (eof) { pass_until = sim_ms + 1000; eof = 2; continue; }   /* let the last command land */
        c = key_poll(flat ? 0 : 2);
        if (c == -2) { eof = 1; continue; }
        if (c < 0) continue;
        if (!stdin_tty) {           /* piped: CR, LF and CR LF each end one line */
            if (c == '\n') { if (prev_cr) { prev_cr = 0; continue; } c = '\r'; }
            else prev_cr = c == '\r';
        }
        if (nmeta >= 0) {
            if (c == '\r' || c == '\n') {
                meta[nmeta] = 0; nmeta = -1; line_start = 1;
                if (stdin_tty) put("\r\n", 2);
                switch (meta[0]) {
                case '~': {     /* ~~TEXT: the line itself, with its tilde */
                    meta[nmeta = (int)strlen(meta)] = '\r';
                    sm_hayes_from_dte(P[focus].h, (const sm_u8 *)meta, nmeta + 1);
                    nmeta = -1;
                    break;
                }
                case 'a': case 'A': focus = 0; put("[A]\r\n", 5); break;
                case 'b': case 'B':
                    if (nports < 2) { put("[one modem on a network line]\r\n", 32); break; }
                    focus = 1; put("[B]\r\n", 5); break;
                case 'q': case 'Q': goto done;
                case 'w': case 'W': {
                    const char *t = meta + 1;
                    while (*t == ' ') t++;
                    strncpy(wait_for, t, sizeof wait_for - 1); wait_for[sizeof wait_for - 1] = 0;
                    if (strstr(P[focus].seen, wait_for)) { P[focus].nseen = 0; P[focus].seen[0] = 0; break; }
                    wait_until = sim_ms + 60000;
                    break;
                }
                case '+': escape = 1; pass_until = sim_ms + 1200; break;
                case 's': case 'S': pass_until = sim_ms + (long)(atof(meta + 1) * 1000); break;
                default: help();
                }
                continue;
            }
            if ((c == 8 || c == 127) && nmeta) { nmeta--; if (stdin_tty) put("\b \b", 3); continue; }
            if (nmeta < (int)sizeof meta - 1) meta[nmeta++] = (char)c;
            if (stdin_tty) { char e = (char)c; put(&e, 1); }
            continue;
        }
        if (c == '#' && line_start && !stdin_tty) {      /* a script comment */
            while ((c = key_poll(0)) != '\n' && c != '\r' && c != -2) ;
            if (c == -2) eof = 1;
            continue;
        }
        if (c == '~' && line_start) {
            nmeta = 0;
            if (stdin_tty) put("~", 1);
            continue;
        }
        line_start = c == '\r' || c == '\n';
        {
            sm_u8 b = (sm_u8)c;
            sm_hayes_from_dte(P[focus].h, &b, 1);
        }
    }
done:
    for (k = 0; k < nports; k++) sm_hayes_free(P[k].h);
#ifdef HAVE_NET
    if (net) { net_hangup(); if (lsock != BADSOCK) closesock(lsock); }
#endif
    put("\r\n", 2);
    return failed;
}
