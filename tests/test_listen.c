/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Listening to calls, in virtual time, with the speaker's output captured:
 *   - a port dials as a phone line hears it: dial tone, then DTMF;
 *   - ATM1 hears the call until carrier, ATM0 nothing, ATM2 all of it;
 *   - each audio call is recorded to a stereo WAV file, ring-back and all;
 *   - BUSY is followed by the busy tone;
 *   - data calls (bypass) play no tones and are not recorded;
 *   - which dial strings are phone numbers.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "audio.h"
#include "exchange.h"
#include "log.h"
#include "loop.h"
#include "phonebook.h"
#include "port.h"
#include "record.h"
#include "speaker.h"
#include "tones.h"
#include "test.h"
#include "harness.h"

#define MS(n) ((long)(n) * 8)

static harness H[4];
static sm2_audio *cap;

static long heard(void) { long n; sm2_audio_captured(cap, &n); return n; }

static double energy(const float *x, long n)
{
    double e = 0;
    long i;
    for (i = 0; i < n; i++) e += (double)x[i] * x[i];
    return e;
}

/* The share of a stretch's energy at f: about 1 for a pure tone, about a
 * half for each of a pair at the same level. */
static double share(const float *x, long n, double f)
{
    double c = 2 * cos(2 * 3.14159265358979 * f / 8000), s1 = 0, s2 = 0, e = energy(x, n), p;
    long i;
    if (n <= 0 || e <= 0) return 0;
    for (i = 0; i < n; i++) { double s0 = x[i] + c * s1 - s2; s2 = s1; s1 = s0; }
    p = s1 * s1 + s2 * s2 - c * s1 * s2;
    return 2 * p / ((double)n * e);
}

static int pair_at(const float *x, long n, double f1, double f2)
{
    double a = share(x, n, f1), b = share(x, n, f2);
    if (a > 0.3 && b > 0.3) return 1;
    fprintf(stderr, "wanted %.0f + %.0f Hz: shares %.2f and %.2f\n", f1, f2, a, b);
    return 0;
}

static sm2_port *mkport(sm2_exchange *x, sm2_cfg *c, int i, const char *name)
{
    char err[300], sec[80];
    sm2_port *p;
    snprintf(sec, sizeof sec, "port %s", name);
    p = sm2_port_new(x, name, c, sec, err, sizeof err);
    if (!p) { fprintf(stderr, "%s\n", err); exit(1); }
    memset(&H[i], 0, sizeof H[i]);
    h_attach(&H[i], sm2_exchange_loop(x), p);
    sm2_port_init(p);
    return p;
}

static void hang_up(int i)
{
    wait_ms(&H[i], 1200);
    sm2_port_from_dte(H[i].port, (const unsigned char *)"+++", 3);
    wait_ms(&H[i], 1200);
    CHECK(run_until(&H[i], "ATH\r", "OK", 5));
    wait_ms(&H[i], 200);       /* the call is let go on the next tick */
}

/* ---- a WAV file the recorder wrote ---- */
typedef struct { int channels, rate, bits; long frames; float *l, *r; } wav_t;

static unsigned le16(const unsigned char *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }
static unsigned long le32(const unsigned char *p) { return le16(p) | (unsigned long)le16(p + 2) << 16; }

static int read_wav(const char *path, wav_t *w)
{
    unsigned char h[44], fr[4];
    long i, size;
    FILE *f = fopen(path, "rb");
    memset(w, 0, sizeof *w);
    if (!f) { fprintf(stderr, "no file %s\n", path); return -1; }
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fread(h, 1, 44, f) != 44 || memcmp(h, "RIFF", 4) || memcmp(h + 8, "WAVEfmt ", 8) || memcmp(h + 36, "data", 4)) {
        fclose(f);
        return -1;
    }
    w->channels = (int)le16(h + 22);
    w->rate = (int)le32(h + 24);
    w->bits = (int)le16(h + 34);
    w->frames = (long)(le32(h + 40) / 4);
    if ((long)le32(h + 4) != size - 8 || (long)le32(h + 40) != size - 44) { fclose(f); return -1; }
    w->l = (float *)calloc((size_t)w->frames + 1, sizeof(float));
    w->r = (float *)calloc((size_t)w->frames + 1, sizeof(float));
    for (i = 0; i < w->frames && fread(fr, 1, 4, f) == 4; i++) {
        w->l[i] = (short)le16(fr) / 32768.0f;
        w->r[i] = (short)le16(fr + 2) / 32768.0f;
    }
    fclose(f);
    return 0;
}

static void free_wav(wav_t *w) { free(w->l); free(w->r); }

int main(void)
{
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_exchange *x;
    sm2_loop *loop;
    sm2_speaker *spk;
    sm2_recorder *rec;
    sm2_port *a, *b, *da, *db;
    char err[300], last[512];
    const float *s;
    long n0, n1, n;
    wav_t w;

    sm2_plat_init();
    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);

    /* ---- dial strings ---- */
    CHECK(sm2_is_phone_number("555-1234"));
    CHECK(sm2_is_phone_number("1 (800) 555-0199"));
    CHECK(sm2_is_phone_number("*70,5551234"));
    CHECK(!sm2_is_phone_number("bbs.example.com:23"));
    CHECK(!sm2_is_phone_number("10.0.0.1"));
    CHECK(!sm2_is_phone_number("echo"));
    CHECK(!sm2_is_phone_number(""));

    CHECK(sm2_cfg_load_string(c,
        "[phonebook]\n"
        "1 = echo\n"
        "2 = port:b\n"
        "4 = port:db\n"
        "[service echo]\nnodes = 1\n"
        "[record]\ndir = sm2test-rec\n"
        "[port a]\ninit = +MS=V22B\n"
        "[port b]\ninit = S0=3+MS=V22B\n"
        "[port da]\nbypass = yes\nspeed = 9600\n"
        "[port db]\nbypass = yes\ninit = S0=1\n", "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    loop = sm2_loop_new(1);
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    CHECK(x != NULL);
    if (!x) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    CHECK(sm2_exchange_tones(x));
    cap = sm2_audio_capture();
    spk = sm2_speaker_with(x, cap, 0);
    sm2_exchange_set_speaker(x, spk);
    rec = sm2_recorder_new(x, c, err, sizeof err);
    CHECK(rec != NULL);
    a = mkport(x, c, 0, "a");
    b = mkport(x, c, 1, "b");
    da = mkport(x, c, 2, "da");
    db = mkport(x, c, 3, "db");
    wait_ms(&H[0], 100);

    /* ---- ATM1 (the factory setting): dialling, then the call until carrier ---- */
    CHECK(heard() == 0);
    CHECK(run_until(&H[0], "ATDT1\r", "CONNECT 2400", 40));
    s = sm2_audio_captured(cap, &n0);
    CHECK(n0 > MS(1500));
    CHECK(pair_at(s + MS(100), MS(600), 350, 440));             /* dial tone */
    CHECK(pair_at(s + MS(805), MS(85), 697, 1209));             /* the DTMF "1" */
    CHECK(energy(s + MS(905), MS(80)) < 1e-6);                  /* the gap after it */
    CHECK(energy(s + MS(1000), n0 - MS(1000)) > 1.0);           /* the modems' handshake */
    wait_ms(&H[0], 1500);
    n1 = heard();
    CHECK(n1 - n0 < MS(400));                                   /* quiet once connected */
    hang_up(0);
    CHECK(sm2_recorder_files(rec) == 1);
    snprintf(last, sizeof last, "%s", sm2_recorder_last(rec));
    CHECK(read_wav(last, &w) == 0);
    CHECK(w.channels == 2 && w.rate == 8000 && w.bits == 16);
    CHECK(w.frames > MS(3000));
    CHECK(energy(w.l, w.frames) > 1.0);                         /* the caller's modem */
    CHECK(energy(w.r, w.frames) > 1.0);                         /* the echo's */
    free_wav(&w);

    /* ---- ATM0: nothing ---- */
    n0 = heard();
    CHECK(run_until(&H[0], "ATM0DT1\r", "CONNECT 2400", 40));
    CHECK(heard() == n0);
    hang_up(0);
    CHECK(sm2_recorder_files(rec) == 2);                        /* recorded all the same */

    /* ---- ATM2: the whole call ---- */
    n0 = heard();
    CHECK(run_until(&H[0], "ATM2DT1\r", "CONNECT 2400", 40));
    n1 = heard();
    wait_ms(&H[0], 1000);
    s = sm2_audio_captured(cap, &n);
    CHECK(n - n1 > MS(900));
    CHECK(energy(s + n1, n - n1) > 0.1);
    hang_up(0);
    CHECK(run_until(&H[0], "ATM1\r", "OK", 5));

    /* ---- BUSY, then the busy tone ---- */
    CHECK(run_until(&H[0], "ATDT1\r", "CONNECT 2400", 40));     /* the echo's one node */
    n0 = heard();
    CHECK(run_until(&H[1], "ATDT1\r", "BUSY", 10));
    wait_ms(&H[1], 2500);
    s = sm2_audio_captured(cap, &n);
    CHECK(n - n0 > MS(2500));
    CHECK(pair_at(s + n - MS(1000), MS(500), 480, 620));        /* the last on-burst */
    hang_up(0);

    /* ---- ring-back, in the recording: port b answers on the third ring ---- */
    CHECK(run_until(&H[0], "ATDT2\r", "CONNECT 2400", 40));
    hang_up(0);
    snprintf(last, sizeof last, "%s", sm2_recorder_last(rec));
    CHECK(read_wav(last, &w) == 0);
    CHECK(w.frames > MS(13000));
    CHECK(pair_at(w.r + MS(100), MS(1800), 440, 480));          /* 2 s on */
    CHECK(energy(w.r + MS(2100), MS(3800)) < 1e-4);             /* 4 s off */
    CHECK(pair_at(w.r + MS(6100), MS(1800), 440, 480));         /* and again */
    free_wav(&w);

    /* ---- a data call: no tones, no recording ---- */
    n0 = heard();
    n1 = sm2_recorder_files(rec);
    CHECK(run_until(&H[2], "ATDT4\r", "CONNECT 9600", 10));
    CHECK(heard() == n0);
    CHECK(sm2_recorder_files(rec) == n1);
    hang_up(2);

    sm2_port_free(a);
    sm2_port_free(b);
    sm2_port_free(da);
    sm2_port_free(db);
    sm2_exchange_free(x);
    sm2_speaker_free(spk);
    sm2_recorder_free(rec);
    sm2_loop_free(loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);
    return TEST_DONE();
}
