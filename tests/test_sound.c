/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * A sound card as a phone line, in virtual time, with a fake card whose
 * clock runs 300 ppm fast and a modem wired to it:
 *   - the DTMF detector against the digits the ports dial with;
 *   - the resampler: unchanged at ratio 1, the right count off it;
 *   - the modem dials the echo with DTMF and connects; the line follows the
 *     card's clock both ways; the modem goes quiet and the line hangs up;
 *   - a number nobody has: busy, then dial tone again;
 *   - a port calls sound:card, the modem answers, and they connect.
 */
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "dtmf.h"
#include "exchange.h"
#include "far.h"
#include "jbuf.h"
#include "log.h"
#include "loop.h"
#include "phonebook.h"
#include "port.h"
#include "resamp.h"
#include "sound.h"
#include "tones.h"
#include "test.h"
#include "harness.h"

static double PPM = 300.0;

/* ---- the fake card and the modem on it ---- */

typedef enum { M_IDLE, M_DIAL, M_ORIG, M_ANSWER, M_QUIET } modem_mode;

typedef struct {
    sm2_loop *loop;
    long long t0;
    double due;                            /* card frames owed since t0 */
    unsigned long long frames;             /* card frames run */
    float cap[16000]; int ncap;            /* captured, not yet read */
    float play[16000]; int nplay;          /* queued to play */
    int written, underruns;
    float heard_peak;                      /* the loudest the modem heard, idle or not */
    modem_mode mode;
    sm2_dialer dialer;
    sm2_far fm;
    int fm_live;
    long connected_bps;
    char got[256]; int ngot;
    int lost;
} fake_card;

static fake_card card;

static void f_connected(void *ctx, long bps) { (void)ctx; card.connected_bps = bps; }
static void f_data(void *ctx, const unsigned char *d, int n)
{
    (void)ctx;
    if (n > (int)sizeof card.got - 1 - card.ngot) n = (int)sizeof card.got - 1 - card.ngot;
    memcpy(card.got + card.ngot, d, (size_t)n);
    card.ngot += n;
    card.got[card.ngot] = 0;
}
static void f_lost(void *ctx, const char *why) { (void)ctx; (void)why; card.lost = 1; }

static void modem_start(modem_mode m, const char *number)
{
    static const sm2_far_sink SINK = { f_connected, f_data, f_lost, NULL };
    if (card.fm_live) { sm2_far_done(&card.fm); card.fm_live = 0; }
    card.connected_bps = 0;
    card.ngot = 0;
    card.got[0] = 0;
    card.lost = 0;
    card.mode = m;
    if (m == M_DIAL) sm2_dialer_start(&card.dialer, number, 1000, 70, 2000);
    if (m == M_ORIG || m == M_ANSWER) {
        sm2_far_init(&card.fm, m == M_ORIG ? SM_ORIGINATE : SM_ANSWER, 0, "modem", &SINK);
        card.fm_live = 1;
    }
}

/* One block of the card's own time: play to the modem, record from it. */
static void card_block(void)
{
    float in[SM_BLOCK], out[SM_BLOCK];
    int i;
    memset(in, 0, sizeof in);
    {   /* the card plays what is queued, silence when nothing is */
        int k = card.nplay < SM_BLOCK ? card.nplay : SM_BLOCK;
        if (k < SM_BLOCK && card.written) card.underruns++;
        memcpy(in, card.play, (size_t)k * sizeof(float));
        memmove(card.play, card.play + k, (size_t)(card.nplay - k) * sizeof(float));
        card.nplay -= k;
    }
    for (i = 0; i < SM_BLOCK; i++) if (fabsf(in[i]) > card.heard_peak) card.heard_peak = fabsf(in[i]);
    memset(out, 0, sizeof out);
    switch (card.mode) {
    case M_DIAL:
        if (!sm2_dialer_run(&card.dialer, out, SM_BLOCK)) modem_start(M_ORIG, NULL);
        break;
    case M_ORIG:
    case M_ANSWER:
        sm2_far_audio_tx(&card.fm, out, SM_BLOCK);
        sm2_far_audio_rx(&card.fm, in, SM_BLOCK);
        break;
    default:
        break;
    }
    if (card.ncap + SM_BLOCK <= (int)(sizeof card.cap / sizeof card.cap[0])) {
        memcpy(card.cap + card.ncap, out, sizeof out);
        card.ncap += SM_BLOCK;
    }
    card.frames += SM_BLOCK;
}

/* The card's clock now, in frames; it runs in blocks, as a callback does. */
static double card_run(void)
{
    double want = (double)(sm2_loop_now(card.loop) - card.t0) * 8.0 * (1.0 + PPM * 1e-6);
    while (card.frames + SM_BLOCK <= want) card_block();
    return want;
}

static int c_read(void *dev, float *out, int n)
{
    (void)dev;
    card_run();
    if (n > card.ncap) n = card.ncap;
    memcpy(out, card.cap, (size_t)n * sizeof(float));
    memmove(card.cap, card.cap + n, (size_t)(card.ncap - n) * sizeof(float));
    card.ncap -= n;
    return n;
}

static void c_write(void *dev, const float *s, int n)
{
    (void)dev;
    if (n > (int)(sizeof card.play / sizeof card.play[0]) - card.nplay) n = (int)(sizeof card.play / sizeof card.play[0]) - card.nplay;
    memcpy(card.play + card.nplay, s, (size_t)n * sizeof(float));
    card.nplay += n;
    card.written = 1;
}

static void c_clock(void *dev, double *frames, double *pending)
{
    (void)dev;
    *frames = card_run();
    *pending = card.nplay - (*frames - (double)card.frames);
    if (*pending < 0) *pending = 0;
}
static void c_close(void *dev) { (void)dev; if (card.fm_live) sm2_far_done(&card.fm); card.fm_live = 0; }

static const sm2_sound_dev_ops CARD = { c_read, c_write, c_clock, c_close };

static void *open_fake(const char *playback, const char *capture, int latency_ms,
                       const sm2_sound_dev_ops **ops, char *err, int errlen)
{
    (void)playback; (void)capture; (void)err; (void)errlen;
    (void)latency_ms;
    card.t0 = sm2_loop_now(card.loop);
    *ops = &CARD;
    return &card;
}

/* ---- checks on their own ---- */

static void dtmf_check(void)
{
    sm2_dialer dl;
    sm2_dtmf d;
    float b[SM_BLOCK];
    char o[64], all[64] = "";
    int more = 1, i;
    sm2_dialer_start(&dl, "0123456789*#ABCD", 100, 70, 500);
    sm2_dtmf_init(&d);
    for (i = 0; i < 400; i++) {
        if (more) more = sm2_dialer_run(&dl, b, SM_BLOCK);
        else memset(b, 0, sizeof b);
        sm2_dtmf_feed(&d, b, SM_BLOCK, o, sizeof o);
        strcat(all, o);
    }
    CHECK(!strcmp(all, "0123456789*#ABCD"));
    /* dial tone, ring-back and busy are not digits */
    {
        sm2_tone t;
        int k;
        for (k = SM2_TONE_DIAL; k <= SM2_TONE_BUSY; k++) {
            sm2_tone_start(&t, (sm2_tone_kind)k);
            sm2_dtmf_init(&d);
            all[0] = 0;
            for (i = 0; i < 300; i++) {
                memset(b, 0, sizeof b);
                sm2_tone_add(&t, b, SM_BLOCK);
                sm2_dtmf_feed(&d, b, SM_BLOCK, o, sizeof o);
                strcat(all, o);
            }
            CHECK(all[0] == 0);
        }
    }
}

static void resamp_check(void)
{
    sm2_resamp *r = sm2_resamp_new();
    float in[SM_BLOCK], out[SM_BLOCK * 2];
    long total_in = 0, total_out = 0;
    int i, k, n, same = 1;
    for (k = 0; k < 100; k++) {
        for (i = 0; i < SM_BLOCK; i++) in[i] = (float)sin((total_in + i) * 0.3);
        n = sm2_resamp_run(r, in, SM_BLOCK, 1.0, out, SM_BLOCK * 2);
        for (i = 0; i < n; i++)
            if (out[i] != (float)sin((total_out + i) * 0.3)) same = 0;
        total_in += SM_BLOCK;
        total_out += n;
    }
    CHECK(same);                                        /* unchanged, held 8 back */
    CHECK(total_out == total_in - SM2_INTERP_HALF);
    total_out = 0;
    for (k = 0; k < 1000; k++) total_out += sm2_resamp_run(r, in, SM_BLOCK, 1.001, out, SM_BLOCK * 2);
    CHECK(labs(total_out - 160160) < 20);              /* 1000 ppm more */
    sm2_resamp_free(r);
}

/* ---- the line ---- */

static sm2_exchange *X;
static int connected(void *ctx) { (void)ctx; return card.connected_bps > 0; }
static int echoed(void *ctx) { return strstr(card.got, (const char *)ctx) != NULL; }
static int no_calls(void *ctx) { (void)ctx; return sm2_exchange_ncalls(X) == 0; }

int main(void)
{
    static harness h;
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_sound *line;
    sm2_port *port;
    char err[300];
    double cap_ppm, play_ppm;
    int queued, slips;

    sm2_log_init(getenv("V") ? SM_LOG_INFO : SM_LOG_WARN);
    if (getenv("PPM")) PPM = atof(getenv("PPM"));
    dtmf_check();
    resamp_check();

    sm2_cfg_load_string(c,
        "[phonebook]\n5551234 = echo\n7 = sound:card\n999 = port:nobody\n"
        "[sound card]\nlatency = 60\nhangup = 4\n"
        "[port a]\n", "t", err, sizeof err);
    pb = sm2_phonebook_new(c, err, sizeof err);
    CHECK(pb != NULL);
    card.loop = sm2_loop_new(1);
    X = sm2_exchange_new(card.loop, pb, c, err, sizeof err);
    CHECK(X != NULL);
    sm2_sound_set_opener(open_fake);
    line = sm2_sound_new(X, "card", c, "sound card", err, sizeof err);
    if (!line) { fprintf(stderr, "%s\n", err); return 1; }
    port = sm2_port_new(X, "a", c, "port a", err, sizeof err);
    h_attach(&h, card.loop, port);
    sm2_port_init(port);

    /* idle: dial tone on the line */
    wait_ms(&h, 3000);
    CHECK(card.heard_peak > 0.05f);

    /* the modem dials the echo and connects */
    modem_start(M_DIAL, "5551234");
    CHECK(run_cond(&h, connected, NULL, 60));
    CHECK(sm2_exchange_ncalls(X) == 1);
    sm2_far_write(&card.fm, (const unsigned char *)"over the sound card", 19);
    CHECK(run_cond(&h, echoed, (void *)"over the sound card", 20));
    wait_ms(&h, 20000);                                  /* let both clock loops settle */
    sm2_sound_clock(line, &cap_ppm, &play_ppm, &queued, &slips);
    if (getenv("V") || fabs(cap_ppm - PPM) >= 5 || fabs(play_ppm - PPM) >= 5)
        fprintf(stderr, "card +%.0f ppm: capture %+.1f ppm, playback %+.1f ppm, %d queued, %d underruns, %d slips, %ld bps\n",
                PPM, cap_ppm, play_ppm, queued, card.underruns, slips, card.connected_bps);
    CHECK(fabs(cap_ppm - PPM) < 5);
    CHECK(fabs(play_ppm - PPM) < 5);
    CHECK(abs(queued - 480) < 8);
    CHECK(card.underruns == 0 && slips == 0);
    CHECK(card.connected_bps >= 24000);
    card.ngot = 0;
    sm2_far_write(&card.fm, (const unsigned char *)"still in step", 13);
    CHECK(run_cond(&h, echoed, (void *)"still in step", 20));

    /* the modem goes quiet: the line hangs up */
    modem_start(M_QUIET, NULL);
    CHECK(run_cond(&h, no_calls, NULL, 30));

    /* a number that leads nowhere: busy, then dial tone again; then the call again */
    wait_ms(&h, 3000);
    modem_start(M_DIAL, "999");
    wait_ms(&h, 6000);
    CHECK(sm2_exchange_ncalls(X) == 0);
    wait_ms(&h, 6000);
    modem_start(M_DIAL, "5551234");
    CHECK(run_cond(&h, connected, NULL, 60));
    modem_start(M_QUIET, NULL);
    CHECK(run_cond(&h, no_calls, NULL, 30));
    wait_ms(&h, 3000);

    /* a port calls the line; the modem on it answers */
    CHECK(run_until(&h, "AT+MS=V32B\r", "OK", 2));
    sm2_port_from_dte(port, (const unsigned char *)"ATDT7\r", 6);
    wait_ms(&h, 3000);
    CHECK(sm2_exchange_ncalls(X) == 1);
    modem_start(M_ANSWER, NULL);
    CHECK(run_until(&h, NULL, "CONNECT", 40));
    sm2_port_from_dte(port, (const unsigned char *)"from the port", 13);
    CHECK(run_cond(&h, echoed, (void *)"from the port", 10));
    sm2_far_write(&card.fm, (const unsigned char *)"from the card", 13);
    CHECK(run_until(&h, NULL, "from the card", 10));
    wait_ms(&h, 1200);
    CHECK(run_until(&h, "+++", "OK", 5));
    CHECK(run_until(&h, "ATH\r", "OK", 5));
    CHECK(run_cond(&h, no_calls, NULL, 30));

    sm2_sound_free(line);
    sm2_port_free(port);
    sm2_exchange_free(X);
    sm2_loop_free(card.loop);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);
    return TEST_DONE();
}
