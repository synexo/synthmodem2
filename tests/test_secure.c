/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * Dialling out over TLS and SSH:
 *   - telnets:, tls: and ssh: targets, users and passwords, and the logs
 *     never showing a password;
 *   - the [tls] and [ssh] settings;
 *   - with OpenSSL: a TLS BBS inside the test, with a certificate made for
 *     the run.  Reached with checking off; refused with checking on, since
 *     nobody vouches for it; reached again once [tls] ca_file trusts it,
 *     by its name and by its address; a modem call over it with audio;
 *   - without OpenSSL or libssh: the call fails with NO CARRIER and the
 *     reason in the log.
 *   - with libssh: an SSH host inside the test (libssh's server side): the
 *     host key learned and then checked, a password given in the number,
 *     "login as:" and the password typed over the line, a wrong password,
 *     and a changed host key refused.
 */
#include <stdlib.h>
#include <string.h>
#include "conn.h"
#include "log.h"
#include "loop.h"
#include "net.h"
#include "phonebook.h"
#include "port.h"
#include "secure.h"
#include "test.h"
#include "harness.h"

#if defined(SM2_HAVE_OPENSSL)
#include <openssl/err.h>
#include <openssl/pem.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#if OPENSSL_VERSION_NUMBER >= 0x30000000L
#define TLS_TESTS 1
#endif
#endif

/* ---- parsing ---- */

static void test_targets(void)
{
    sm2_target t;
    char err[200], buf[300];

    CHECK(sm2_target_parse("telnets:bbs.example.com", &t, err, sizeof err) == 0);
    CHECK(t.kind == SM2_T_TELNETS && t.port == 992 && !strcmp(t.host, "bbs.example.com"));
    CHECK(sm2_target_parse("TELNETS:bbs.example.com:6023", &t, err, sizeof err) == 0 && t.port == 6023);
    CHECK(sm2_target_parse("tls:10.0.0.5:4000", &t, err, sizeof err) == 0);
    CHECK(t.kind == SM2_T_TLS && t.port == 4000);
    CHECK(sm2_target_parse("tls:10.0.0.5", &t, err, sizeof err) != 0);        /* needs a port */
    sm2_target_format(&t, buf, sizeof buf);

    CHECK(sm2_target_parse("ssh:bbs.example.com", &t, err, sizeof err) == 0);
    CHECK(t.kind == SM2_T_SSH && t.port == 22 && !t.user[0] && !t.password[0]);
    CHECK(sm2_target_parse("ssh:guest@bbs.example.com:2222", &t, err, sizeof err) == 0);
    CHECK(!strcmp(t.user, "guest") && !t.password[0] && t.port == 2222 && !strcmp(t.host, "bbs.example.com"));
    CHECK(sm2_target_parse("ssh:joe:p@ss:w0rd@[::1]:22", &t, err, sizeof err) == 0);
    CHECK(!strcmp(t.user, "joe") && !strcmp(t.password, "p@ss:w0rd") && !strcmp(t.host, "::1"));
    sm2_target_format(&t, buf, sizeof buf);
    CHECK(!strcmp(buf, "ssh:joe@[::1]:22"));
    CHECK(strstr(buf, "w0rd") == NULL);
    CHECK(sm2_target_parse("ssh:@host", &t, err, sizeof err) != 0);
    CHECK(sm2_target_parse("ssh:bob@host", &t, err, sizeof err) == 0);
    sm2_target_format(&t, buf, sizeof buf);
    CHECK(!strcmp(buf, "ssh:bob@host:22"));
}

static void test_cfg(void)
{
    sm2_cfg *c = sm2_cfg_new();
    sm2_sec_cfg s;
    char err[200];

    CHECK(sm2_sec_cfg_read(c, &s, err, sizeof err) == 0);
    CHECK(s.tls_verify == 1 && !s.tls_ca[0] && s.ssh_new_hosts == 1);
    CHECK(!strcmp(s.known_hosts, "ssh_known_hosts") && !s.ssh_user[0]);
    sm2_cfg_set(c, "tls", "verify", "no");
    sm2_cfg_set(c, "tls", "ca_file", "mine.pem");
    sm2_cfg_set(c, "ssh", "new_hosts", "refuse");
    sm2_cfg_set(c, "ssh", "user", "guest");
    sm2_cfg_set(c, "ssh", "known_hosts", "/var/lib/sm2/hosts");
    CHECK(sm2_sec_cfg_read(c, &s, err, sizeof err) == 0);
    CHECK(s.tls_verify == 0 && !strcmp(s.tls_ca, "mine.pem") && s.ssh_new_hosts == 0);
    CHECK(!strcmp(s.ssh_user, "guest") && !strcmp(s.known_hosts, "/var/lib/sm2/hosts"));
    sm2_cfg_set(c, "tls", "verify", "maybe");
    CHECK(sm2_sec_cfg_read(c, &s, err, sizeof err) != 0 && strstr(err, "[tls] verify"));
    sm2_cfg_set(c, "tls", "verify", "yes");
    sm2_cfg_set(c, "ssh", "new_hosts", "ask");
    CHECK(sm2_sec_cfg_read(c, &s, err, sizeof err) != 0 && strstr(err, "new_hosts"));
    sm2_cfg_free(c);
    CHECK(strstr(sm2_sec_features(), "TLS") != NULL && strstr(sm2_sec_features(), "SSH") != NULL);
}

/* ---- a BBS over TLS ---- */

#ifdef TLS_TESTS

typedef struct {
    sm2_loop *loop;
    SSL_CTX *ctx;
    sm2_sock l, s;
    SSL *ssl;
    int up, accepted;
    char got[4096];
    int ngot;
} tsrv_t;

static tsrv_t srv;

static void srv_close(tsrv_t *t)
{
    if (t->s == SM2_BAD_SOCK) return;
    sm2_loop_unwatch(t->loop, t->s);
    if (t->ssl) { SSL_free(t->ssl); t->ssl = NULL; }
    sm2_sock_close(t->s);
    t->s = SM2_BAD_SOCK;
    t->up = 0;
}

static void srv_io(void *ctx, sm2_sock s)
{
    tsrv_t *t = (tsrv_t *)ctx;
    char buf[1024];
    int n, i, k;
    (void)s;
    if (!t->up) {
        int r = SSL_accept(t->ssl);
        if (r != 1) {
            int e = SSL_get_error(t->ssl, r);
            if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) { ERR_clear_error(); srv_close(t); }
            return;
        }
        t->up = 1;
        t->accepted++;
        SSL_write(t->ssl, "WELCOME\r\n", 9);
    }
    for (;;) {
        n = SSL_read(t->ssl, buf, sizeof buf);
        if (n <= 0) {
            int e = SSL_get_error(t->ssl, n);
            if (e != SSL_ERROR_WANT_READ && e != SSL_ERROR_WANT_WRITE) { ERR_clear_error(); srv_close(t); }
            return;
        }
        /* keep and echo printable payload only (telnet negotiation is not) */
        for (i = k = 0; i < n; i++)
            if (buf[i] >= 32 && buf[i] < 127) buf[k++] = buf[i];
        if (t->ngot + k < (int)sizeof t->got - 1) { memcpy(t->got + t->ngot, buf, (size_t)k); t->ngot += k; t->got[t->ngot] = 0; }
        if (k) SSL_write(t->ssl, buf, k);
    }
}

static void srv_accept(void *ctx, sm2_sock l)
{
    tsrv_t *t = (tsrv_t *)ctx;
    sm2_sock s = sm2_tcp_accept(l, NULL, 0);
    if (s == SM2_BAD_SOCK) return;
    srv_close(t);
    t->s = s;
    t->ngot = 0;
    t->got[0] = 0;
    t->ssl = SSL_new(t->ctx);
    SSL_set_fd(t->ssl, (int)s);
    SSL_set_accept_state(t->ssl);
    sm2_loop_watch(t->loop, s, srv_io, t);
}

static int srv_has(void *s) { return strstr(srv.got, (const char *)s) != NULL; }
static int srv_gone(void *u) { (void)u; return srv.s == SM2_BAD_SOCK; }

/* A certificate for localhost and 127.0.0.1, signed by itself; written to
 * pem as the file a [tls] ca_file would name. */
static SSL_CTX *make_server(const char *pem)
{
    EVP_PKEY *key = EVP_EC_gen("P-256");
    X509 *x = X509_new();
    X509_NAME *nm;
    X509_EXTENSION *ext;
    X509V3_CTX v3;
    SSL_CTX *ctx;
    BIO *f;

    X509_set_version(x, 2);
    ASN1_INTEGER_set(X509_get_serialNumber(x), 1);
    X509_gmtime_adj(X509_getm_notBefore(x), -3600);
    X509_gmtime_adj(X509_getm_notAfter(x), 3600L * 24);
    X509_set_pubkey(x, key);
    nm = X509_get_subject_name(x);
    X509_NAME_add_entry_by_txt(nm, "CN", MBSTRING_ASC, (const unsigned char *)"localhost", -1, -1, 0);
    X509_set_issuer_name(x, nm);
    X509V3_set_ctx(&v3, x, x, NULL, NULL, 0);
    ext = X509V3_EXT_conf_nid(NULL, &v3, NID_subject_alt_name, "DNS:localhost,IP:127.0.0.1");
    X509_add_ext(x, ext, -1);
    X509_EXTENSION_free(ext);
    ext = X509V3_EXT_conf_nid(NULL, &v3, NID_basic_constraints, "critical,CA:TRUE");
    X509_add_ext(x, ext, -1);
    X509_EXTENSION_free(ext);
    X509_sign(x, key, EVP_sha256());

    f = BIO_new_file(pem, "w");             /* a BIO, not a FILE: no C runtime shared with OpenSSL */
    if (f) { PEM_write_bio_X509(f, x); BIO_free(f); }
    ctx = SSL_CTX_new(TLS_server_method());
    SSL_CTX_use_certificate(ctx, x);
    SSL_CTX_use_PrivateKey(ctx, key);
    X509_free(x);
    EVP_PKEY_free(key);
    return ctx;
}

static void test_tls(sm2_loop *loop)
{
    static harness h, ha;
    static const char *PEM = "test_secure_ca.pem";
    sm2_cfg *c;
    sm2_phonebook *pb;
    sm2_exchange *x;
    sm2_port *p, *pa;
    char err[300], cfg[1200];
    int port;

    srv.loop = loop;
    srv.s = SM2_BAD_SOCK;
    srv.ctx = make_server(PEM);
    srv.l = sm2_tcp_listen("", 0, err, sizeof err);       /* every address: 127.0.0.2 too */
    CHECK(srv.l != SM2_BAD_SOCK);
    if (srv.l == SM2_BAD_SOCK) return;
    port = sm2_sock_local_port(srv.l);
    sm2_loop_watch(loop, srv.l, srv_accept, &srv);

    /* ---- checking off: anyone's certificate will do ---- */
    snprintf(cfg, sizeof cfg,
             "[tls]\nverify = no\n"
             "[phonebook]\n1 = telnets:127.0.0.1:%d\n2 = tls:localhost:%d\n"
             "[port d]\nbypass = yes\nspeed = 19200\n", port, port);
    c = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(c, cfg, "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    CHECK(x != NULL);
    if (!x) { fprintf(stderr, "%s\n", err); return; }
    p = sm2_port_new(x, "d", c, "port d", err, sizeof err);
    CHECK(p != NULL);
    h_attach(&h, loop, p);
    CHECK(run_until(&h, "ATDT1\r", "CONNECT 19200", 10));
    CHECK(strstr(h.seen, "WELCOME") || run_until(&h, NULL, "WELCOME", 5));
    CHECK(run_until(&h, "over tls", "over tls", 5));
    CHECK(run_cond(&h, srv_has, (void *)"over tls", 5));
    /* a long write: more than one TLS record each way */
    {
        static char big[6001];
        int i;
        for (i = 0; i < 6000; i++) big[i] = (char)('a' + i % 26);
        big[6000] = 0;
        h_clear(&h);
        sm2_port_from_dte(p, (const unsigned char *)big, 6000);
        CHECK(run_cond(&h, srv_has, (void *)(big + 5974), 10));
        CHECK(strstr(h.seen, big + 5974) || run_until(&h, NULL, big + 5974, 10));
    }
    h_clear(&h);
    srv_close(&srv);                                   /* the host hangs up */
    CHECK(run_until(&h, NULL, "NO CARRIER", 15));
    /* raw TLS by name */
    CHECK(run_until(&h, "ATDT2\r", "WELCOME", 10));
    wait_ms(&h, 1200);
    CHECK(run_until(&h, "+++", "OK", 5));
    CHECK(run_until(&h, "ATH\r", "OK", 5));
    CHECK(run_cond(&h, srv_gone, NULL, 5));
    sm2_port_free(p);
    sm2_exchange_free(x);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);

    /* ---- checking on: nobody vouches for this host ---- */
    snprintf(cfg, sizeof cfg,
             "[phonebook]\n1 = telnets:localhost:%d\n"
             "[port d]\nbypass = yes\nspeed = 19200\n", port);
    c = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(c, cfg, "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    p = sm2_port_new(x, "d", c, "port d", err, sizeof err);
    h_attach(&h, loop, p);
    CHECK(run_until(&h, "ATDT1\r", "NO CARRIER", 10));
    CHECK(strstr(h.seen, "WELCOME") == NULL);
    sm2_port_free(p);
    sm2_exchange_free(x);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);

    /* ---- the certificate trusted through ca_file: by name, by address,
     * and a name it was not made for ---- */
    snprintf(cfg, sizeof cfg,
             "[tls]\nca_file = %s\n"
             "[phonebook]\n1 = telnets:localhost:%d\n2 = telnets:127.0.0.1:%d\n3 = telnets:127.0.0.2:%d\n"
             "[port d]\nbypass = yes\nspeed = 19200\n"
             "[port a]\n", PEM, port, port, port);
    c = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(c, cfg, "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    p = sm2_port_new(x, "d", c, "port d", err, sizeof err);
    h_attach(&h, loop, p);
    CHECK(run_until(&h, "ATDT1\r", "WELCOME", 10));
    wait_ms(&h, 1200);
    CHECK(run_until(&h, "+++", "OK", 5));
    CHECK(run_until(&h, "ATH\r", "OK", 5));
    CHECK(run_until(&h, "ATDT2\r", "WELCOME", 10));
    wait_ms(&h, 1200);
    CHECK(run_until(&h, "+++", "OK", 5));
    CHECK(run_until(&h, "ATH\r", "OK", 5));
#ifndef _WIN32                          /* 127.0.0.2 is loopback on Linux, not everywhere */
    CHECK(run_until(&h, "ATDT3\r", "NO CARRIER", 10));
    CHECK(strstr(h.seen, "WELCOME") == NULL);
#endif
    sm2_port_free(p);

    /* ---- a modem call: the gateway's modem trains, then TLS carries it ---- */
    pa = sm2_port_new(x, "a", c, "port a", err, sizeof err);
    CHECK(pa != NULL);
    h_attach(&ha, loop, pa);
    CHECK(run_until(&ha, "AT+MS=V22B\r", "OK", 2));
    CHECK(run_until(&ha, "ATDT1\r", "CONNECT 2400", 40));
    CHECK(strstr(ha.seen, "WELCOME") || run_until(&ha, NULL, "WELCOME", 10));
    CHECK(run_until(&ha, "modem", "modem", 10));
    CHECK(run_cond(&ha, srv_has, (void *)"modem", 5));
    h_clear(&ha);
    srv_close(&srv);
    CHECK(run_until(&ha, NULL, "NO CARRIER", 30));
    sm2_port_free(pa);
    sm2_exchange_free(x);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);

    sm2_loop_unwatch(loop, srv.l);
    sm2_sock_close(srv.l);
    SSL_CTX_free(srv.ctx);
    remove(PEM);
}

#endif

/* ---- an SSH host, on a thread of its own with libssh's blocking server ---- */

#if defined(SM2_HAVE_LIBSSH) && !defined(_WIN32)
#define SSH_TESTS 1
#include <pthread.h>
#include <stdio.h>
#include <sys/socket.h>
#include <libssh/libssh.h>
#include <libssh/server.h>
/* the test host uses libssh's older message calls, simplest for a few lines */
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#endif

typedef struct {
    sm2_sock l;
    char *keys[2];                /* the host's two keys, as text: a bind keeps the key it is given */
    volatile int key;             /* which key the host shows */
    volatile int stop, hangup;
    pthread_mutex_t mu;
    char got[4096];               /* what the caller typed, printable only */
    char term[32];
    int sessions;
} shost_t;

static shost_t sh;

static void sh_add(const char *b, int n)
{
    int i;
    pthread_mutex_lock(&sh.mu);
    for (i = 0; i < n; i++) {
        size_t k = strlen(sh.got);
        if (b[i] >= 32 && b[i] < 127 && k < sizeof sh.got - 1) { sh.got[k] = b[i]; sh.got[k + 1] = 0; }
    }
    pthread_mutex_unlock(&sh.mu);
}

static int sh_has(void *pat)
{
    int r;
    pthread_mutex_lock(&sh.mu);
    r = strstr(sh.got, (const char *)pat) != NULL;
    pthread_mutex_unlock(&sh.mu);
    return r;
}

static void sh_session(int fd)
{
    ssh_bind b = ssh_bind_new();
    ssh_session s = ssh_new();
    ssh_message m;
    ssh_channel ch = NULL;
    ssh_key key = NULL;
    char user[64] = "", hello[128], buf[512];
    int authed = 0, shell = 0, n;

    if (ssh_pki_import_privkey_base64(sh.keys[sh.key], NULL, NULL, NULL, &key) != SSH_OK) goto out;
    ssh_bind_options_set(b, SSH_BIND_OPTIONS_IMPORT_KEY, key);   /* the bind frees it */
    if (ssh_bind_accept_fd(b, s, fd) != SSH_OK || ssh_handle_key_exchange(s) != SSH_OK) goto out;
    while (!authed && (m = ssh_message_get(s)) != NULL) {
        if (ssh_message_type(m) == SSH_REQUEST_AUTH && ssh_message_subtype(m) == SSH_AUTH_METHOD_PASSWORD &&
            !strcmp(ssh_message_auth_password(m), "secret")) {
            snprintf(user, sizeof user, "%s", ssh_message_auth_user(m));
            ssh_message_auth_reply_success(m, 0);
            authed = 1;
        } else if (ssh_message_type(m) == SSH_REQUEST_AUTH) {
            ssh_message_auth_set_methods(m, SSH_AUTH_METHOD_PASSWORD);
            ssh_message_reply_default(m);
        } else ssh_message_reply_default(m);
        ssh_message_free(m);
    }
    while (authed && !ch && (m = ssh_message_get(s)) != NULL) {
        if (ssh_message_type(m) == SSH_REQUEST_CHANNEL_OPEN && ssh_message_subtype(m) == SSH_CHANNEL_SESSION)
            ch = ssh_message_channel_request_open_reply_accept(m);
        else ssh_message_reply_default(m);
        ssh_message_free(m);
    }
    while (ch && !shell && (m = ssh_message_get(s)) != NULL) {
        if (ssh_message_type(m) == SSH_REQUEST_CHANNEL && ssh_message_subtype(m) == SSH_CHANNEL_REQUEST_PTY) {
            snprintf(sh.term, sizeof sh.term, "%s", ssh_message_channel_request_pty_term(m));
            ssh_message_channel_request_reply_success(m);
        } else if (ssh_message_type(m) == SSH_REQUEST_CHANNEL && ssh_message_subtype(m) == SSH_CHANNEL_REQUEST_SHELL) {
            ssh_message_channel_request_reply_success(m);
            shell = 1;
        } else ssh_message_reply_default(m);
        ssh_message_free(m);
    }
    if (!shell) goto out;
    sh.sessions++;
    snprintf(hello, sizeof hello, "WELCOME %s\r\n", user);
    ssh_channel_write(ch, hello, (uint32_t)strlen(hello));
    while (!sh.stop && !sh.hangup) {
        n = ssh_channel_read_timeout(ch, buf, sizeof buf, 0, 50);
        if (n == SSH_ERROR || (n == 0 && ssh_channel_is_eof(ch))) break;
        if (n > 0) { sh_add(buf, n); ssh_channel_write(ch, buf, (uint32_t)n); }
    }
    if (sh.hangup) { ssh_channel_send_eof(ch); ssh_channel_close(ch); }
out:
    if (ch) ssh_channel_free(ch);
    ssh_disconnect(s);
    ssh_free(s);
    ssh_bind_free(b);
    sh.hangup = 0;
}

static void *sh_thread(void *u)
{
    (void)u;
    while (!sh.stop) {
        int fd = accept((int)sh.l, NULL, NULL);
        if (fd < 0) { sm2_sleep_ms(10); continue; }
        sh_session(fd);
    }
    return NULL;
}

static void ssh_call(harness *h, const char *dial, const char *want)
{
    char line[200];
    snprintf(line, sizeof line, "ATDT%s\r", dial);
    CHECK(run_until(h, line, want, 20));
}

static void ssh_hangup(harness *h)
{
    wait_ms(h, 1200);
    CHECK(run_until(h, "+++", "OK", 5));
    CHECK(run_until(h, "ATH\r", "OK", 5));
    wait_ms(h, 500);
}

static long file_size(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    if (!f) return -1;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fclose(f);
    return n;
}

static void test_ssh(sm2_loop *loop)
{
    static harness h;
    static const char *KH = "test_secure_known_hosts";
    pthread_t th;
    sm2_cfg *c;
    sm2_phonebook *pb;
    sm2_exchange *x;
    sm2_port *p;
    char err[300], cfg[1200];
    int port, fl;

    remove(KH);
    pthread_mutex_init(&sh.mu, NULL);
    for (fl = 0; fl < 2; fl++) {
        ssh_key k = NULL;
        CHECK(ssh_pki_generate(SSH_KEYTYPE_ED25519, 0, &k) == SSH_OK);
        CHECK(ssh_pki_export_privkey_base64(k, NULL, NULL, NULL, &sh.keys[fl]) == SSH_OK);
        ssh_key_free(k);
    }
    sh.l = sm2_tcp_listen("127.0.0.1", 0, err, sizeof err);
    CHECK(sh.l != SM2_BAD_SOCK);
    if (sh.l == SM2_BAD_SOCK) return;
    port = sm2_sock_local_port(sh.l);
    pthread_create(&th, NULL, sh_thread, NULL);

    snprintf(cfg, sizeof cfg,
             "[ssh]\nknown_hosts = %s\n"
             "[phonebook]\n1 = ssh:joe:secret@127.0.0.1:%d\n2 = ssh:127.0.0.1:%d\n3 = ssh:joe:nope@127.0.0.1:%d\n"
             "[port d]\nbypass = yes\nspeed = 19200\nterm = vt100\n", KH, port, port, port);
    c = sm2_cfg_new();
    CHECK(sm2_cfg_load_string(c, cfg, "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    CHECK(x != NULL);
    if (!x) { fprintf(stderr, "%s\n", err); return; }
    p = sm2_port_new(x, "d", c, "port d", err, sizeof err);
    h_attach(&h, loop, p);

    /* the user and password in the number; the host's key learned */
    ssh_call(&h, "1", "WELCOME joe");
    CHECK(strstr(h.seen, "CONNECT 19200") != NULL);
    CHECK(!strcmp(sh.term, "vt100"));           /* the port's terminal type */
    CHECK(run_until(&h, "hello", "hello", 10));
    CHECK(run_cond(&h, sh_has, (void *)"hello", 10));
    CHECK(file_size(KH) > 20);
    ssh_hangup(&h);

    /* nothing given: asked over the line, the password not echoed */
    ssh_call(&h, "2", "login as: ");
    CHECK(run_until(&h, "joe\r", "joe@127.0.0.1's password: ", 10));
    CHECK(run_until(&h, "secret\r", "WELCOME joe", 10));
    CHECK(strstr(h.seen, "secret") == NULL);
    ssh_hangup(&h);

    /* a wrong password, then the right one typed */
    ssh_call(&h, "3", "Access denied");
    CHECK(strstr(h.seen, "password: ") || run_until(&h, NULL, "password: ", 10));
    CHECK(run_until(&h, "secret\r", "WELCOME joe", 10));
    /* the host hangs up */
    sh.hangup = 1;
    CHECK(run_until(&h, NULL, "NO CARRIER", 15));

    /* the host's key changes: refused, with the reason on the line */
    fl = (int)file_size(KH);
    sh.key = 1;
    ssh_call(&h, "1", "NO CARRIER");
    CHECK(strstr(h.seen, "host key has changed") != NULL);
    CHECK(strstr(h.seen, "WELCOME") == NULL);
    CHECK(file_size(KH) == fl);                 /* not overwritten */
    sm2_port_free(p);
    sm2_exchange_free(x);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);

    /* a host not yet known, with new_hosts = refuse */
    remove(KH);
    sm2_cfg_set(c = sm2_cfg_new(), "ssh", "known_hosts", KH);
    sm2_cfg_set(c, "ssh", "new_hosts", "refuse");
    sm2_cfg_set(c, "port d", "bypass", "yes");
    pb = sm2_phonebook_new(c, err, sizeof err);
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    p = sm2_port_new(x, "d", c, "port d", err, sizeof err);
    h_attach(&h, loop, p);
    snprintf(cfg, sizeof cfg, "ssh:joe:secret@127.0.0.1:%d", port);
    ssh_call(&h, cfg, "NO CARRIER");
    CHECK(strstr(h.seen, "new_hosts = refuse") != NULL);
    sm2_port_free(p);
    sm2_exchange_free(x);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);

    sh.stop = 1;
    sm2_sock_close(sh.l);
    pthread_join(th, NULL);
    ssh_string_free_char(sh.keys[0]);
    ssh_string_free_char(sh.keys[1]);
    remove(KH);
}
#endif

/* ---- what a build without a library does ---- */

static void test_missing(sm2_loop *loop)
{
    static harness h;
    sm2_cfg *c = sm2_cfg_new();
    sm2_phonebook *pb;
    sm2_exchange *x;
    sm2_port *p;
    char err[300];

    CHECK(sm2_cfg_load_string(c, "[port d]\nbypass = yes\n", "t", err, sizeof err) == 0);
    pb = sm2_phonebook_new(c, err, sizeof err);
    x = sm2_exchange_new(loop, pb, c, err, sizeof err);
    p = sm2_port_new(x, "d", c, "port d", err, sizeof err);
    h_attach(&h, loop, p);
    if (!sm2_tls_available()) CHECK(run_until(&h, "ATDTtelnets:127.0.0.1:992\r", "NO CARRIER", 5));
    if (!sm2_ssh_available()) CHECK(run_until(&h, "ATDTssh:guest@127.0.0.1\r", "NO CARRIER", 5));
    sm2_port_free(p);
    sm2_exchange_free(x);
    sm2_phonebook_free(pb);
    sm2_cfg_free(c);
}

int main(void)
{
    sm2_loop *loop;

    sm2_plat_init();
    sm2_log_init(getenv("V") ? SM_LOG_DEBUG : SM_LOG_WARN);
    test_targets();
    test_cfg();
    loop = sm2_loop_new(1);
    test_missing(loop);
#ifdef TLS_TESTS
    test_tls(loop);
#else
    printf("TLS not built in: its calls are only checked to fail\n");
#endif
#ifdef SSH_TESTS
    {
        /* the host runs on a thread in real time, so the caller must too:
         * virtual time would race ahead of every answer */
        sm2_loop *rt = sm2_loop_new(0);
        test_ssh(rt);
        sm2_loop_free(rt);
    }
#else
    printf("SSH not built in (or no test host here): its calls are only checked to fail\n");
#endif
    sm2_loop_free(loop);
    sm2_plat_done();
    return TEST_DONE();
}
