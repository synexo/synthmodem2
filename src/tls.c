/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * TLS client over OpenSSL (see secure.h), and the [tls] and [ssh] settings.
 * Built without OpenSSL, sm2_tls_client says so and returns NULL.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "secure.h"
#include "log.h"

#ifdef SM2_HAVE_OPENSSL
#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>
#ifdef _WIN32
#include <wincrypt.h>
#endif
#endif

/* ---- settings ---- */

void sm2_sec_cfg_default(sm2_sec_cfg *c)
{
    memset(c, 0, sizeof *c);
    c->tls_verify = 1;
    c->ssh_new_hosts = 1;
    snprintf(c->known_hosts, sizeof c->known_hosts, "ssh_known_hosts");
}

static int yes_no(const char *v)
{
    if (sm2_strcaseeq(v, "yes") || sm2_strcaseeq(v, "on") || sm2_strcaseeq(v, "true") || !strcmp(v, "1")) return 1;
    if (sm2_strcaseeq(v, "no") || sm2_strcaseeq(v, "off") || sm2_strcaseeq(v, "false") || !strcmp(v, "0")) return 0;
    return -1;
}

static int copy(char *dst, size_t len, const char *v, const char *sec, const char *key,
                char *err, int errlen)
{
    if (strlen(v) >= len) { snprintf(err, (size_t)errlen, "[%s] %s: too long", sec, key); return -1; }
    strcpy(dst, v);
    return 0;
}

int sm2_sec_cfg_read(const sm2_cfg *cfg, sm2_sec_cfg *c, char *err, int errlen)
{
    const char *v;
    int b;
    sm2_sec_cfg_default(c);

    v = sm2_cfg_get(cfg, "tls", "verify", "yes");
    if ((b = yes_no(v)) < 0) { snprintf(err, (size_t)errlen, "[tls] verify: use yes or no"); return -1; }
    c->tls_verify = b;
    if (copy(c->tls_ca, sizeof c->tls_ca, sm2_cfg_get(cfg, "tls", "ca_file", ""), "tls", "ca_file", err, errlen))
        return -1;

    if (copy(c->known_hosts, sizeof c->known_hosts,
             sm2_cfg_get(cfg, "ssh", "known_hosts", "ssh_known_hosts"), "ssh", "known_hosts", err, errlen))
        return -1;
    if (!c->known_hosts[0]) { snprintf(err, (size_t)errlen, "[ssh] known_hosts: give a file"); return -1; }
    v = sm2_cfg_get(cfg, "ssh", "new_hosts", "accept");
    if (sm2_strcaseeq(v, "accept")) c->ssh_new_hosts = 1;
    else if (sm2_strcaseeq(v, "refuse")) c->ssh_new_hosts = 0;
    else { snprintf(err, (size_t)errlen, "[ssh] new_hosts: use accept or refuse"); return -1; }
    if (copy(c->ssh_user, sizeof c->ssh_user, sm2_cfg_get(cfg, "ssh", "user", ""), "ssh", "user", err, errlen))
        return -1;
    if (copy(c->ssh_term, sizeof c->ssh_term, sm2_cfg_get(cfg, "ssh", "term", ""), "ssh", "term", err, errlen))
        return -1;
    return 0;
}

int sm2_tls_available(void)
{
#ifdef SM2_HAVE_OPENSSL
    return 1;
#else
    return 0;
#endif
}

/* in ssh.c */
const char *sm2_ssh_version(void);

const char *sm2_sec_features(void)
{
    static char buf[160];
    char tls[64], ssh[64];
#ifdef SM2_HAVE_OPENSSL
    {
        /* "OpenSSL 3.0.13 30 Jan 2024": keep the name and the number */
        const char *v = OpenSSL_version(OPENSSL_VERSION);
        int words = 0, n = 0;
        while (v[n] && !(v[n] == ' ' && ++words == 2) && n < 40) n++;
        snprintf(tls, sizeof tls, "TLS (%.*s)", n, v);
    }
#else
    snprintf(tls, sizeof tls, "no TLS");
#endif
    if (sm2_ssh_available()) snprintf(ssh, sizeof ssh, "SSH (libssh %s)", sm2_ssh_version());
    else snprintf(ssh, sizeof ssh, "no SSH");
    snprintf(buf, sizeof buf, "%s, %s", tls, ssh);
    return buf;
}

#ifndef SM2_HAVE_OPENSSL

sm2_sec *sm2_tls_client(sm2_sock s, const char *host, const sm2_sec_cfg *cfg,
                        const char *tag, char *err, int errlen)
{
    (void)s; (void)host; (void)cfg; (void)tag;
    snprintf(err, (size_t)errlen, "this build of synthmodem2 has no TLS (built without OpenSSL)");
    return NULL;
}

#else

typedef struct {
    sm2_sec base;
    SSL *ssl;
    int want_w;
    int closed;
    char tag[96];
} tls;

/* One context, rebuilt if the settings change (they do not, in one run). */
static SSL_CTX *ctx;
static int ctx_verify = -1;
static char ctx_ca[256];

static void ssl_why(char *why, int whylen, const char *what)
{
    unsigned long e = ERR_get_error();
    char buf[200];
    if (e) {
        ERR_error_string_n(e, buf, sizeof buf);
        snprintf(why, (size_t)whylen, "%s: %s", what, buf);
    } else snprintf(why, (size_t)whylen, "%s", what);
    ERR_clear_error();
}

#ifdef _WIN32
/* OpenSSL does not read the Windows certificate store; copy its roots in. */
static void load_windows_roots(SSL_CTX *x)
{
    X509_STORE *st = SSL_CTX_get_cert_store(x);
    HCERTSTORE h = CertOpenSystemStoreW(0, L"ROOT");
    PCCERT_CONTEXT pc = NULL;
    if (!h) return;
    while ((pc = CertEnumCertificatesInStore(h, pc)) != NULL) {
        const unsigned char *p = pc->pbCertEncoded;
        X509 *c = d2i_X509(NULL, &p, (long)pc->cbCertEncoded);
        if (c) { X509_STORE_add_cert(st, c); X509_free(c); }
    }
    CertCloseStore(h, 0);
    ERR_clear_error();          /* duplicates are not errors to us */
}
#endif

static SSL_CTX *get_ctx(const sm2_sec_cfg *cfg, char *err, int errlen)
{
    if (ctx && ctx_verify == cfg->tls_verify && !strcmp(ctx_ca, cfg->tls_ca)) return ctx;
    if (ctx) { SSL_CTX_free(ctx); ctx = NULL; }
    ctx = SSL_CTX_new(TLS_client_method());
    if (!ctx) { ssl_why(err, errlen, "TLS"); return NULL; }
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_mode(ctx, SSL_MODE_ENABLE_PARTIAL_WRITE | SSL_MODE_ACCEPT_MOVING_WRITE_BUFFER);
    if (cfg->tls_verify) {
        SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, NULL);
        SSL_CTX_set_default_verify_paths(ctx);
#ifdef _WIN32
        load_windows_roots(ctx);
#endif
        ERR_clear_error();
    }
    if (cfg->tls_ca[0] && !SSL_CTX_load_verify_locations(ctx, cfg->tls_ca, NULL)) {
        ssl_why(err, errlen, "[tls] ca_file");
        SSL_CTX_free(ctx);
        ctx = NULL;
        return NULL;
    }
    ctx_verify = cfg->tls_verify;
    snprintf(ctx_ca, sizeof ctx_ca, "%s", cfg->tls_ca);
    return ctx;
}

static int is_ip(const char *h)
{
    return strchr(h, ':') != NULL || strspn(h, "0123456789.") == strlen(h);
}

static int t_handshake(sm2_sec *s, char *why, int whylen)
{
    tls *t = (tls *)s;
    int r = SSL_connect(t->ssl), e;
    t->want_w = 0;
    if (r == 1) {
        LOGI(t->tag, "TLS: %s, %s", SSL_get_version(t->ssl), SSL_get_cipher_name(t->ssl));
        return 1;
    }
    e = SSL_get_error(t->ssl, r);
    if (e == SSL_ERROR_WANT_READ) return 0;
    if (e == SSL_ERROR_WANT_WRITE) { t->want_w = 1; return 0; }
    {
        long v = SSL_get_verify_result(t->ssl);
        if (v != X509_V_OK) {
            snprintf(why, (size_t)whylen, "TLS: the host's certificate: %s",
                     X509_verify_cert_error_string(v));
            ERR_clear_error();
        } else if (e == SSL_ERROR_SYSCALL && !ERR_peek_error()) {
            snprintf(why, (size_t)whylen, "TLS: the host closed the connection");
        } else ssl_why(why, whylen, "TLS");
    }
    return -1;
}

static int t_read(sm2_sec *s, unsigned char *b, int n)
{
    tls *t = (tls *)s;
    int r, e;
    if (t->closed) return 0;
    r = SSL_read(t->ssl, b, n);
    if (r > 0) return r;
    e = SSL_get_error(t->ssl, r);
    if (e == SSL_ERROR_WANT_READ) return -1;
    if (e == SSL_ERROR_WANT_WRITE) { t->want_w = 1; return -1; }
    if (e != SSL_ERROR_ZERO_RETURN) {
        char why[200];
        ssl_why(why, sizeof why, "TLS");
        LOGD(t->tag, "%s", why);
    }
    ERR_clear_error();
    t->closed = 1;
    return 0;
}

static int t_write(sm2_sec *s, const unsigned char *d, int n)
{
    tls *t = (tls *)s;
    int r, e;
    if (t->closed) return -1;
    r = SSL_write(t->ssl, d, n);
    t->want_w = 0;
    if (r > 0) return r;
    e = SSL_get_error(t->ssl, r);
    if (e == SSL_ERROR_WANT_WRITE) { t->want_w = 1; return 0; }
    if (e == SSL_ERROR_WANT_READ) return 0;
    ERR_clear_error();
    return -1;
}

static int t_wants_write(sm2_sec *s) { return ((tls *)s)->want_w; }
static int t_pending(sm2_sec *s) { return SSL_pending(((tls *)s)->ssl) > 0; }
static int t_busy(sm2_sec *s) { (void)s; return 0; }

static int t_close(sm2_sec *s)
{
    tls *t = (tls *)s;
    if (!t->closed && SSL_is_init_finished(t->ssl)) SSL_shutdown(t->ssl);   /* best effort */
    ERR_clear_error();
    SSL_free(t->ssl);
    free(t);
    return 0;              /* the socket is still the connection's */
}

static const sm2_sec_ops TLS_OPS = { t_handshake, t_read, t_write, t_wants_write, t_pending, t_busy, t_close };

sm2_sec *sm2_tls_client(sm2_sock s, const char *host, const sm2_sec_cfg *cfg,
                        const char *tag, char *err, int errlen)
{
    SSL_CTX *x = get_ctx(cfg, err, errlen);
    tls *t;
    if (!x) return NULL;
    t = (tls *)calloc(1, sizeof *t);
    if (!t) abort();
    t->base.ops = &TLS_OPS;
    snprintf(t->tag, sizeof t->tag, "%s", tag);
    t->ssl = SSL_new(x);
    if (!t->ssl || !SSL_set_fd(t->ssl, (int)s)) {
        ssl_why(err, errlen, "TLS");
        if (t->ssl) SSL_free(t->ssl);
        free(t);
        return NULL;
    }
    if (!is_ip(host)) SSL_set_tlsext_host_name(t->ssl, host);
    if (cfg->tls_verify) {
        if (is_ip(host)) X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(t->ssl), host);
        else SSL_set1_host(t->ssl, host);
    }
    return &t->base;
}

#endif
