/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * SIP lines (see sip.h).  SIP over UDP, as RFC 3261 has it, with what real
 * ATAs and providers need: replies go back where the request came from
 * (rport, for callers behind NAT), the audio's address is learned from the
 * first packet (symmetric RTP), registrations refresh and back off, and a
 * challenge is answered once.  The audio goes through a playout buffer that
 * follows the far end's clock (jbuf.h).
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "callerid.h"
#include "exchange.h"
#include "g711.h"
#include "jbuf.h"
#include "log.h"
#include "net.h"
#include "sip.h"
#include "sipmsg.h"

#define T1         500
#define T2         4000
#define TIMER_B    (64 * T1)       /* an INVITE nobody answers */
#define TIMER_F    (64 * T1)       /* any other request */
#define NO_AUDIO   10000           /* up, with no audio for this long: the line is dead */
#define LINGER_IN  8000            /* a dialog kept after it ended, for stray retransmissions */
#define LINGER_OUT 32000
#define KEEPALIVE  25000           /* NAT keepalive to a registrar, UDP */
#define BLOCK      160
#define MAX_ACCTS  16
#define AGENT      "synthmodem2"
#define ALLOW      "INVITE, ACK, CANCEL, BYE, OPTIONS, INFO, UPDATE, NOTIFY"
#define RATE_SLOTS 64
#define LOG_ENABLED(l) (sm2_log_level() >= (l))

static const int BACKOFF[] = { 30, 60, 120, 300, 900 };

/* ---- retransmission of one request or response ---- */

typedef enum { RTX_NONE, RTX_INVITE, RTX_ANSWER, RTX_FINAL, RTX_REQ, RTX_REG } rtx_kind;

typedef struct {
    rtx_kind kind;
    char msg[SIP_MAX_MSG];
    int len;
    sm2_addr to;
    long long next, until;
    int interval, capped;
} rtx_t;

/* ---- an account at a provider ---- */

typedef struct {
    char name[64], server[256], user[128], pass[128], domain[256], proxy[256], target[128];
    sm2_addr hop;
    int do_register, expires;
    /* registration */
    int registered, failures, tried_auth;
    long long until, next, next_keepalive;
    char call_id[64], tag[32];
    unsigned long cseq;
    sip_challenge chal;
    int have_chal, chal_proxy;
    unsigned nc;
    unsigned long pub_ip;          /* what the registrar saw (received/rport) */
    int pub_port;
    rtx_t tx;
} account;

/* ---- a call ---- */

enum { CS_INVITING, CS_EARLY, CS_RINGING, CS_UP, CS_ENDING, CS_DEAD };

typedef struct sip_call {
    sm2_end end;                   /* first: the exchange's end is the call */
    char tag[96];
    struct sm2_sip *s;
    struct sip_call *next;
    account *acct;
    int outgoing;                  /* we called them: our end answers on the exchange */
    int state;
    int gone;                      /* the exchange is done with our end */
    int got_1xx, got_final, cancel_pending, sent_cancel;
    char number[128];
    char cid_number[24], cid_name[24];   /* incoming: who is calling; outgoing: who we say we are */
    int privacy;                   /* outgoing: the caller withheld its number */
    /* the dialog */
    sm2_addr peer;                 /* incoming: the INVITE's source; outgoing: the first hop */
    char call_id[128], ltag[32], rtag[96];
    char from[512], to[512];       /* our From and To header values, our tag in from */
    unsigned long cseq;            /* our requests */
    unsigned long inv_cseq;        /* outgoing: our INVITE's; incoming: theirs */
    char ruri[400];                /* outgoing: the INVITE's request URI */
    char branch[48];               /* outgoing: the INVITE's */
    char rtarget[256];             /* their Contact */
    char routes[1024];             /* "Route: ...\r\n" lines for requests in the dialog */
    char first_route[256];
    sip_challenge chal;            /* outgoing through an account: its challenge */
    int have_chal, chal_proxy, auth_tries;
    unsigned nc;
    /* incoming: the INVITE, for responses */
    char inv[SIP_MAX_MSG + 1];
    int invlen;
    char last[SIP_MAX_MSG];        /* incoming: the last response to the INVITE; outgoing: the last ACK */
    int lastlen;
    sm2_addr last_to;
    rtx_t tx;
    /* media */
    sm2_sock rtp;
    int rtp_port;
    sm2_addr rtp_to;
    int latched;
    sm2_law law;
    unsigned short seq;
    unsigned long ts, ssrc, session;
    int marker;
    sm2_jbuf *jb;
    long long last_rx, last_get;
    unsigned long my_ip;           /* what we told them, in Contact and SDP */
    int my_port;
    long long linger_until;
} sip_call;

typedef struct { unsigned long ip; long long start; int n; } rate_slot;

struct sm2_sip {
    struct sm2_exchange *x;
    sm2_loop *loop;
    sm2_sock sock;
    int port;
    char bind_host[256];
    unsigned long public_ip;
    int rtp_lo, rtp_hi, rtp_next;
    char target[128];
    int max_calls, per_source, jitter;
    int ticker;
    account acct[MAX_ACCTS];
    int nacct;
    sip_call *calls;
    rate_slot rate[RATE_SLOTS];
};

static long long now_of(const sm2_sip *s) { return sm2_loop_now(s->loop); }

static void addr_str(const sm2_addr *a, char *buf, int len) { sm2_addr_text(a, buf, len); }

static int send_raw(sm2_sip *s, const char *m, int n, const sm2_addr *to)
{
    if (sm2_udp_send(s->sock, m, n, to) != n) {
        char a[64];
        addr_str(to, a, sizeof a);
        LOGW("sip", "could not send to %s", a);
        return -1;
    }
    if (LOG_ENABLED(SM_LOG_DEBUG)) {
        char a[64];
        int k = (int)strcspn(m, "\r\n");
        addr_str(to, a, sizeof a);
        LOGD("sip", "-> %s %.*s", a, k, m);
    }
    return 0;
}

static void rtx_start(sm2_sip *s, rtx_t *t, rtx_kind kind, const char *m, int n, const sm2_addr *to)
{
    if (n > (int)sizeof t->msg) n = (int)sizeof t->msg;
    memcpy(t->msg, m, (size_t)n);
    t->len = n;
    t->to = *to;
    t->kind = kind;
    t->interval = T1;
    t->capped = kind != RTX_INVITE;
    t->next = now_of(s) + T1;
    t->until = now_of(s) + (kind == RTX_INVITE ? TIMER_B : TIMER_F);
    send_raw(s, m, n, to);
}

/* 1 when the retransmission timed out. */
static int rtx_step(sm2_sip *s, rtx_t *t, long long now)
{
    if (t->kind == RTX_NONE) return 0;
    if (now >= t->until) return 1;
    if (now >= t->next) {
        send_raw(s, t->msg, t->len, &t->to);
        t->interval *= 2;
        if (t->capped && t->interval > T2) t->interval = T2;
        t->next = now + t->interval;
    }
    return 0;
}

/* ---- our address, as the far side should see it ---- */

static void my_addr(sm2_sip *s, const sm2_addr *to, unsigned long *ip, int *port)
{
    int i;
    *port = s->port;
    if (s->public_ip) { *ip = s->public_ip; return; }
    for (i = 0; i < s->nacct; i++)
        if (s->acct[i].pub_ip && s->acct[i].hop.ip == to->ip) {
            *ip = s->acct[i].pub_ip;
            *port = s->acct[i].pub_port;
            return;
        }
    if (sm2_route_ip(to, ip)) *ip = 0x7f000001UL;
}

static void ip_str(unsigned long ip, char *buf, int len) { sm2_ip_text(ip, buf, len); }

/* ---- the media ---- */

static void rtp_read(void *ctx, sm2_sock sk);

static int rtp_open(sip_call *c)
{
    sm2_sip *s = c->s;
    int span = (s->rtp_hi - s->rtp_lo) / 2 + 1, i;
    char why[200];
    for (i = 0; i < span; i++) {
        int p = s->rtp_next;
        s->rtp_next += 2;
        if (s->rtp_next > s->rtp_hi) s->rtp_next = s->rtp_lo;
        c->rtp = sm2_udp_bind(s->bind_host, p, why, sizeof why);
        if (c->rtp != SM2_BAD_SOCK) {
            c->rtp_port = p;
            sm2_loop_watch(s->loop, c->rtp, rtp_read, c);
            c->jb = sm2_jbuf_new(s->jitter * 8, s->jitter * 8 * 4 + 1920);
            sip_token(why, 9);
            c->ssrc = strtoul(why, NULL, 16);
            sip_token(why, 9);
            c->ts = strtoul(why, NULL, 16);
            sip_token(why, 5);
            c->seq = (unsigned short)strtoul(why, NULL, 16);
            sip_token(why, 9);
            c->session = strtoul(why, NULL, 16) & 0x7fffffffUL;
            c->marker = 1;
            return 0;
        }
    }
    LOGW(c->tag, "no free audio port in %d-%d", s->rtp_lo, s->rtp_hi);
    return -1;
}

static void rtp_close(sip_call *c)
{
    if (c->rtp != SM2_BAD_SOCK) {
        sm2_loop_unwatch(c->s->loop, c->rtp);
        sm2_sock_close(c->rtp);
        c->rtp = SM2_BAD_SOCK;
    }
    if (c->jb) {
        sm2_jbuf_stats st;
        sm2_jbuf_stats_of(c->jb, &st);
        if (st.packets)
            LOGI(c->tag, "audio: %ld packets, %ld late, %ld gaps, %ld slips, clock %+.0f ppm",
                 st.packets, st.late, st.gaps, st.slips, st.ppm);
        sm2_jbuf_free(c->jb);
        c->jb = NULL;
    }
}

static void rtp_read(void *ctx, sm2_sock sk)
{
    sip_call *c = (sip_call *)ctx;
    unsigned char d[1600];
    float v[1600];
    sm2_addr from;
    int n;
    (void)sk;
    while ((n = sm2_udp_recv(c->rtp, d, sizeof d, &from)) >= 0) {
        int off, cc, i, pt, since;
        unsigned long ts;
        if (n < 12 || (d[0] >> 6) != 2) continue;
        pt = d[1] & 0x7f;
        if (c->state != CS_UP || c->gone) continue;
        if (pt != (int)c->law) continue;           /* comfort noise, DTMF events: not ours */
        if (c->latched && (from.ip != c->rtp_to.ip || from.port != c->rtp_to.port)) continue;
        if (!c->latched) {
            if (from.ip != c->rtp_to.ip || from.port != c->rtp_to.port) {
                char a[64];
                addr_str(&from, a, sizeof a);
                LOGI(c->tag, "audio comes from %s; sending there", a);
            }
            c->rtp_to = from;
            c->latched = 1;
        }
        cc = d[0] & 15;
        off = 12 + 4 * cc;
        if (d[0] & 0x10) {
            if (n < off + 4) continue;
            off += 4 + 4 * (d[off + 2] << 8 | d[off + 3]);
        }
        if (d[0] & 0x20) n -= d[n - 1];
        if (n <= off) continue;
        ts = (unsigned long)d[4] << 24 | (unsigned long)d[5] << 16 | (unsigned long)d[6] << 8 | d[7];
        for (i = off; i < n; i++) v[i - off] = sm2_g711_decode(c->law, d[i]);
        since = -1;
        if (c->last_get) {
            long long dt = now_of(c->s) - c->last_get;
            since = dt < 0 ? 0 : dt > 200 ? 1600 : (int)(dt * 8);
        }
        sm2_jbuf_put(c->jb, ts, v, n - off, since);
        c->last_rx = now_of(c->s);
    }
}

static void rtp_send(sip_call *c, const float *in, int n)
{
    unsigned char d[12 + 4 * BLOCK];
    int i;
    if (n > 4 * BLOCK) n = 4 * BLOCK;
    if (c->rtp == SM2_BAD_SOCK || !c->rtp_to.port) return;
    d[0] = 0x80;
    d[1] = (unsigned char)((int)c->law | (c->marker ? 0x80 : 0));
    c->marker = 0;
    d[2] = (unsigned char)(c->seq >> 8);
    d[3] = (unsigned char)c->seq;
    d[4] = (unsigned char)(c->ts >> 24); d[5] = (unsigned char)(c->ts >> 16);
    d[6] = (unsigned char)(c->ts >> 8);  d[7] = (unsigned char)c->ts;
    d[8] = (unsigned char)(c->ssrc >> 24); d[9] = (unsigned char)(c->ssrc >> 16);
    d[10] = (unsigned char)(c->ssrc >> 8); d[11] = (unsigned char)c->ssrc;
    for (i = 0; i < n; i++) d[12 + i] = sm2_g711_encode(c->law, in[i]);
    sm2_udp_send(c->rtp, d, 12 + n, &c->rtp_to);
    c->seq++;
    c->ts = (c->ts + (unsigned long)n) & 0xffffffffUL;
}

/* ---- building messages ---- */

static void via_line(sip_buf *b, unsigned long ip, int port, const char *branch)
{
    char a[32];
    ip_str(ip, a, sizeof a);
    sip_add(b, "Via: SIP/2.0/UDP %s:%d;branch=z9hG4bK%s;rport\r\n", a, port, branch);
}

static void finish(sip_buf *b, const char *body, int blen)
{
    sip_add(b, "User-Agent: " AGENT "\r\nContent-Length: %d\r\n\r\n", blen);
    if (blen) sip_add(b, "%.*s", blen, body);
}

static void sdp_of(sip_call *c, sip_buf *b, int offer)
{
    char a[32];
    ip_str(c->my_ip, a, sizeof a);
    sip_sdp_build(b, a, c->rtp_port, offer ? -1 : (int)c->law, c->session);
}

/* A response to m (from src).  totag: ours, for the To header when it has none. */
static int respond(sm2_sip *s, const sip_msg *m, const sm2_addr *src, int code, const char *reason,
                   const char *totag, const char *extra, const char *body, int blen,
                   char *keep, int *keeplen)
{
    char out[SIP_MAX_MSG], rp[16], tmp[64];
    sip_buf b;
    const char *v, *to;
    int i, n = sip_count(m, "Via");
    sip_buf_init(&b, out, sizeof out);
    sip_add(&b, "SIP/2.0 %d %s\r\n", code, reason);
    for (i = 0; i < n; i++) {
        v = sip_get_n(m, "Via", i);
        if (i == 0) {
            /* the top Via, with where it really came from */
            const char *p = v;
            int has_rport = sip_param(v, "rport", rp, sizeof rp);
            sip_add(&b, "Via: ");
            while (*p) {
                const char *e = strchr(p, ';');
                int len = e ? (int)(e - p) : (int)strlen(p);
                const char *q = p;
                while (*q == ' ' || *q == ';') q++;
                if (p == v || (strncmp(q, "received", 8) && strncmp(q, "rport", 5)))
                    sip_add(&b, "%.*s", len, p);
                if (!e) break;
                p = e;
                if (p != v) { p++; sip_add(&b, ";"); }
            }
            /* a trailing ';' from a dropped parameter is harmless, but trim it */
            while (b.len && b.p[b.len - 1] == ';') b.len--;
            ip_str(src->ip, tmp, sizeof tmp);
            sip_add(&b, ";received=%s", tmp);
            if (has_rport) sip_add(&b, ";rport=%d", src->port);
            sip_add(&b, "\r\n");
        } else {
            sip_add(&b, "Via: %s\r\n", v);
        }
    }
    if (code > 100 && code < 300)
        for (i = 0; i < sip_count(m, "Record-Route"); i++)
            sip_add(&b, "Record-Route: %s\r\n", sip_get_n(m, "Record-Route", i));
    v = sip_get(m, "From");
    sip_add(&b, "From: %s\r\n", v ? v : "");
    to = sip_get(m, "To");
    if (!to) to = "";
    if (code > 100 && totag && !sip_param(to, "tag", NULL, 0)) sip_add(&b, "To: %s;tag=%s\r\n", to, totag);
    else sip_add(&b, "To: %s\r\n", to);
    v = sip_get(m, "Call-ID");
    sip_add(&b, "Call-ID: %s\r\n", v ? v : "");
    v = sip_get(m, "CSeq");
    sip_add(&b, "CSeq: %s\r\n", v ? v : "");
    if (extra) sip_add(&b, "%s", extra);
    if (body) sip_add(&b, "Content-Type: application/sdp\r\n");
    finish(&b, body, blen);
    if (b.over) { LOGW("sip", "a %d response was too long to send", code); return -1; }
    if (keep) { memcpy(keep, out, (size_t)b.len); *keeplen = b.len; }
    return send_raw(s, out, b.len, src);
}

/* ---- calls ---- */

static void call_free(sip_call *c)
{
    sip_call **pp;
    for (pp = &c->s->calls; *pp; pp = &(*pp)->next)
        if (*pp == c) { *pp = c->next; break; }
    rtp_close(c);
    free(c);
}

static void set_dead(sip_call *c)
{
    if (c->state == CS_DEAD) return;
    c->state = CS_DEAD;
    rtp_close(c);
    c->linger_until = now_of(c->s) + (c->outgoing ? LINGER_OUT : LINGER_IN);
}

/* Where requests in this dialog go. */
static void dialog_dest(sip_call *c, sm2_addr *to)
{
    sip_uri u;
    char why[200];
    const char *uri = c->first_route[0] ? c->first_route : c->rtarget;
    *to = c->peer;
    if (!c->outgoing) return;                   /* back to whoever called us */
    if (uri[0] && sip_uri_parse(uri, &u) == 0 &&
        sm2_resolve4(u.host, u.port ? u.port : 5060, to, why, sizeof why) == 0)
        return;
    *to = c->peer;
}

static void auth_line(sip_buf *b, const account *a, const sip_challenge *ch, int proxy, unsigned *nc,
                      const char *method, const char *uri)
{
    char v[1024], cnonce[24];
    sip_token(cnonce, 17);
    sip_authorize(ch, method, uri, a->user, a->pass, ++*nc, cnonce, v, sizeof v);
    sip_add(b, "%s: %s\r\n", proxy ? "Proxy-Authorization" : "Authorization", v);
}

/* A request in the dialog: BYE, or the ACK to a 2xx. */
static int dialog_request(sip_call *c, const char *method, unsigned long cseq, int keep_as_last)
{
    sm2_sip *s = c->s;
    char out[SIP_MAX_MSG], branch[24], contact[96], a[32];
    const char *uri = c->rtarget[0] ? c->rtarget : c->ruri;
    sm2_addr to;
    sip_buf b;
    dialog_dest(c, &to);
    sip_token(branch, 17);
    sip_buf_init(&b, out, sizeof out);
    sip_add(&b, "%s %s SIP/2.0\r\n", method, uri);
    via_line(&b, c->my_ip, c->my_port, branch);
    sip_add(&b, "Max-Forwards: 70\r\n%s", c->routes);
    sip_add(&b, "From: %s\r\nTo: %s\r\nCall-ID: %s\r\nCSeq: %lu %s\r\n",
            c->from, c->to, c->call_id, cseq, method);
    ip_str(c->my_ip, a, sizeof a);
    snprintf(contact, sizeof contact, "<sip:%s:%d>", a, c->my_port);
    sip_add(&b, "Contact: %s\r\n", contact);
    if (c->have_chal && c->acct && !strcmp(method, "BYE")) auth_line(&b, c->acct, &c->chal, c->chal_proxy, &c->nc, method, uri);
    finish(&b, NULL, 0);
    if (b.over) return -1;
    if (keep_as_last) {
        memcpy(c->last, out, (size_t)b.len);
        c->lastlen = b.len;
        c->last_to = to;
    }
    if (!strcmp(method, "ACK")) return send_raw(s, out, b.len, &to);
    rtx_start(s, &c->tx, RTX_REQ, out, b.len, &to);
    return 0;
}

static void send_bye(sip_call *c)
{
    LOGI(c->tag, "hanging up");
    c->state = CS_ENDING;
    dialog_request(c, "BYE", ++c->cseq, 0);
}

/* The far side is gone, or the line is dead: take our end out of the call. */
static void far_gone(sip_call *c, sm2_end_why why)
{
    sm2_call *call = c->end.call;
    if (c->gone) return;
    c->gone = 1;
    if (call && c->outgoing && sm2_call_state_of(call) == SM2_CALL_RINGING) {
        c->gone = 0;                     /* the exchange says ended(); we are gone then */
        sm2_call_refuse(call, why);
        return;
    }
    if (call) sm2_call_leave(call, &c->end);
    c->end.call = NULL;
}

/* ---- the end's operations ---- */

static void e_tx(sm2_end *e, float *out, int n)
{
    sip_call *c = (sip_call *)e;
    if (c->jb) sm2_jbuf_get(c->jb, out, n);
    else memset(out, 0, (size_t)n * sizeof *out);
    c->last_get = now_of(c->s);
}

static void e_rx(sm2_end *e, const float *in, int n)
{
    sip_call *c = (sip_call *)e;
    if (c->state != CS_UP) return;       /* ring-back stays here: the far side makes its own */
    rtp_send(c, in, n);
}

/* Incoming: the number we rang answered.  Answer the SIP call. */
static void e_answered(sm2_end *e)
{
    sip_call *c = (sip_call *)e;
    sip_msg *m;
    char body[1024], extra[160], a[32];
    sip_buf sb;
    sm2_addr src = c->peer;
    if (c->state != CS_RINGING) return;
    m = (sip_msg *)malloc(sizeof *m);
    if (!m) abort();
    if (sip_parse(m, c->inv, c->invlen)) { free(m); return; }
    sip_buf_init(&sb, body, sizeof body);
    sdp_of(c, &sb, 0);
    ip_str(c->my_ip, a, sizeof a);
    snprintf(extra, sizeof extra, "Contact: <sip:%s:%d>\r\nAllow: " ALLOW "\r\n", a, c->my_port);
    LOGI(c->tag, "answered; connecting the call");
    respond(c->s, m, &src, 200, "OK", c->ltag, extra, body, sb.len, c->last, &c->lastlen);
    free(m);
    rtx_start(c->s, &c->tx, RTX_ANSWER, c->last, c->lastlen, &src);
    c->state = CS_UP;
    c->last_rx = now_of(c->s);
}

static void send_cancel(sip_call *c)
{
    char out[SIP_MAX_MSG], a[32];
    sip_buf b;
    ip_str(c->my_ip, a, sizeof a);
    sip_buf_init(&b, out, sizeof out);
    sip_add(&b, "CANCEL %s SIP/2.0\r\n", c->ruri);
    via_line(&b, c->my_ip, c->my_port, c->branch);
    sip_add(&b, "Max-Forwards: 70\r\nFrom: %s\r\nTo: %s\r\nCall-ID: %s\r\nCSeq: %lu CANCEL\r\n",
            c->from, c->to, c->call_id, c->inv_cseq);
    finish(&b, NULL, 0);
    c->sent_cancel = 1;
    LOGI(c->tag, "cancelling the call");
    rtx_start(c->s, &c->tx, RTX_REQ, out, b.len, &c->peer);
}

static void final_to_invite(sip_call *c, int code, const char *reason)
{
    sip_msg *m = (sip_msg *)malloc(sizeof *m);
    sm2_addr src = c->peer;
    if (!m) abort();
    if (sip_parse(m, c->inv, c->invlen) == 0 &&
        respond(c->s, m, &src, code, reason, c->ltag, NULL, NULL, 0, c->last, &c->lastlen) == 0)
        rtx_start(c->s, &c->tx, RTX_FINAL, c->last, c->lastlen, &src);
    free(m);
}

static void e_ended(sm2_end *e, sm2_end_why why)
{
    sip_call *c = (sip_call *)e;
    c->end.call = NULL;
    if (c->gone) return;
    c->gone = 1;
    if (c->state == CS_DEAD || c->state == CS_ENDING) return;
    if (c->outgoing) {
        if (c->got_final) { if (c->state != CS_UP) set_dead(c); else send_bye(c); return; }
        if (c->state == CS_UP) { send_bye(c); return; }
        if (c->got_1xx) send_cancel(c);
        else c->cancel_pending = 1;      /* CANCEL once the far side says it has the INVITE */
        return;
    }
    if (c->state == CS_UP) { send_bye(c); return; }
    /* incoming, never answered: say why */
    switch (why) {
    case SM2_END_BUSY:     final_to_invite(c, 486, "Busy Here"); break;
    case SM2_END_NOANSWER: final_to_invite(c, 480, "Temporarily Unavailable"); break;
    case SM2_END_HANGUP:   final_to_invite(c, 487, "Request Terminated"); break;
    default:               final_to_invite(c, 503, "Service Unavailable"); break;
    }
    set_dead(c);
}

static const sm2_end_ops OPS = { e_tx, e_rx, NULL, NULL, NULL, NULL, e_answered, e_ended, NULL };

/* The display name of a From or P-Asserted-Identity value: "Bob" <...> or Bob <...>. */
static void display_name(const char *v, char *out, int len)
{
    char t[128];
    int n = 0;
    out[0] = 0;
    if (!v) return;
    while (*v == ' ') v++;
    if (*v == '"') {
        for (v++; *v && *v != '"' && n < (int)sizeof t - 1; v++) {
            if (*v == '\\' && v[1]) v++;
            t[n++] = *v;
        }
    } else {
        const char *lt = strchr(v, '<');
        while (lt && v < lt && n < (int)sizeof t - 1) t[n++] = *v++;
    }
    t[n] = 0;
    sm2_cid_name_from(out, len, t);
}

/* Who an INVITE is from, for caller ID: the network's asserted identity
 * when it gave one, else From; withheld under Privacy: id or as anonymous. */
static void caller_of(sip_call *c, const sip_msg *m)
{
    const char *from = sip_get(m, "From"), *pai = sip_get(m, "P-Asserted-Identity");
    const char *priv = sip_get(m, "Privacy"), *who = pai ? pai : from;
    char uri[256];
    sip_uri u;
    sip_uri_of(who, uri, sizeof uri);
    if (!strncmp(uri, "tel:", 4)) {
        char *semi = strchr(uri, ';');
        if (semi) *semi = 0;
        sm2_cid_number_from(c->cid_number, sizeof c->cid_number, uri + 4);
    } else if (!sip_uri_parse(uri, &u)) {
        char *semi = strchr(u.user, ';');
        if (semi) *semi = 0;
        sm2_cid_number_from(c->cid_number, sizeof c->cid_number, u.user);
        if (sm2_strcaseeq(u.user, "anonymous")) priv = "id";
    }
    display_name(who, c->cid_name, sizeof c->cid_name);
    if (!c->cid_name[0] && who != from) display_name(from, c->cid_name, sizeof c->cid_name);
    if (sm2_strcaseeq(c->cid_name, "anonymous")) c->cid_name[0] = 0;
    if (priv && (strstr(priv, "id") || strstr(priv, "user"))) {
        strcpy(c->cid_number, "P");
        if (!c->cid_name[0]) strcpy(c->cid_name, "P");
    }
    c->end.cid_number = c->cid_number;
    c->end.cid_name = c->cid_name;
}

static sip_call *call_new(sm2_sip *s, const char *tag, int outgoing)
{
    sip_call *c = (sip_call *)calloc(1, sizeof *c);
    if (!c) abort();
    c->s = s;
    c->outgoing = outgoing;
    c->rtp = SM2_BAD_SOCK;
    c->law = SM2_PCMU;
    snprintf(c->tag, sizeof c->tag, "%s", tag);
    c->end.ops = &OPS;
    c->end.name = c->tag;
    c->end.term = "ANSI";
    sip_token(c->ltag, 13);
    c->next = s->calls;
    s->calls = c;
    return c;
}

static sip_call *find_call(sm2_sip *s, const char *call_id)
{
    sip_call *c;
    if (!call_id) return NULL;
    for (c = s->calls; c; c = c->next)
        if (!strcmp(c->call_id, call_id)) return c;
    return NULL;
}

static account *find_acct(sm2_sip *s, const char *name)
{
    int i;
    for (i = 0; i < s->nacct; i++)
        if (sm2_strcaseeq(s->acct[i].name, name)) return &s->acct[i];
    return NULL;
}

/* ---- incoming calls ---- */

static int scanner(const sip_msg *m)
{
    static const char *const BAD[] = { "friendly-scanner", "sipvicious", "sipcli", "vaxsipuseragent",
                                       "pplsip", "sundayddr", "iwar", "sip-scan", "sipsak", NULL };
    const char *ua = sip_get(m, "User-Agent");
    char low[256];
    int i;
    if (!ua) return 0;
    for (i = 0; ua[i] && i < (int)sizeof low - 1; i++) low[i] = (char)tolower((unsigned char)ua[i]);
    low[i] = 0;
    for (i = 0; BAD[i]; i++)
        if (strstr(low, BAD[i])) return 1;
    return 0;
}

/* Ten new calls a minute from one address, at most. */
static int rate_ok(sm2_sip *s, unsigned long ip)
{
    long long now = now_of(s);
    int i, old = 0;
    for (i = 0; i < RATE_SLOTS; i++) {
        if (s->rate[i].ip == ip) {
            if (now - s->rate[i].start > 60000) { s->rate[i].start = now; s->rate[i].n = 0; }
            return ++s->rate[i].n <= 10;
        }
        if (s->rate[i].start < s->rate[old].start) old = i;
    }
    s->rate[old].ip = ip;
    s->rate[old].start = now;
    s->rate[old].n = 1;
    return 1;
}

static int calls_from(sm2_sip *s, unsigned long ip, int *total)
{
    sip_call *c;
    int n = 0;
    *total = 0;
    for (c = s->calls; c; c = c->next) {
        if (c->state == CS_DEAD) continue;
        (*total)++;
        if (!c->outgoing && c->peer.ip == ip) n++;
    }
    return n;
}

static void on_invite(sm2_sip *s, const sip_msg *m, const char *raw, int rawlen, const sm2_addr *src)
{
    char tag[96], err[200], a[64], totag[16], who[256];
    const char *dial, *v;
    sip_uri ru;
    sip_sdp sdp;
    sip_call *c;
    int total, i;

    sip_token(totag, 13);
    if (!rate_ok(s, src->ip)) return;                  /* a flood: say nothing */
    if (calls_from(s, src->ip, &total) >= s->per_source) {
        respond(s, m, src, 486, "Busy Here", totag, NULL, NULL, 0, NULL, NULL);
        return;
    }
    if (total >= s->max_calls) {
        respond(s, m, src, 503, "Service Unavailable", totag, "Retry-After: 30\r\n", NULL, 0, NULL, NULL);
        return;
    }
    if (sip_uri_parse(m->uri, &ru)) {
        respond(s, m, src, 416, "Unsupported URI Scheme", totag, NULL, NULL, 0, NULL, NULL);
        return;
    }
    if (sip_sdp_parse(m->body, m->blen, &sdp) || !sdp.port || !(sdp.pcmu || sdp.pcma)) {
        LOGI("sip", "a call that offers no G.711 audio%s; refused",
             m->blen ? "" : " (an offer only in the ACK is not taken)");
        respond(s, m, src, 488, "Not Acceptable Here", totag,
                "Warning: 305 " AGENT " \"G.711 audio is needed\"\r\n", NULL, 0, NULL, NULL);
        return;
    }
    addr_str(src, a, sizeof a);
    snprintf(tag, sizeof tag, "sip %s", a);
    c = call_new(s, tag, 0);
    snprintf(c->ltag, sizeof c->ltag, "%s", totag);
    c->peer = *src;
    snprintf(c->call_id, sizeof c->call_id, "%s", sip_get(m, "Call-ID"));
    c->inv_cseq = sip_cseq(m, NULL, 0);
    if (rawlen > SIP_MAX_MSG) rawlen = SIP_MAX_MSG;
    memcpy(c->inv, raw, (size_t)rawlen);
    c->invlen = rawlen;
    v = sip_get(m, "From");
    sip_param(v, "tag", c->rtag, sizeof c->rtag);
    snprintf(c->to, sizeof c->to, "%s", v);
    caller_of(c, m);
    v = sip_get(m, "To");
    snprintf(c->from, sizeof c->from, "%s;tag=%s", v, c->ltag);
    v = sip_get(m, "Contact");
    if (v) sip_uri_of(v, c->rtarget, sizeof c->rtarget);
    for (i = 0; i < sip_count(m, "Record-Route"); i++) {
        size_t l = strlen(c->routes);
        snprintf(c->routes + l, sizeof c->routes - l, "Route: %s\r\n", sip_get_n(m, "Record-Route", i));
    }
    c->law = sdp.pcmu ? SM2_PCMU : SM2_PCMA;
    my_addr(s, src, &c->my_ip, &c->my_port);
    if (sm2_resolve4(sdp.addr, sdp.port, &c->rtp_to, err, sizeof err)) { c->rtp_to = *src; c->rtp_to.port = sdp.port; }
    snprintf(c->number, sizeof c->number, "%s", ru.user);
    for (i = 0; i < s->nacct; i++)
        if (s->acct[i].user[0] && !strcmp(s->acct[i].user, ru.user)) { c->acct = &s->acct[i]; break; }
    /* We are an end of the call, not a provider: a line rings what it is set
     * to ring, as a phone line rings whatever is plugged into it.  The address
     * a call comes to only says which account's line rang; nothing in the
     * call chooses where it goes.  Who is calling is caller ID (caller_of). */
    dial = sm2_inbound_target(c->acct && c->acct->target[0] ? c->acct->target : s->target);
    sip_uri_of(c->to, who, sizeof who);
    LOGI(c->tag, "a call from %s on %s; ringing %s", who,
         c->acct ? c->acct->name : "the SIP line", dial);
    respond(s, m, src, 100, "Trying", NULL, NULL, NULL, 0, c->last, &c->lastlen);
    if (rtp_open(c)) {
        c->gone = 1;
        final_to_invite(c, 503, "Service Unavailable");
        set_dead(c);
        return;
    }
    c->state = CS_RINGING;
    if (!sm2_exchange_dial(s->x, &c->end, dial, err, sizeof err)) {
        LOGI(c->tag, "%s", err);
        c->gone = 1;
        c->end.call = NULL;
        final_to_invite(c, 404, "Not Found");
        set_dead(c);
        return;
    }
    {
        char extra[160], ip[32];
        ip_str(c->my_ip, ip, sizeof ip);
        snprintf(extra, sizeof extra, "Contact: <sip:%s:%d>\r\n", ip, c->my_port);
        respond(s, m, src, 180, "Ringing", c->ltag, extra, NULL, 0, c->last, &c->lastlen);
    }
}

/* ---- dispatch ---- */

static void on_request(sm2_sip *s, sip_msg *m, const char *raw, int rawlen, const sm2_addr *src);
static void on_response(sm2_sip *s, sip_msg *m, const sm2_addr *src);

static void sip_read(void *ctx, sm2_sock sk)
{
    sm2_sip *s = (sm2_sip *)ctx;
    static char d[SIP_MAX_MSG + 1];
    sip_msg *m = (sip_msg *)malloc(sizeof *m);
    sm2_addr from;
    int n;
    (void)sk;
    if (!m) abort();
    while ((n = sm2_udp_recv(s->sock, d, SIP_MAX_MSG, &from)) >= 0) {
        int i;
        for (i = 0; i < n && (d[i] == '\r' || d[i] == '\n' || d[i] == ' ' || d[i] == 0); i++) ;
        if (i == n) continue;                          /* a keepalive */
        d[n] = 0;
        if (sip_parse(m, d, n)) {
            char a[64];
            addr_str(&from, a, sizeof a);
            LOGD("sip", "unreadable datagram from %s", a);
            continue;
        }
        if (!sip_get(m, "Call-ID") || !sip_get(m, "CSeq") || !sip_get(m, "Via") ||
            !sip_get(m, "From") || !sip_get(m, "To"))
            continue;
        if (LOG_ENABLED(SM_LOG_DEBUG)) {
            char a[64];
            addr_str(&from, a, sizeof a);
            if (m->request) LOGD("sip", "<- %s %s %s", a, m->method, m->uri);
            else LOGD("sip", "<- %s %d %s", a, m->code, m->reason);
        }
        if (m->request) on_request(s, m, d, n, &from);
        else on_response(s, m, &from);
    }
    free(m);
}

static void reinvite_answer(sip_call *c, const sip_msg *m, const sm2_addr *src)
{
    char body[1024], extra[160], ip[32];
    sip_buf sb;
    sip_buf_init(&sb, body, sizeof body);
    sdp_of(c, &sb, 0);
    ip_str(c->my_ip, ip, sizeof ip);
    snprintf(extra, sizeof extra, "Contact: <sip:%s:%d>\r\n", ip, c->my_port);
    respond(c->s, m, src, 200, "OK", c->ltag, extra, body, sb.len, NULL, NULL);
}

static void on_request(sm2_sip *s, sip_msg *m, const char *raw, int rawlen, const sm2_addr *src)
{
    char totag[96], rnd[16];
    const char *meth = m->method;
    sip_call *c;
    int has_totag = sip_param(sip_get(m, "To"), "tag", totag, sizeof totag);
    unsigned long cs = sip_cseq(m, NULL, 0);
    if (scanner(m)) return;                            /* say nothing: it moves on */
    sip_token(rnd, 13);
    c = find_call(s, sip_get(m, "Call-ID"));
    if (!strcmp(meth, "INVITE")) {
        if (!c) {
            if (has_totag) respond(s, m, src, 481, "Call/Transaction Does Not Exist", rnd, NULL, NULL, 0, NULL, NULL);
            else on_invite(s, m, raw, rawlen, src);
            return;
        }
        if (!c->outgoing && !has_totag && cs == c->inv_cseq) {     /* it did not hear us: again */
            if (c->lastlen) send_raw(s, c->last, c->lastlen, src);
            return;
        }
        if (has_totag && c->state == CS_UP) { reinvite_answer(c, m, src); return; }
        respond(s, m, src, 481, "Call/Transaction Does Not Exist", rnd, NULL, NULL, 0, NULL, NULL);
        return;
    }
    if (!strcmp(meth, "ACK")) {
        if (!c) return;
        if (c->tx.kind == RTX_ANSWER || c->tx.kind == RTX_FINAL) {
            if (c->tx.kind == RTX_FINAL && c->state == CS_DEAD) c->linger_until = now_of(s) + 5000;
            c->tx.kind = RTX_NONE;
        }
        return;
    }
    if (!strcmp(meth, "BYE")) {
        if (!c || c->state == CS_DEAD) {
            respond(s, m, src, 481, "Call/Transaction Does Not Exist", rnd, NULL, NULL, 0, NULL, NULL);
            return;
        }
        respond(s, m, src, 200, "OK", c->ltag, NULL, NULL, 0, NULL, NULL);
        LOGI(c->tag, "the far side hung up");
        c->tx.kind = RTX_NONE;
        far_gone(c, SM2_END_HANGUP);
        set_dead(c);
        return;
    }
    if (!strcmp(meth, "CANCEL")) {
        if (!c) {
            respond(s, m, src, 481, "Call/Transaction Does Not Exist", rnd, NULL, NULL, 0, NULL, NULL);
            return;
        }
        respond(s, m, src, 200, "OK", c->ltag, NULL, NULL, 0, NULL, NULL);
        if (!c->outgoing && c->state == CS_RINGING) {
            LOGI(c->tag, "the far side gave up before we answered");
            final_to_invite(c, 487, "Request Terminated");
            far_gone(c, SM2_END_HANGUP);
            set_dead(c);
        }
        return;
    }
    if (!strcmp(meth, "OPTIONS")) {
        respond(s, m, src, 200, "OK", rnd, "Allow: " ALLOW "\r\nAccept: application/sdp\r\n", NULL, 0, NULL, NULL);
        return;
    }
    if (!strcmp(meth, "REGISTER")) {
        /* Some ATAs send calls only once their registration is taken, so say
         * yes.  Nothing is kept or routed by it: every call that comes in rings
         * the line's target, wherever it came from. */
        char extra[700], ex[16];
        const char *ct = sip_get(m, "Contact"), *e = sip_get(m, "Expires");
        long want = e ? atol(e) : (ct && sip_param(ct, "expires", ex, sizeof ex) ? atol(ex) : 3600);
        if (want > 3600) want = 3600;
        if (want < 0) want = 0;
        if (ct && strcmp(ct, "*")) snprintf(extra, sizeof extra, "Contact: %s;expires=%ld\r\nExpires: %ld\r\n", ct, want, want);
        else snprintf(extra, sizeof extra, "Expires: %ld\r\n", want);
        respond(s, m, src, 200, "OK", rnd, extra, NULL, 0, NULL, NULL);
        return;
    }
    if (!strcmp(meth, "INFO") || !strcmp(meth, "UPDATE") || !strcmp(meth, "NOTIFY") || !strcmp(meth, "PRACK")) {
        if (c) respond(s, m, src, 200, "OK", c->ltag, NULL, NULL, 0, NULL, NULL);
        else respond(s, m, src, 481, "Call/Transaction Does Not Exist", rnd, NULL, NULL, 0, NULL, NULL);
        return;
    }
    respond(s, m, src, 405, "Method Not Allowed", rnd, "Allow: " ALLOW "\r\n", NULL, 0, NULL, NULL);
}

/* ---- calls out ---- */

static int send_invite(sip_call *c)
{
    char out[SIP_MAX_MSG], body[1024], ip[32];
    sip_buf b, sb;
    sip_buf_init(&sb, body, sizeof body);
    sdp_of(c, &sb, 1);
    sip_token(c->branch, 17);
    c->inv_cseq = ++c->cseq;
    ip_str(c->my_ip, ip, sizeof ip);
    sip_buf_init(&b, out, sizeof out);
    sip_add(&b, "INVITE %s SIP/2.0\r\n", c->ruri);
    via_line(&b, c->my_ip, c->my_port, c->branch);
    sip_add(&b, "Max-Forwards: 70\r\nFrom: %s\r\nTo: %s\r\nCall-ID: %s\r\nCSeq: %lu INVITE\r\n",
            c->from, c->to, c->call_id, c->inv_cseq);
    sip_add(&b, "Contact: <sip:%s@%s:%d>\r\nAllow: " ALLOW "\r\n",
            c->acct ? c->acct->user : AGENT, ip, c->my_port);
    if (c->have_chal) auth_line(&b, c->acct, &c->chal, c->chal_proxy, &c->nc, "INVITE", c->ruri);
    if (c->privacy) sip_add(&b, "Privacy: id\r\n");
    sip_add(&b, "Content-Type: application/sdp\r\n");
    finish(&b, body, sb.len);
    if (b.over) return -1;
    rtx_start(c->s, &c->tx, RTX_INVITE, out, b.len, &c->peer);
    return 0;
}

/* The ACK to a final response that is not 2xx: part of the INVITE's transaction. */
static void ack_failure(sip_call *c, const sip_msg *m)
{
    char out[SIP_MAX_MSG];
    sip_buf b;
    const char *to = sip_get(m, "To");
    sip_buf_init(&b, out, sizeof out);
    sip_add(&b, "ACK %s SIP/2.0\r\n", c->ruri);
    via_line(&b, c->my_ip, c->my_port, c->branch);
    sip_add(&b, "Max-Forwards: 70\r\nFrom: %s\r\nTo: %s\r\nCall-ID: %s\r\nCSeq: %lu ACK\r\n",
            c->from, to ? to : c->to, c->call_id, c->inv_cseq);
    finish(&b, NULL, 0);
    send_raw(c->s, out, b.len, &c->peer);
}

static void on_invite_response(sip_call *c, const sip_msg *m)
{
    sm2_sip *s = c->s;
    int code = m->code;
    if (code < 200) {
        if (c->tx.kind == RTX_INVITE) c->tx.kind = RTX_NONE;
        if (code > 100 && c->state == CS_INVITING) LOGI(c->tag, "ringing at the far side");
        c->got_1xx = 1;
        if (c->state == CS_INVITING) c->state = CS_EARLY;
        if (c->cancel_pending && !c->sent_cancel) send_cancel(c);
        return;
    }
    if (code < 300) {
        sip_sdp sdp;
        char err[200];
        const char *v;
        int i, n, ok;
        if (c->got_final) {                            /* it did not hear our ACK */
            if (c->lastlen) send_raw(s, c->last, c->lastlen, &c->last_to);
            return;
        }
        c->got_final = 1;
        if (c->tx.kind == RTX_INVITE || c->tx.kind == RTX_REQ) c->tx.kind = RTX_NONE;
        v = sip_get(m, "To");
        sip_param(v, "tag", c->rtag, sizeof c->rtag);
        snprintf(c->to, sizeof c->to, "%s", v);
        v = sip_get(m, "Contact");
        if (v) sip_uri_of(v, c->rtarget, sizeof c->rtarget);
        n = sip_count(m, "Record-Route");
        c->routes[0] = c->first_route[0] = 0;
        for (i = n - 1; i >= 0; i--) {                 /* ours is the reverse order */
            size_t l = strlen(c->routes);
            v = sip_get_n(m, "Record-Route", i);
            if (i == n - 1) sip_uri_of(v, c->first_route, sizeof c->first_route);
            snprintf(c->routes + l, sizeof c->routes - l, "Route: %s\r\n", v);
        }
        ok = sip_sdp_parse(m->body, m->blen, &sdp) == 0 && sdp.port && (sdp.pcmu || sdp.pcma);
        if (ok) {
            c->law = sdp.pcmu ? SM2_PCMU : SM2_PCMA;
            if (sm2_resolve4(sdp.addr, sdp.port, &c->rtp_to, err, sizeof err)) { c->rtp_to = c->peer; c->rtp_to.port = sdp.port; }
        }
        dialog_request(c, "ACK", c->inv_cseq, 1);
        if (c->gone || !ok) {
            if (!ok) LOGW(c->tag, "the far side answered without G.711 audio; hanging up");
            else LOGI(c->tag, "answered after we gave up; hanging up");
            send_bye(c);
            if (!c->gone) far_gone(c, SM2_END_FAILED);
            return;
        }
        c->state = CS_UP;
        c->last_rx = now_of(s);
        LOGI(c->tag, "answered (%s)", c->law == SM2_PCMU ? "mu-law" : "A-law");
        if (c->end.call) sm2_call_answer(c->end.call);
        return;
    }
    ack_failure(c, m);
    if ((code == 401 || code == 407) && c->acct && c->acct->user[0] && !c->auth_tries && !c->gone) {
        const char *h = sip_get(m, code == 401 ? "WWW-Authenticate" : "Proxy-Authenticate");
        if (h && sip_challenge_parse(h, &c->chal) == 0) {
            c->auth_tries++;
            c->have_chal = 1;
            c->chal_proxy = code == 407;
            c->nc = 0;
            c->state = CS_INVITING;
            c->got_1xx = 0;
            send_invite(c);
            return;
        }
    }
    if (c->got_final) return;
    c->got_final = 1;
    c->tx.kind = RTX_NONE;
    LOGI(c->tag, "the far side: %d %s", code, m->reason);
    if (!c->gone) {
        sm2_end_why why = SM2_END_FAILED;
        if (code == 486 || code == 600 || code == 603) why = SM2_END_BUSY;
        else if (code == 408 || code == 480 || code == 487) why = SM2_END_NOANSWER;
        far_gone(c, why);
    }
    set_dead(c);
}

/* ---- registration ---- */

static void reg_send(sm2_sip *s, account *a, int expires, int once)
{
    char out[SIP_MAX_MSG], ip[32], branch[24], ruri[300];
    unsigned long me;
    int port;
    sip_buf b;
    if (a->pub_ip) { me = a->pub_ip; port = a->pub_port; }
    else my_addr(s, &a->hop, &me, &port);
    ip_str(me, ip, sizeof ip);
    sip_token(branch, 17);
    snprintf(ruri, sizeof ruri, "sip:%s", a->domain);
    sip_buf_init(&b, out, sizeof out);
    sip_add(&b, "REGISTER %s SIP/2.0\r\n", ruri);
    via_line(&b, me, port, branch);
    sip_add(&b, "Max-Forwards: 70\r\nFrom: <sip:%s@%s>;tag=%s\r\nTo: <sip:%s@%s>\r\n",
            a->user, a->domain, a->tag, a->user, a->domain);
    sip_add(&b, "Call-ID: %s\r\nCSeq: %lu REGISTER\r\n", a->call_id, ++a->cseq);
    sip_add(&b, "Contact: <sip:%s@%s:%d>\r\nExpires: %d\r\nAllow: " ALLOW "\r\n", a->user, ip, port, expires);
    if (a->have_chal) auth_line(&b, a, &a->chal, a->chal_proxy, &a->nc, "REGISTER", ruri);
    finish(&b, NULL, 0);
    if (once) send_raw(s, out, b.len, &a->hop);
    else rtx_start(s, &a->tx, RTX_REG, out, b.len, &a->hop);
}

static void reg_failed(sm2_sip *s, account *a, const char *why)
{
    int i = a->failures < 4 ? a->failures : 4;
    LOGW("sip", "account %s: registration failed (%s); trying again in %d s", a->name, why, BACKOFF[i]);
    a->failures++;
    a->tried_auth = 0;
    a->next = now_of(s) + BACKOFF[i] * 1000LL;
}

static void on_reg_response(sm2_sip *s, account *a, const sip_msg *m)
{
    long long now = now_of(s);
    char why[160];
    if (m->code < 200 || a->tx.kind != RTX_REG) return;
    a->tx.kind = RTX_NONE;
    if (m->code < 300) {
        char ex[16], rcv[64], rp[16];
        const char *via = sip_get(m, "Via"), *e = sip_get(m, "Expires");
        long grant = a->expires;
        int i;
        for (i = 0; i < sip_count(m, "Contact"); i++)
            if (sip_param(sip_get_n(m, "Contact", i), "expires", ex, sizeof ex)) { grant = atol(ex); break; }
        if (i == sip_count(m, "Contact") && e) grant = atol(e);
        if (grant < 10) grant = 10;
        a->tried_auth = 0;
        a->failures = 0;
        /* what the registrar saw: behind NAT, the address to register */
        if (via && sip_param(via, "received", rcv, sizeof rcv) && sip_param(via, "rport", rp, sizeof rp) && atoi(rp) > 0) {
            sm2_addr seen;
            if (sm2_resolve4(rcv, atoi(rp), &seen, why, sizeof why) == 0 && !s->public_ip &&
                (seen.ip != a->pub_ip || seen.port != a->pub_port)) {
                unsigned long mine;
                int mport;
                my_addr(s, &a->hop, &mine, &mport);
                if (a->pub_ip || seen.ip != mine || seen.port != mport) {
                    char t[64];
                    a->pub_ip = seen.ip;
                    a->pub_port = seen.port;
                    addr_str(&seen, t, sizeof t);
                    LOGI("sip", "account %s: the registrar sees us at %s; registering that", a->name, t);
                    reg_send(s, a, a->expires, 0);
                    return;
                }
            }
        }
        if (!a->registered) LOGI("sip", "account %s: registered for %ld s", a->name, grant);
        a->registered = 1;
        a->until = now + grant * 1000LL;
        a->next = now + grant * 800LL;
        a->next_keepalive = now + KEEPALIVE;
        return;
    }
    if (m->code == 401 || m->code == 407) {
        const char *h = sip_get(m, m->code == 401 ? "WWW-Authenticate" : "Proxy-Authenticate");
        sip_challenge ch;
        if (h && sip_challenge_parse(h, &ch) == 0 && (!a->tried_auth || ch.stale) && a->pass[0]) {
            a->chal = ch;
            a->have_chal = 1;
            a->chal_proxy = m->code == 407;
            a->nc = 0;
            a->tried_auth = 1;
            reg_send(s, a, a->expires, 0);
            return;
        }
        reg_failed(s, a, a->pass[0] ? "the password was not accepted" : "it wants a password");
        return;
    }
    snprintf(why, sizeof why, "%d %s", m->code, m->reason);
    reg_failed(s, a, why);
}

static void on_response(sm2_sip *s, sip_msg *m, const sm2_addr *src)
{
    char method[16];
    const char *cid = sip_get(m, "Call-ID");
    unsigned long cs = sip_cseq(m, method, sizeof method);
    sip_call *c;
    int i;
    (void)src;
    if (!strcmp(method, "REGISTER")) {
        for (i = 0; i < s->nacct; i++)
            if (!strcmp(s->acct[i].call_id, cid) && cs == s->acct[i].cseq) on_reg_response(s, &s->acct[i], m);
        return;
    }
    c = find_call(s, cid);
    if (!c) return;
    if (!strcmp(method, "INVITE")) {
        if (c->outgoing && cs == c->inv_cseq) on_invite_response(c, m);
        return;
    }
    if (m->code < 200) return;
    if (!strcmp(method, "BYE")) {
        if ((m->code == 401 || m->code == 407) && c->acct && c->acct->pass[0] && !c->have_chal) {
            const char *h = sip_get(m, m->code == 401 ? "WWW-Authenticate" : "Proxy-Authenticate");
            if (h && sip_challenge_parse(h, &c->chal) == 0) {
                c->have_chal = 1;
                c->chal_proxy = m->code == 407;
                c->nc = 0;
                dialog_request(c, "BYE", ++c->cseq, 0);
                return;
            }
        }
        if (c->tx.kind == RTX_REQ) c->tx.kind = RTX_NONE;
        set_dead(c);
        return;
    }
    if (!strcmp(method, "CANCEL") && c->tx.kind == RTX_REQ) c->tx.kind = RTX_NONE;   /* the 487 follows */
}

/* ---- the clock ---- */

static void tick(void *ctx, long long now)
{
    sm2_sip *s = (sm2_sip *)ctx;
    sip_call *c, *next;
    int i;
    for (c = s->calls; c; c = next) {
        next = c->next;
        if (rtx_step(s, &c->tx, now)) {
            rtx_kind k = c->tx.kind;
            c->tx.kind = RTX_NONE;
            if (k == RTX_INVITE) {
                LOGI(c->tag, "no answer from the far side");
                c->got_final = 1;
                if (!c->gone) far_gone(c, SM2_END_FAILED);
                set_dead(c);
            } else if (k == RTX_ANSWER) {
                LOGI(c->tag, "the far side never confirmed the answer");
                send_bye(c);
                far_gone(c, SM2_END_FAILED);
            } else if (k == RTX_REQ) {
                set_dead(c);
            }
        }
        if (c->state == CS_UP && !c->gone && now - c->last_rx > NO_AUDIO) {
            LOGI(c->tag, "no audio from the far side for %d s; the line is dead", NO_AUDIO / 1000);
            send_bye(c);
            far_gone(c, SM2_END_HANGUP);
        }
        if (c->state == CS_DEAD && c->gone && now >= c->linger_until) call_free(c);
    }
    for (i = 0; i < s->nacct; i++) {
        account *a = &s->acct[i];
        if (!a->do_register) continue;
        if (rtx_step(s, &a->tx, now)) {
            a->tx.kind = RTX_NONE;
            reg_failed(s, a, "no answer from the registrar");
        }
        if (a->registered && now >= a->until) {
            a->registered = 0;
            LOGW("sip", "account %s: registration lapsed", a->name);
        }
        if (a->tx.kind == RTX_NONE && now >= a->next) reg_send(s, a, a->expires, 0);
        if (a->registered && now >= a->next_keepalive) {
            send_raw(s, "\r\n\r\n", 4, &a->hop);
            a->next_keepalive = now + KEEPALIVE;
        }
    }
}

/* ---- addresses to dial ---- */

typedef struct {
    account *acct;
    char user[128], host[256];
    int port;
    sm2_addr hop;
} dest;

static int parse_dest(const sm2_sip *s, const char *addr, const char *number, dest *d, char *err, int errlen)
{
    const char *at = strrchr(addr, '@'), *h;
    char hp[256], why[200];
    size_t n;
    char *colon;
    int port;
    memset(d, 0, sizeof *d);
    if (at) {
        n = (size_t)(at - addr);
        if (n >= sizeof d->user) n = sizeof d->user - 1;
        memcpy(d->user, addr, n);
        d->user[n] = 0;
        h = at + 1;
    } else {
        h = addr;
        snprintf(d->user, sizeof d->user, "%s", number ? number : "");
    }
    snprintf(hp, sizeof hp, "%.*s", (int)strcspn(h, ";?>"), h);
    if (!hp[0]) { snprintf(err, (size_t)errlen, "sip:%s names no host", addr); return -1; }
    d->acct = find_acct((sm2_sip *)s, hp);
    if (d->acct) {
        if (!d->user[0]) { snprintf(err, (size_t)errlen, "sip:%s names no number", addr); return -1; }
        d->hop = d->acct->hop;
        snprintf(d->host, sizeof d->host, "%s", d->acct->domain);
        return 0;
    }
    colon = strrchr(hp, ':');
    port = 5060;
    if (colon) {
        port = atoi(colon + 1);
        *colon = 0;
        if (port < 1 || port > 65535) { snprintf(err, (size_t)errlen, "sip:%s: bad port", addr); return -1; }
        d->port = port;                                /* written: it goes in the URI */
    }
    snprintf(d->host, sizeof d->host, "%s", hp);
    if (sm2_resolve4(d->host, port, &d->hop, why, sizeof why)) {
        snprintf(err, (size_t)errlen, "sip:%s: %s", addr, why);
        return -1;
    }
    return 0;
}

int sm2_sip_check(const sm2_sip *s, const char *addr, char *err, int errlen)
{
    dest d;
    return parse_dest(s, addr, "0", &d, err, errlen);
}

sm2_end *sm2_sip_call(sm2_sip *s, const char *addr, const char *number,
                      const char *cid_number, const char *cid_name, char *err, int errlen)
{
    dest d;
    char tag[96], ip[32], tok[24], disp[48] = "";
    int withheld = cid_number && !strcmp(cid_number, "P");
    sip_call *c;
    if (parse_dest(s, addr, number, &d, err, errlen)) return NULL;
    if (d.acct) snprintf(tag, sizeof tag, "sip %.40s via %.40s", d.user, d.acct->name);
    else snprintf(tag, sizeof tag, "sip %.40s%s%.40s", d.user, d.user[0] ? "@" : "", d.host);
    c = call_new(s, tag, 1);
    c->state = CS_INVITING;
    c->acct = d.acct;
    c->peer = d.hop;
    c->end.max_rings = 0;
    snprintf(c->number, sizeof c->number, "%s", d.user);
    if (d.acct && d.acct->pub_ip) { c->my_ip = d.acct->pub_ip; c->my_port = d.acct->pub_port; }
    else my_addr(s, &d.hop, &c->my_ip, &c->my_port);
    ip_str(c->my_ip, ip, sizeof ip);
    sip_token(tok, 17);
    snprintf(c->call_id, sizeof c->call_id, "%s@%s", tok, ip);
    /* who we say is calling: a provider puts its own number on the call, so
     * through an account only the name (or the withholding) is ours to give */
    c->privacy = withheld;
    if (withheld) snprintf(disp, sizeof disp, "\"Anonymous\" ");
    else if (cid_name && cid_name[0]) snprintf(disp, sizeof disp, "\"%.15s\" ", cid_name);
    if (d.acct) {
        snprintf(c->ruri, sizeof c->ruri, "sip:%.127s@%.250s", d.user, d.acct->domain);
        snprintf(c->from, sizeof c->from, "%s<sip:%s@%s>;tag=%s", disp, d.acct->user, d.acct->domain, c->ltag);
    } else {
        char port[16] = "";
        if (d.port) snprintf(port, sizeof port, ":%d", d.port);
        snprintf(c->ruri, sizeof c->ruri, "sip:%.127s%s%.250s%s", d.user, d.user[0] ? "@" : "", d.host, port);
        if (withheld) snprintf(c->from, sizeof c->from, "%s<sip:anonymous@anonymous.invalid>;tag=%s", disp, c->ltag);
        else snprintf(c->from, sizeof c->from, "%s<sip:%s@%s>;tag=%s", disp,
                      cid_number && cid_number[0] && !strchr(cid_number, '#') ? cid_number : AGENT, ip, c->ltag);
    }
    snprintf(c->to, sizeof c->to, "<%s>", c->ruri);
    if (rtp_open(c)) {
        snprintf(err, (size_t)errlen, "no free audio port");
        c->gone = 1;
        call_free(c);
        return NULL;
    }
    return &c->end;
}

void sm2_sip_joined(sm2_end *e)
{
    sip_call *c = (sip_call *)e;
    LOGI(c->tag, "calling %s", c->ruri);
    if (send_invite(c)) {
        c->got_final = 1;
        far_gone(c, SM2_END_FAILED);
        set_dead(c);
    }
}

/* ---- the stack ---- */

static int yesno(const char *v, int *out)
{
    if (sm2_strcaseeq(v, "yes") || sm2_strcaseeq(v, "on") || sm2_strcaseeq(v, "true") || !strcmp(v, "1")) { *out = 1; return 0; }
    if (sm2_strcaseeq(v, "no") || sm2_strcaseeq(v, "off") || sm2_strcaseeq(v, "false") || !strcmp(v, "0")) { *out = 0; return 0; }
    return -1;
}

static int read_account(sm2_sip *s, const sm2_cfg *cfg, const char *sec, char *err, int errlen)
{
    account *a;
    const char *server = sm2_cfg_get(cfg, sec, "server", ""), *proxy = sm2_cfg_get(cfg, sec, "proxy", "");
    char host[256], why[200];
    const char *hop;
    char *colon;
    int port = 5060, bad = 0;
    long expires;
    if (s->nacct == MAX_ACCTS) { snprintf(err, (size_t)errlen, "[%s]: at most %d accounts", sec, MAX_ACCTS); return -1; }
    a = &s->acct[s->nacct];
    memset(a, 0, sizeof *a);
    snprintf(a->name, sizeof a->name, "%s", sec + 12);
    if (!server[0]) { snprintf(err, (size_t)errlen, "[%s] server: the provider's host is needed", sec); return -1; }
    snprintf(a->server, sizeof a->server, "%s", server);
    snprintf(a->proxy, sizeof a->proxy, "%s", proxy);
    snprintf(a->user, sizeof a->user, "%s", sm2_cfg_get(cfg, sec, "user", ""));
    snprintf(a->pass, sizeof a->pass, "%s", sm2_cfg_get(cfg, sec, "password", ""));
    snprintf(a->target, sizeof a->target, "%s", sm2_cfg_get(cfg, sec, "target", ""));
    snprintf(host, sizeof host, "%s", server);
    colon = strrchr(host, ':');
    if (colon) *colon = 0;
    snprintf(a->domain, sizeof a->domain, "%s", sm2_cfg_get(cfg, sec, "domain", host));
    if (yesno(sm2_cfg_get(cfg, sec, "register", "no"), &a->do_register)) {
        snprintf(err, (size_t)errlen, "[%s] register: use yes or no", sec);
        return -1;
    }
    expires = sm2_cfg_get_int(cfg, sec, "expires", 600, &bad);
    if (bad || expires < 30 || expires > 86400) { snprintf(err, (size_t)errlen, "[%s] expires: seconds, 30 to 86400", sec); return -1; }
    a->expires = (int)expires;
    if (a->do_register && !a->user[0]) { snprintf(err, (size_t)errlen, "[%s]: registering needs a user", sec); return -1; }
    hop = proxy[0] ? proxy : server;
    snprintf(host, sizeof host, "%s", hop);
    colon = strrchr(host, ':');
    if (colon) {
        port = atoi(colon + 1);
        *colon = 0;
        if (port < 1 || port > 65535) { snprintf(err, (size_t)errlen, "[%s]: bad port in %s", sec, hop); return -1; }
    }
    if (sm2_resolve4(host, port, &a->hop, why, sizeof why)) {
        snprintf(err, (size_t)errlen, "[%s] %s: %s", sec, proxy[0] ? "proxy" : "server", why);
        return -1;
    }
    sip_token(a->call_id, 25);
    sip_token(a->tag, 13);
    a->next = now_of(s);                               /* register at once */
    s->nacct++;
    return 0;
}

sm2_sip *sm2_sip_new(struct sm2_exchange *x, const sm2_cfg *cfg, char *err, int errlen)
{
    sm2_sip *s = (sm2_sip *)calloc(1, sizeof *s);
    const char *listen = "0", *rtp = "10000-10999", *pub = "";
    char why[200];
    int port, bad = 0, i, has_section = 0;
    long v;
    if (!s) abort();
    s->x = x;
    s->loop = sm2_exchange_loop(x);
    s->sock = SM2_BAD_SOCK;
    s->max_calls = 8;
    s->per_source = 4;
    s->jitter = 60;
    if (cfg) {
        for (i = 0; i < sm2_cfg_nsections(cfg); i++)
            if (!strcmp(sm2_cfg_section(cfg, i), "sip")) has_section = 1;
        listen = sm2_cfg_get(cfg, "sip", "listen", has_section ? "5060" : "0");
        rtp = sm2_cfg_get(cfg, "sip", "rtp", rtp);
        pub = sm2_cfg_get(cfg, "sip", "public", "");
        snprintf(s->target, sizeof s->target, "%s", sm2_cfg_get(cfg, "sip", "target", ""));
        v = sm2_cfg_get_int(cfg, "sip", "calls", 8, &bad);
        if (bad || v < 1 || v > 400) { snprintf(err, (size_t)errlen, "[sip] calls: a number from 1 to 400"); goto fail; }
        s->max_calls = (int)v;
        v = sm2_cfg_get_int(cfg, "sip", "calls_per_source", 4, &bad);
        if (bad || v < 1 || v > 400) { snprintf(err, (size_t)errlen, "[sip] calls_per_source: a number from 1"); goto fail; }
        s->per_source = (int)v;
        v = sm2_cfg_get_int(cfg, "sip", "jitter", 60, &bad);
        if (bad || v < 20 || v > 500) { snprintf(err, (size_t)errlen, "[sip] jitter: milliseconds, 20 to 500"); goto fail; }
        s->jitter = (int)v;
    }
    if (sm2_parse_hostport(listen, s->bind_host, sizeof s->bind_host, &port)) {
        snprintf(err, (size_t)errlen, "[sip] listen = %s: use [host:]port", listen);
        goto fail;
    }
    if (sscanf(rtp, "%d-%d", &s->rtp_lo, &s->rtp_hi) != 2 || s->rtp_lo < 1024 || s->rtp_hi > 65534 ||
        s->rtp_hi < s->rtp_lo + 1) {
        snprintf(err, (size_t)errlen, "[sip] rtp = %s: use a range such as 10000-10999", rtp);
        goto fail;
    }
    if (s->rtp_lo & 1) s->rtp_lo++;
    s->rtp_next = s->rtp_lo;
    if (pub[0]) {
        sm2_addr a;
        if (sm2_resolve4(pub, 5060, &a, why, sizeof why)) { snprintf(err, (size_t)errlen, "[sip] public = %s: %s", pub, why); goto fail; }
        s->public_ip = a.ip;
    }
    s->sock = sm2_udp_bind(s->bind_host, port, why, sizeof why);
    if (s->sock == SM2_BAD_SOCK) { snprintf(err, (size_t)errlen, "[sip] listen = %s: %s", listen, why); goto fail; }
    s->port = sm2_sock_local_port(s->sock);
    if (cfg)
        for (i = 0; i < sm2_cfg_nsections(cfg); i++) {
            const char *sec = sm2_cfg_section(cfg, i);
            if (!strncmp(sec, "sip account ", 12) && sec[12] && read_account(s, cfg, sec, err, errlen)) goto fail;
        }
    sm2_loop_watch(s->loop, s->sock, sip_read, s);
    s->ticker = sm2_loop_add_ticker(s->loop, 20, tick, s);
    LOGI("sip", "SIP on %s port %d (UDP), audio on %d-%d; calls in ring %s", s->bind_host[0] ? s->bind_host : "every address",
         s->port, s->rtp_lo, s->rtp_hi, s->target[0] ? s->target : "menu");
    return s;
fail:
    if (s->sock != SM2_BAD_SOCK) sm2_sock_close(s->sock);
    free(s);
    return NULL;
}

void sm2_sip_free(sm2_sip *s)
{
    int i;
    if (!s) return;
    for (i = 0; i < s->nacct; i++)
        if (s->acct[i].registered) reg_send(s, &s->acct[i], 0, 1);   /* goodbye to the registrar */
    while (s->calls) call_free(s->calls);
    if (s->ticker) sm2_loop_remove_ticker(s->loop, s->ticker);
    sm2_loop_unwatch(s->loop, s->sock);
    sm2_sock_close(s->sock);
    free(s);
}

int sm2_sip_port(const sm2_sip *s) { return s ? s->port : -1; }
int sm2_sip_naccounts(const sm2_sip *s) { return s ? s->nacct : 0; }

int sm2_sip_account_info(const sm2_sip *s, int i, const char **name, const char **server,
                         int *registers, int *registered)
{
    if (!s || i < 0 || i >= s->nacct) return -1;
    *name = s->acct[i].name;
    *server = s->acct[i].server;
    *registers = s->acct[i].do_register;
    *registered = s->acct[i].registered;
    return 0;
}

int sm2_sip_registered(const sm2_sip *s, const char *account_name)
{
    account *a = s ? find_acct((sm2_sip *)s, account_name) : NULL;
    return a && a->registered;
}
