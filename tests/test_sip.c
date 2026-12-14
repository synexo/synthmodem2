/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * SIP lines, on one loop in virtual time over UDP on this machine:
 *   - messages, SDP and digest on their own (RFC 2617's worked example);
 *   - two exchanges, A calling B: the echo across mu-law RTP, a busy echo,
 *     a number B does not know, port to port with B hanging up, a call out
 *     through an account registered at B, and V.32bis, V.34 and V.90;
 *   - a hand-written caller that offers only A-law, gets its answer, sends
 *     no audio and is hung up on; and one that gives up while it rings;
 *   - a registrar that challenges, checks the digest, and wants a refresh.
 */
#include <stdlib.h>
#include <string.h>
#include "exchange.h"
#include "log.h"
#include "loop.h"
#include "md5.h"
#include "net.h"
#include "phonebook.h"
#include "port.h"
#include "sip.h"
#include "sipmsg.h"
#include "test.h"
#include "harness.h"

static harness H[5];
static sm2_loop *loop;

static void type(int i, const char *s) { sm2_port_from_dte(H[i].port, (const unsigned char *)s, (int)strlen(s)); }

static sm2_port *mkport(sm2_exchange *x, sm2_cfg *c, int i, const char *name)
{
    char err[300], sec[80];
    sm2_port *p;
    snprintf(sec, sizeof sec, "port %s", name);
    p = sm2_port_new(x, name, c, sec, err, sizeof err);
    if (!p) { fprintf(stderr, "%s\n", err); exit(1); }
    memset(&H[i], 0, sizeof H[i]);
    h_attach(&H[i], loop, p);
    sm2_port_init(p);
    return p;
}

static void hang_up(int i)
{
    wait_ms(&H[i], 1200);
    type(i, "+++");
    wait_ms(&H[i], 1200);
    CHECK(run_until(&H[i], "ATH\r", "OK", 5));
}

static int idle(sm2_exchange *xa, sm2_exchange *xb)
{
    wait_ms(&H[0], 300);
    return sm2_exchange_ncalls(xa) == 0 && sm2_exchange_ncalls(xb) == 0;
}

static int seen(int i, const char *s) { return strstr(H[i].seen, s) != NULL; }
typedef struct { int a, b; const char *sa, *sb; } both_t;
static int both_seen(void *ctx)
{
    both_t *w = (both_t *)ctx;
    return seen(w->a, w->sa) && seen(w->b, w->sb);
}
static int run_both(int a, const char *sa, int b, const char *sb, int secs)
{
    both_t w;
    w.a = a; w.b = b; w.sa = sa; w.sb = sb;
    if (run_cond(&H[a], both_seen, &w, secs)) return 1;
    fprintf(stderr, "wanted \"%s\" and \"%s\", saw:\n[%s]\n[%s]\n", sa, sb, H[a].seen, H[b].seen);
    return 0;
}

/* ---- a hand-written SIP agent: a caller, or a registrar ---- */

#define FAKE_MSGS 32
typedef struct {
    sm2_sock s, rtp;
    int port, rtp_port;
    int registrar;
    char msg[FAKE_MSGS][4096];
    sm2_addr from[FAKE_MSGS];
    int n;
    int challenged, registered, bad_auth, unregistered;
    char last_expires[16];
} fake_t;

static fake_t F;

/* A response to the message in raw, copying what a response copies. */
static void fake_respond(fake_t *f, const char *raw, const sm2_addr *to, const char *status, const char *extra)
{
    sip_msg *m = (sip_msg *)malloc(sizeof *m);
    char out[4096];
    sip_buf b;
    if (!m) abort();
    if (sip_parse(m, raw, (int)strlen(raw)) == 0) {
        sip_buf_init(&b, out, sizeof out);
        sip_add(&b, "SIP/2.0 %s\r\nVia: %s;received=127.0.0.1\r\nFrom: %s\r\n", status, sip_get(m, "Via"), sip_get(m, "From"));
        if (sip_param(sip_get(m, "To"), "tag", NULL, 0)) sip_add(&b, "To: %s\r\n", sip_get(m, "To"));
        else sip_add(&b, "To: %s;tag=fk1\r\n", sip_get(m, "To"));
        sip_add(&b, "Call-ID: %s\r\nCSeq: %s\r\n%sContent-Length: 0\r\n\r\n", sip_get(m, "Call-ID"), sip_get(m, "CSeq"),
                extra ? extra : "");
        sm2_udp_send(f->s, out, b.len, to);
    }
    free(m);
}

/* A digest parameter from an Authorization value. */
static void dparam(const char *v, const char *name, char *out, int len)
{
    char key[40];
    const char *p;
    int n = 0;
    out[0] = 0;
    snprintf(key, sizeof key, "%s=", name);
    for (p = v; (p = strstr(p, key)) != NULL; p++)
        if (p == v || p[-1] == ' ' || p[-1] == ',') break;
    if (!p) return;
    p += strlen(key);
    if (*p == '"') { p++; while (p[n] && p[n] != '"' && n < len - 1) n++; }
    else while (p[n] && p[n] != ',' && p[n] != ' ' && n < len - 1) n++;
    memcpy(out, p, (size_t)n);
    out[n] = 0;
}

static void registrar(fake_t *f, const char *raw, const sm2_addr *from)
{
    sip_msg *m = (sip_msg *)malloc(sizeof *m);
    const char *auth;
    if (!m) abort();
    if (sip_parse(m, raw, (int)strlen(raw)) || !m->request || strcmp(m->method, "REGISTER")) { free(m); return; }
    snprintf(f->last_expires, sizeof f->last_expires, "%s", sip_get(m, "Expires") ? sip_get(m, "Expires") : "");
    if (!strcmp(f->last_expires, "0")) { f->unregistered++; free(m); fake_respond(f, raw, from, "200 OK", NULL); return; }
    auth = sip_get(m, "Authorization");
    if (!auth) {
        f->challenged++;
        free(m);
        fake_respond(f, raw, from, "401 Unauthorized",
                     "WWW-Authenticate: Digest realm=\"test\", nonce=\"n0nce\", qop=\"auth\", algorithm=MD5\r\n");
        return;
    }
    {
        char user[64], uri[128], nc[16], cnonce[64], resp[40], ha1[33], ha2[33], want[33], t[512];
        dparam(auth, "username", user, sizeof user);
        dparam(auth, "uri", uri, sizeof uri);
        dparam(auth, "nc", nc, sizeof nc);
        dparam(auth, "cnonce", cnonce, sizeof cnonce);
        dparam(auth, "response", resp, sizeof resp);
        snprintf(t, sizeof t, "%s:test:secret", user);
        sm2_md5_hex(t, ha1);
        snprintf(t, sizeof t, "REGISTER:%s", uri);
        sm2_md5_hex(t, ha2);
        snprintf(t, sizeof t, "%s:n0nce:%s:%s:auth:%s", ha1, nc, cnonce, ha2);
        sm2_md5_hex(t, want);
        free(m);
        if (strcmp(user, "alice") || strcmp(resp, want)) { f->bad_auth++; fake_respond(f, raw, from, "403 Forbidden", NULL); return; }
        f->registered++;
        fake_respond(f, raw, from, "200 OK", "Expires: 60\r\n");
    }
}

static void fake_read(void *ctx, sm2_sock s)
{
    fake_t *f = (fake_t *)ctx;
    char d[4096];
    sm2_addr from;
    int n;
    (void)s;
    while ((n = sm2_udp_recv(f->s, d, sizeof d - 1, &from)) >= 0) {
        d[n] = 0;
        if (n <= 4) continue;                       /* keepalive */
        if (f->n < FAKE_MSGS) { memcpy(f->msg[f->n], d, (size_t)n + 1); f->from[f->n] = from; f->n++; }
        if (f->registrar) registrar(f, d, &from);
    }
}

static void fake_open(fake_t *f, int registrar_mode)
{
    char err[200];
    memset(f, 0, sizeof *f);
    f->registrar = registrar_mode;
    f->s = sm2_udp_bind("127.0.0.1", 0, err, sizeof err);
    f->rtp = sm2_udp_bind("127.0.0.1", 0, err, sizeof err);
    f->port = sm2_sock_local_port(f->s);
    f->rtp_port = sm2_sock_local_port(f->rtp);
    sm2_loop_watch(loop, f->s, fake_read, f);
}

static void fake_close(fake_t *f)
{
    sm2_loop_unwatch(loop, f->s);
    sm2_sock_close(f->s);
    sm2_sock_close(f->rtp);
}

/* The index of the first message that starts with prefix, or -1. */
static int fake_find(const fake_t *f, const char *prefix)
{
    int i;
    for (i = 0; i < f->n; i++)
        if (!strncmp(f->msg[i], prefix, strlen(prefix))) return i;
    return -1;
}
typedef struct { const char *a, *b; } want2;
static int fake_has(void *ctx)
{
    want2 *w = (want2 *)ctx;
    return fake_find(&F, w->a) >= 0 && (!w->b || fake_find(&F, w->b) >= 0);
}
static int wait_fake(const char *a, const char *b, int secs)
{
    want2 w;
    int i;
    w.a = a; w.b = b;
    if (run_cond(&H[0], fake_has, &w, secs)) return 1;
    fprintf(stderr, "wanted \"%s\"%s%s; the agent got %d:\n", a, b ? " and " : "", b ? b : "", F.n);
    for (i = 0; i < F.n; i++) fprintf(stderr, "---\n%.300s\n", F.msg[i]);
    return 0;
}

static void fake_invite_from(int bport, const char *number, const char *callid, const char *media,
                             const char *from, const char *extra);
static void fake_invite(int bport, const char *number, const char *callid, const char *media)
{
    fake_invite_from(bport, number, callid, media, "<sip:tester@127.0.0.1>", "");
}

static void fake_invite_from(int bport, const char *number, const char *callid, const char *media,
                             const char *from, const char *extra)
{
    char body[512], out[2048];
    sm2_addr to;
    char err[100];
    int bl;
    sm2_resolve4("127.0.0.1", bport, &to, err, sizeof err);
    bl = snprintf(body, sizeof body,
        "v=0\r\no=- 1 1 IN IP4 127.0.0.1\r\ns=-\r\nc=IN IP4 127.0.0.1\r\nt=0 0\r\nm=audio %d RTP/AVP %s\r\n",
        F.rtp_port, media);
    snprintf(out, sizeof out,
        "INVITE sip:%s@127.0.0.1:%d SIP/2.0\r\n"
        "Via: SIP/2.0/UDP 127.0.0.1:%d;branch=z9hG4bK%s;rport\r\n"
        "Max-Forwards: 70\r\nFrom: %s;tag=t1\r\nTo: <sip:%s@127.0.0.1>\r\n"
        "Call-ID: %s\r\nCSeq: 1 INVITE\r\nContact: <sip:tester@127.0.0.1:%d>\r\n%s"
        "Content-Type: application/sdp\r\nContent-Length: %d\r\n\r\n%s",
        number, bport, F.port, callid, from, number, callid, F.port, extra, bl, body);
    sm2_udp_send(F.s, out, (int)strlen(out), &to);
}

static void fake_request(int bport, const char *method, const char *number, const char *callid,
                         const char *totag, int cseq)
{
    char out[2048], err[100];
    sm2_addr to;
    sm2_resolve4("127.0.0.1", bport, &to, err, sizeof err);
    snprintf(out, sizeof out,
        "%s sip:%s@127.0.0.1:%d SIP/2.0\r\n"
        "Via: SIP/2.0/UDP 127.0.0.1:%d;branch=z9hG4bK%s%s;rport\r\n"
        "Max-Forwards: 70\r\nFrom: <sip:tester@127.0.0.1>;tag=t1\r\nTo: <sip:%s@127.0.0.1>%s%s\r\n"
        "Call-ID: %s\r\nCSeq: %d %s\r\nContent-Length: 0\r\n\r\n",
        method, number, bport, F.port, callid, strcmp(method, "ACK") && strcmp(method, "CANCEL") ? method : "",
        number, totag ? ";tag=" : "", totag ? totag : "", callid, cseq, method);
    sm2_udp_send(F.s, out, (int)strlen(out), &to);
}

/* ---- the parts on their own ---- */

static void test_parts(void)
{
    sip_msg *m = (sip_msg *)malloc(sizeof *m);
    sip_challenge ch;
    sip_sdp sdp;
    sip_uri u;
    char out[512], v[64];
    const char *raw =
        "SIP/2.0 200 OK\r\n"
        "v: SIP/2.0/UDP 10.0.0.1:5060;branch=z9hG4bKa;rport=5062;received=1.2.3.4, SIP/2.0/UDP 10.0.0.2\r\n"
        "f: \"Bob, Jr\" <sip:bob@example.com;transport=udp>;tag=99\r\n"
        "t: <sip:alice@example.com>\r\n"
        "i: abc@host\r\n"
        "CSeq: 7 INVITE\r\n"
        "Subject: a folded\r\n  line\r\n"
        "m: <sip:bob@10.0.0.1:5070>;expires=60\r\n"
        "c: application/sdp\r\n"
        "l: 99\r\n\r\n"
        "v=0\r\no=- 1 1 IN IP4 10.0.0.1\r\ns=-\r\nc=IN IP4 10.0.0.9\r\nt=0 0\r\nm=audio 4000 RTP/AVP 8 0 101\r\n"
        "extra bytes past the length";
    if (!m) abort();
    CHECK(sip_parse(m, raw, (int)strlen(raw)) == 0);
    CHECK(!m->request && m->code == 200);
    CHECK(sip_count(m, "Via") == 2);
    CHECK(sip_param(sip_get(m, "Via"), "rport", v, sizeof v) && !strcmp(v, "5062"));
    CHECK(sip_param(sip_get(m, "From"), "tag", v, sizeof v) && !strcmp(v, "99"));
    CHECK(!sip_param(sip_get(m, "From"), "transport", v, sizeof v));   /* inside <>: the URI's */
    sip_uri_of(sip_get(m, "From"), out, sizeof out);
    CHECK(!strcmp(out, "sip:bob@example.com;transport=udp"));
    CHECK(!strcmp(sip_get(m, "Call-ID"), "abc@host"));
    CHECK(sip_cseq(m, v, sizeof v) == 7 && !strcmp(v, "INVITE"));
    CHECK(!strcmp(sip_get(m, "Subject"), "a folded line"));
    CHECK(m->blen == 99);
    CHECK(sip_sdp_parse(m->body, m->blen, &sdp) == 0);
    CHECK(!strcmp(sdp.addr, "10.0.0.9") && sdp.port == 4000 && sdp.pcma && sdp.pcmu);
    CHECK(sip_uri_parse("sip:5551234@prov.example.com:5080;transport=udp", &u) == 0);
    CHECK(!strcmp(u.user, "5551234") && !strcmp(u.host, "prov.example.com") && u.port == 5080);
    CHECK(sip_parse(m, "not sip at all\r\n\r\n", 18) != 0);

    /* RFC 2617, section 3.5 */
    CHECK(sip_challenge_parse("Digest realm=\"testrealm@host.com\", qop=\"auth,auth-int\", "
                              "nonce=\"dcd98b7102dd2f0e8b11d0f600bfb0c093\", "
                              "opaque=\"5ccc069c403ebaf9f0171e9517f40e41\"", &ch) == 0);
    sip_authorize(&ch, "GET", "/dir/index.html", "Mufasa", "Circle Of Life", 1, "0a4f113b", out, sizeof out);
    CHECK(strstr(out, "response=\"6629fae49393a05397450978507c4ef1\"") != NULL);
    CHECK(strstr(out, "nc=00000001") != NULL && strstr(out, "qop=auth") != NULL);
    CHECK(sip_challenge_parse("Digest realm=\"x\", nonce=\"y\", algorithm=SHA-512-256", &ch) != 0);
    free(m);
}

int main(void)
{
    sm2_cfg *ca = sm2_cfg_new(), *cb = sm2_cfg_new();
    sm2_phonebook *pa, *pb;
    sm2_exchange *xa, *xb;
    sm2_port *a, *a2, *bbs, *quiet;
    char err[300], conf[2048];
    int bport, i;

    sm2_plat_init();
    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);
    loop = sm2_loop_new(1);

    test_parts();

    /* ---- B: takes SIP calls on four lines, each ringing its own target as a
     * phone line rings what is plugged into it; the number a call is for only
     * says which line (an account's user), as a provider's numbers do ---- */
    CHECK(sm2_cfg_load_string(cb,
        "[sip]\nlisten = 127.0.0.1:0\nrtp = 21000-21199\ntarget = echo\n"
        "[sip account bbs]\nserver = 127.0.0.1\nuser = 2\ntarget = port:bbs\n"
        "[sip account quiet]\nserver = 127.0.0.1\nuser = 3\ntarget = port:quiet\n"
        "[sip account nowhere]\nserver = 127.0.0.1\nuser = 7\ntarget = port:nobody\n"
        "[service echo]\nnodes = 1\n"
        "[port bbs]\ninit = S0=1+MS=V22B\n"
        "[port quiet]\ninit = +VCID=1\n", "b", err, sizeof err) == 0);
    pb = sm2_phonebook_new(cb, err, sizeof err);
    xb = sm2_exchange_new(loop, pb, cb, err, sizeof err);
    CHECK(xb != NULL);
    if (!xb) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }
    bport = sm2_sip_port(sm2_exchange_sip(xb));
    CHECK(bport > 0);

    fake_open(&F, 1);

    /* ---- A: numbers go to B, straight or through an account ---- */
    snprintf(conf, sizeof conf,
        "[sip]\nlisten = 127.0.0.1:0\nrtp = 21200-21399\n"
        "[sip account b]\nserver = 127.0.0.1:%d\nuser = alice\nregister = yes\n"
        "[sip account reg]\nserver = 127.0.0.1:%d\nuser = alice\npassword = secret\nregister = yes\nexpires = 60\n"
        "[phonebook]\n"
        "5551234 = sip:5551234@127.0.0.1:%d\n"
        "9 = sip:5551234@b\n"
        "* = sip:%%s@127.0.0.1:%d\n"
        "[port a]\ninit = +MS=V22B\ncaller_number = 555-7777\ncaller_name = ALICE\n"
        "[port a2]\ninit = +MS=V22B\n"
        "[port da]\nbypass = yes\n", bport, F.port, bport, bport);
    CHECK(sm2_cfg_load_string(ca, conf, "a", err, sizeof err) == 0);
    pa = sm2_phonebook_new(ca, err, sizeof err);
    xa = sm2_exchange_new(loop, pa, ca, err, sizeof err);
    CHECK(xa != NULL);
    if (!xa) { fprintf(stderr, "%s\n", err); return TEST_DONE(); }

    a = mkport(xa, ca, 0, "a");
    a2 = mkport(xa, ca, 1, "a2");
    bbs = mkport(xb, cb, 2, "bbs");
    quiet = mkport(xb, cb, 3, "quiet");

    /* ---- A's port calls B's echo over mu-law RTP ---- */
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 2400", 40));
    CHECK(sm2_exchange_ncalls(xa) == 1 && sm2_exchange_ncalls(xb) == 1);
    type(0, "over the wire");
    CHECK(run_until(&H[0], NULL, "over the wire", 10));
    /* the echo (one node) is in use: B says 486, A's port says BUSY */
    CHECK(run_until(&H[1], "ATDT5551234\r", "BUSY", 15));
    hang_up(0);
    CHECK(idle(xa, xb));

    /* ---- port to port, through A's catch-all; B's end hangs up ---- */
    h_clear(&H[0]); h_clear(&H[2]);
    type(0, "ATDT2\r");
    CHECK(run_both(0, "CONNECT 2400", 2, "CONNECT 2400", 40));
    type(0, "from a");
    type(2, "from the bbs");
    CHECK(run_both(0, "from the bbs", 2, "from a", 10));
    h_clear(&H[0]);
    hang_up(2);
    CHECK(run_until(&H[0], NULL, "NO CARRIER", 30));
    CHECK(idle(xa, xb));

    /* ---- caller ID across SIP: the From header carries a's number and name ---- */
    h_clear(&H[0]); h_clear(&H[3]);
    type(0, "ATDT3\r");
    CHECK(run_until(&H[3], NULL, "NAME = ALICE", 20));
    CHECK(seen(3, "NMBR = 5557777\r\n"));
    type(3, "ATA\r");
    CHECK(run_both(0, "CONNECT 2400", 3, "CONNECT 2400", 40));
    hang_up(0);
    CHECK(idle(xa, xb));
    CHECK(run_until(&H[3], "ATH\r", "OK", 5));

    /* ---- numbers that go nowhere ---- */
    CHECK(run_until(&H[0], "ATDT7\r", "NO CARRIER", 15));        /* B's line 7 rings no port: 404 */
    CHECK(idle(xa, xb));

    /* ---- the accounts: registered at B, and at a registrar that challenges ---- */
    CHECK(sm2_sip_naccounts(sm2_exchange_sip(xa)) == 2);
    CHECK(sm2_sip_registered(sm2_exchange_sip(xa), "b"));
    CHECK(sm2_sip_registered(sm2_exchange_sip(xa), "reg"));
    CHECK(F.challenged >= 1 && F.registered >= 1 && F.bad_auth == 0);
    CHECK(run_until(&H[0], "ATDT9\r", "CONNECT 2400", 40));     /* out through account b */
    type(0, "through the account");
    CHECK(run_until(&H[0], NULL, "through the account", 10));
    hang_up(0);
    CHECK(idle(xa, xb));

    /* ---- faster modems through G.711 ---- */
    CHECK(run_until(&H[0], "AT+MS=V90\r", "OK", 2));
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 5", 40));   /* V.90: the digital end's levels are mu-law's */
    type(0, "digital line");
    CHECK(run_until(&H[0], NULL, "digital line", 10));
    hang_up(0);
    CHECK(idle(xa, xb));
    CHECK(run_until(&H[0], "AT+MS=V34\r", "OK", 2));
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 3", 40));
    type(0, "at full speed");
    CHECK(run_until(&H[0], NULL, "at full speed", 10));
    hang_up(0);
    CHECK(idle(xa, xb));
    CHECK(run_until(&H[0], "AT+MS=V32B\r", "OK", 2));
    CHECK(run_until(&H[0], "ATDT5551234\r", "CONNECT 14400", 40));
    type(0, "quickly now");
    CHECK(run_until(&H[0], NULL, "quickly now", 10));
    hang_up(0);
    CHECK(idle(xa, xb));

    /* ---- the registrar wants a refresh within its 60 s ---- */
    {
        int before = F.registered;
        for (i = 0; i < 70 && F.registered == before; i++) wait_ms(&H[0], 1000);
        CHECK(F.registered > before);
        CHECK(F.bad_auth == 0);
        CHECK(sm2_sip_registered(sm2_exchange_sip(xa), "reg"));
    }

    /* ---- a caller that offers only A-law, then sends no audio ---- */
    {
        fake_t *f = &F;
        int k;
        f->registrar = 0;
        f->n = 0;
        fake_invite(bport, "5551234", "alaw-1", "8");
        CHECK(wait_fake("SIP/2.0 100", "SIP/2.0 200", 10));
        k = fake_find(f, "SIP/2.0 200");
        if (k >= 0) {
            char want[64];
            CHECK(strstr(f->msg[k], "RTP/AVP 8\r\n") != NULL);
            CHECK(strstr(f->msg[k], "a=rtpmap:8 PCMA/8000") != NULL);
            snprintf(want, sizeof want, "received=127.0.0.1;rport=%d", f->port);
            CHECK(strstr(f->msg[k], want) != NULL);
            CHECK(strstr(f->msg[k], "Contact: <sip:127.0.0.1:") != NULL);
        }
        CHECK(fake_find(f, "SIP/2.0 180") >= 0);
        fake_request(bport, "ACK", "5551234", "alaw-1", "x", 1);
        /* the 200 stops once acknowledged; with no audio, B hangs up in 10 s */
        CHECK(wait_fake("BYE ", NULL, 15));
        CHECK(sm2_exchange_ncalls(xb) == 0);
        k = fake_find(f, "BYE ");
        if (k >= 0) fake_respond(f, f->msg[k], &f->from[k], "200 OK", NULL);

        /* gives up while it rings: 200 to the CANCEL, 487 to the INVITE */
        f->n = 0;
        h_clear(&H[3]);
        fake_invite(bport, "3", "cancel-1", "0 8");
        CHECK(wait_fake("SIP/2.0 180", NULL, 10));
        CHECK(run_until(&H[3], NULL, "RING", 10));
        fake_request(bport, "CANCEL", "3", "cancel-1", NULL, 1);
        CHECK(wait_fake("SIP/2.0 487", "SIP/2.0 200", 5));
        fake_request(bport, "ACK", "3", "cancel-1", "x", 1);
        CHECK(idle(xa, xb));

        /* caller ID from what the caller says: a display name, an asserted
         * identity, and a caller who withholds its number */
        f->n = 0;
        h_clear(&H[3]);
        fake_invite_from(bport, "3", "cid-1", "0", "\"Bob \\\"B\\\" Smith\" <sip:+1-555-000-1111@127.0.0.1>", "");
        CHECK(run_until(&H[3], NULL, "NAME = ", 10));
        CHECK(seen(3, "NMBR = +15550001111\r\nNAME = Bob B Smith\r\n"));
        fake_request(bport, "CANCEL", "3", "cid-1", NULL, 1);
        CHECK(wait_fake("SIP/2.0 487", NULL, 5));
        fake_request(bport, "ACK", "3", "cid-1", "x", 1);
        CHECK(idle(xa, xb));
        f->n = 0;
        h_clear(&H[3]);
        fake_invite_from(bport, "3", "cid-2", "0", "<sip:trunk@127.0.0.1>",
                         "P-Asserted-Identity: \"Carol\" <tel:+442079460000>\r\n");
        CHECK(run_until(&H[3], NULL, "NAME = ", 10));
        CHECK(seen(3, "NMBR = +442079460000\r\nNAME = Carol\r\n"));
        fake_request(bport, "CANCEL", "3", "cid-2", NULL, 1);
        CHECK(wait_fake("SIP/2.0 487", NULL, 5));
        fake_request(bport, "ACK", "3", "cid-2", "x", 1);
        CHECK(idle(xa, xb));
        f->n = 0;
        h_clear(&H[3]);
        fake_invite_from(bport, "3", "cid-3", "0", "\"Anonymous\" <sip:anonymous@anonymous.invalid>", "");
        CHECK(run_until(&H[3], NULL, "NAME = ", 10));
        CHECK(seen(3, "NMBR = P\r\nNAME = P\r\n"));
        fake_request(bport, "CANCEL", "3", "cid-3", NULL, 1);
        CHECK(wait_fake("SIP/2.0 487", NULL, 5));
        fake_request(bport, "ACK", "3", "cid-3", "x", 1);
        CHECK(idle(xa, xb));

        /* a stranger's method, OPTIONS, and a scanner */
        f->n = 0;
        fake_request(bport, "OPTIONS", "x", "opt-1", NULL, 1);
        fake_request(bport, "SUBSCRIBE", "x", "sub-1", NULL, 1);
        CHECK(wait_fake("SIP/2.0 200", "SIP/2.0 405", 5));
        f->registrar = 1;
    }

    sm2_port_free(a);
    sm2_port_free(a2);
    sm2_port_free(bbs);
    sm2_port_free(quiet);
    sm2_exchange_free(xa);                      /* says goodbye to its registrars */
    {
        char d[4096];
        sm2_addr from;
        int n;
        while ((n = sm2_udp_recv(F.s, d, sizeof d - 1, &from)) >= 0) {
            d[n] = 0;
            if (n > 4) registrar(&F, d, &from);
        }
        CHECK(F.unregistered == 1);
    }
    sm2_exchange_free(xb);
    fake_close(&F);
    sm2_loop_free(loop);
    sm2_phonebook_free(pa);
    sm2_phonebook_free(pb);
    sm2_cfg_free(ca);
    sm2_cfg_free(cb);
    sm2_plat_done();
    return TEST_DONE();
}
