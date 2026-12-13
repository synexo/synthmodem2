/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * SSH client over libssh (see secure.h): a terminal session to a BBS or a
 * shell, run on the connection's own socket without blocking.
 *
 * The handshake ends once the keys are exchanged and the host key is
 * trusted; the call then connects, and the login happens over the line as it
 * does in a terminal program: "login as:" when the number gives no user, the
 * password or the host's own questions, three tries, then the shell.  A
 * failure is written to the caller before the line drops.
 *
 * Built without libssh, sm2_ssh_client says so and returns NULL.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "secure.h"
#include "log.h"

#ifndef SM2_HAVE_LIBSSH

int sm2_ssh_available(void) { return 0; }
const char *sm2_ssh_version(void) { return ""; }

sm2_sec *sm2_ssh_client(sm2_sock s, const char *host, int port, const char *user,
                        const char *password, const char *term,
                        const sm2_sec_cfg *cfg, const char *tag, char *err, int errlen)
{
    (void)s; (void)host; (void)port; (void)user; (void)password; (void)term; (void)cfg; (void)tag;
    snprintf(err, (size_t)errlen, "this build of synthmodem2 has no SSH (built without libssh)");
    return NULL;
}

#else

#include <stdbool.h>
#include <libssh/libssh.h>

#define TRIES 3

enum {
    S_CONNECT,        /* key exchange */
    S_ASK_USER,       /* "login as:" */
    S_NONE,           /* see what the host will take */
    S_PASSWORD,       /* send the password */
    S_ASK_PASSWORD,   /* "user@host's password:" */
    S_KBD,            /* keyboard-interactive: ask the host */
    S_KBD_ASK,        /* the caller answers one of its prompts */
    S_CHANNEL, S_PTY, S_SHELL,
    S_DATA,
    S_FAILED, S_CLOSED
};

typedef struct {
    sm2_sec base;
    ssh_session ss;
    ssh_channel ch;
    int state;
    int methods;           /* what userauth_list said */
    int tries;
    int kbd_n, kbd_i;      /* keyboard-interactive prompts, and the one asked */
    int used_password;     /* the given password went once already */
    int kick;              /* the state moved without the socket: step again */
    char host[256];
    char user[64], password[128], term[32];
    char tag[96];
    sm2_sec_cfg cfg;
    /* the line typed while logging in */
    char line[128];
    int nline, echo, line_ready;
    /* text for the caller, ahead of the session's data */
    char out[1024];
    int nout;
} ssh;

int sm2_ssh_available(void) { return 1; }
const char *sm2_ssh_version(void) { return ssh_version(0); }

static void say(ssh *h, const char *s)
{
    size_t n = strlen(s);
    if (n > sizeof h->out - (size_t)h->nout) n = sizeof h->out - (size_t)h->nout;
    memcpy(h->out + h->nout, s, n);
    h->nout += (int)n;
}

static void fail(ssh *h, const char *why)
{
    char buf[900];
    LOGI(h->tag, "SSH: %s", why);
    snprintf(buf, sizeof buf, "\r\nSSH: %s\r\n", why);
    say(h, buf);
    h->state = S_FAILED;
}

static void ask(ssh *h, const char *prompt, int echo)
{
    say(h, prompt);
    h->nline = 0;
    h->line_ready = 0;
    h->echo = echo;
}

/* The host's key against known_hosts: 0 to go on, else the failure said. */
static int check_host(ssh *h)
{
    const sm2_sec_cfg *cfg = &h->cfg;
    ssh_key key = NULL;
    unsigned char *hash = NULL;
    size_t hlen = 0;
    char *fp = NULL;
    char why[800];
    enum ssh_known_hosts_e k;

    if (ssh_get_server_publickey(h->ss, &key) == SSH_OK &&
        ssh_get_publickey_hash(key, SSH_PUBLICKEY_HASH_SHA256, &hash, &hlen) == 0)
        fp = ssh_get_fingerprint_hash(SSH_PUBLICKEY_HASH_SHA256, hash, hlen);
    if (hash) ssh_clean_pubkey_hash(&hash);
    if (key) ssh_key_free(key);

    k = ssh_session_is_known_server(h->ss);
    switch (k) {
    case SSH_KNOWN_HOSTS_OK:
        LOGD(h->tag, "SSH: host key %s known", fp ? fp : "?");
        break;
    case SSH_KNOWN_HOSTS_UNKNOWN:
    case SSH_KNOWN_HOSTS_NOT_FOUND:
        if (!cfg->ssh_new_hosts) {
            snprintf(why, sizeof why, "%s is not in %s, and [ssh] new_hosts = refuse", h->host, cfg->known_hosts);
            fail(h, why);
            break;
        }
        if (ssh_session_update_known_hosts(h->ss) != SSH_OK)
            LOGW(h->tag, "SSH: could not write %s: %s", cfg->known_hosts, ssh_get_error(h->ss));
        LOGI(h->tag, "SSH: trusting %s's key %s from now on", h->host, fp ? fp : "?");
        break;
    case SSH_KNOWN_HOSTS_CHANGED:
    case SSH_KNOWN_HOSTS_OTHER:
        snprintf(why, sizeof why, "%s's host key has changed (now %s); if that is expected, remove its line from %s",
                 h->host, fp ? fp : "?", cfg->known_hosts);
        fail(h, why);
        break;
    default:
        snprintf(why, sizeof why, "could not check the host key: %s", ssh_get_error(h->ss));
        fail(h, why);
        break;
    }
    if (fp) ssh_string_free_char(fp);
    return h->state == S_FAILED ? -1 : 0;
}

static int s_handshake(sm2_sec *s, char *why, int whylen)
{
    ssh *h = (ssh *)s;
    int r = ssh_connect(h->ss);
    if (r == SSH_AGAIN) return 0;
    if (r != SSH_OK) {
        snprintf(why, (size_t)whylen, "SSH: %s", ssh_get_error(h->ss));
        return -1;
    }
    {
        const char *banner = ssh_get_serverbanner(h->ss);
        LOGI(h->tag, "SSH: connected to %s", banner ? banner : "the host");
    }
    if (check_host(h) == 0) {
        if (h->user[0]) {
            ssh_options_set(h->ss, SSH_OPTIONS_USER, h->user);
            h->state = S_NONE;
        } else {
            h->state = S_ASK_USER;
            ask(h, "login as: ", 1);
        }
    }
    h->kick = 1;
    return 1;          /* a failure is told to the caller over the line */
}

/* Which way to try next, after the host said no (or before the first try). */
static void next_method(ssh *h)
{
    char buf[400];
    if (h->password[0] && !h->used_password && (h->methods & SSH_AUTH_METHOD_PASSWORD)) {
        h->state = S_PASSWORD;
    } else if (h->methods & SSH_AUTH_METHOD_INTERACTIVE) {
        h->state = S_KBD;
    } else if (h->methods & SSH_AUTH_METHOD_PASSWORD) {
        h->state = S_ASK_PASSWORD;
        snprintf(buf, sizeof buf, "%s@%s's password: ", h->user, h->host);
        ask(h, buf, 0);
    } else fail(h, "the host takes no password or typed login (keys only?)");
}

static void denied(ssh *h)
{
    if (++h->tries >= TRIES) { fail(h, "access denied"); return; }
    say(h, "Access denied\r\n");
    h->methods = ssh_userauth_list(h->ss, NULL);
    next_method(h);
}

/* The prompts of one keyboard-interactive round: answer those the given
 * password fits, ask the caller the rest. */
static void kbd_prompt(ssh *h)
{
    char echo = 0;
    const char *p;
    while (h->kbd_i < h->kbd_n) {
        p = ssh_userauth_kbdint_getprompt(h->ss, (unsigned)h->kbd_i, &echo);
        if (!echo && h->password[0] && !h->used_password) {
            ssh_userauth_kbdint_setanswer(h->ss, (unsigned)h->kbd_i, h->password);
            h->used_password = 1;
            h->kbd_i++;
            continue;
        }
        h->state = S_KBD_ASK;
        ask(h, p ? p : "", echo);
        return;
    }
    h->state = S_KBD;
    h->kick = 1;
}

/* Move the login on as far as it goes now. */
static void step(ssh *h)
{
    int r, guard;
    for (guard = 0; guard < 16; guard++) {
        switch (h->state) {
        case S_ASK_USER:
            if (!h->line_ready) return;
            if (!h->nline) { ask(h, "login as: ", 1); return; }
            snprintf(h->user, sizeof h->user, "%.*s", h->nline, h->line);
            ssh_options_set(h->ss, SSH_OPTIONS_USER, h->user);
            h->line_ready = 0;
            h->state = S_NONE;
            break;
        case S_NONE:
            r = ssh_userauth_none(h->ss, NULL);
            if (r == SSH_AUTH_AGAIN) return;
            if (r == SSH_AUTH_SUCCESS) { h->state = S_CHANNEL; break; }
            if (r == SSH_AUTH_ERROR) { fail(h, ssh_get_error(h->ss)); return; }
            h->methods = ssh_userauth_list(h->ss, NULL);
            next_method(h);
            break;
        case S_ASK_PASSWORD:
            if (!h->line_ready) return;
            snprintf(h->password, sizeof h->password, "%.*s", h->nline, h->line);
            memset(h->line, 0, sizeof h->line);
            h->line_ready = 0;
            h->used_password = 0;
            h->state = S_PASSWORD;
            break;
        case S_PASSWORD:
            r = ssh_userauth_password(h->ss, NULL, h->password);
            if (r == SSH_AUTH_AGAIN) return;
            h->used_password = 1;
            memset(h->password, 0, sizeof h->password);
            if (r == SSH_AUTH_SUCCESS) { h->state = S_CHANNEL; break; }
            if (r == SSH_AUTH_ERROR) { fail(h, ssh_get_error(h->ss)); return; }
            denied(h);
            break;
        case S_KBD:
            r = ssh_userauth_kbdint(h->ss, NULL, NULL);
            if (r == SSH_AUTH_AGAIN) return;
            if (r == SSH_AUTH_SUCCESS) { h->state = S_CHANNEL; break; }
            if (r == SSH_AUTH_INFO) {
                const char *t;
                h->kbd_n = ssh_userauth_kbdint_getnprompts(h->ss);
                h->kbd_i = 0;
                t = ssh_userauth_kbdint_getname(h->ss);
                if (t && *t) { say(h, t); say(h, "\r\n"); }
                t = ssh_userauth_kbdint_getinstruction(h->ss);
                if (t && *t) { say(h, t); say(h, "\r\n"); }
                kbd_prompt(h);
                if (h->state == S_KBD_ASK) return;
                break;
            }
            if (r == SSH_AUTH_ERROR) { fail(h, ssh_get_error(h->ss)); return; }
            denied(h);
            break;
        case S_KBD_ASK:
            if (!h->line_ready) return;
            h->line[h->nline] = 0;
            ssh_userauth_kbdint_setanswer(h->ss, (unsigned)h->kbd_i, h->line);
            memset(h->line, 0, sizeof h->line);
            h->line_ready = 0;
            h->kbd_i++;
            kbd_prompt(h);
            if (h->state == S_KBD_ASK) return;
            break;
        case S_CHANNEL:
            if (!h->ch) {
                LOGI(h->tag, "SSH: logged in as %s", h->user);
                h->ch = ssh_channel_new(h->ss);
                if (!h->ch) { fail(h, ssh_get_error(h->ss)); return; }
            }
            r = ssh_channel_open_session(h->ch);
            if (r == SSH_AGAIN) return;
            if (r != SSH_OK) { fail(h, ssh_get_error(h->ss)); return; }
            h->state = S_PTY;
            break;
        case S_PTY:
            r = ssh_channel_request_pty_size(h->ch, h->term, 80, 24);
            if (r == SSH_AGAIN) return;
            if (r != SSH_OK) { fail(h, "the host gave no terminal"); return; }
            h->state = S_SHELL;
            break;
        case S_SHELL:
            r = ssh_channel_request_shell(h->ch);
            if (r == SSH_AGAIN) return;
            if (r != SSH_OK) { fail(h, "the host gave no shell"); return; }
            h->state = S_DATA;
            return;
        default:
            return;
        }
    }
}

static int s_read(sm2_sec *s, unsigned char *b, int n)
{
    ssh *h = (ssh *)s;
    int r;
    h->kick = 0;
    if (h->state != S_DATA && h->state != S_FAILED && h->state != S_CLOSED) step(h);
    if (h->nout) {
        r = h->nout < n ? h->nout : n;
        memcpy(b, h->out, (size_t)r);
        memmove(h->out, h->out + r, (size_t)(h->nout - r));
        h->nout -= r;
        return r;
    }
    if (h->state == S_FAILED || h->state == S_CLOSED) return 0;
    if (h->state != S_DATA) {
        /* nothing for the caller yet; let libssh read what has come */
        if (ssh_is_connected(h->ss) == 0) { h->state = S_CLOSED; return 0; }
        return -1;
    }
    r = ssh_channel_read_nonblocking(h->ch, b, (uint32_t)n, 0);
    if (r > 0) return r;
    if (r == 0 && !ssh_channel_is_eof(h->ch) && !ssh_channel_is_closed(h->ch)) {
        /* standard error goes to the caller too */
        r = ssh_channel_read_nonblocking(h->ch, b, (uint32_t)n, 1);
        if (r > 0) return r;
        if (r == 0) return -1;
    }
    if (r == SSH_ERROR) LOGD(h->tag, "SSH: %s", ssh_get_error(h->ss));
    h->state = S_CLOSED;
    return 0;
}

/* Typing while logging in: a line, echoed unless it is a password. */
static void typed(ssh *h, const unsigned char *d, int n)
{
    int i;
    for (i = 0; i < n && !h->line_ready; i++) {
        unsigned char c = d[i];
        if (c == '\r' || c == '\n') {
            if (c == '\n' && h->nline == 0 && i > 0 && d[i - 1] == '\r') continue;
            h->line_ready = 1;
            say(h, "\r\n");
            h->kick = 1;
        } else if (c == 8 || c == 127) {
            if (h->nline) { h->nline--; if (h->echo) say(h, "\b \b"); }
        } else if (c >= 32 && h->nline < (int)sizeof h->line - 1) {
            h->line[h->nline++] = (char)c;
            if (h->echo) { char e[2]; e[0] = (char)c; e[1] = 0; say(h, e); }
        }
    }
    if (n) h->kick = 1;
}

static int s_write(sm2_sec *s, const unsigned char *d, int n)
{
    ssh *h = (ssh *)s;
    uint32_t win;
    int r;
    if (h->state == S_CLOSED || h->state == S_FAILED) return -1;
    if (h->state != S_DATA) {
        if (h->state == S_ASK_USER || h->state == S_ASK_PASSWORD || h->state == S_KBD_ASK) typed(h, d, n);
        return n;              /* typing ahead of the shell is dropped, as a slow login would */
    }
    win = ssh_channel_window_size(h->ch);
    if (win == 0) return 0;
    if ((uint32_t)n > win) n = (int)win;
    r = ssh_channel_write(h->ch, d, (uint32_t)n);
    if (r == SSH_ERROR) { LOGD(h->tag, "SSH: %s", ssh_get_error(h->ss)); return -1; }
    return r;
}

static int s_wants_write(sm2_sec *s)
{
    ssh *h = (ssh *)s;
    if (h->state == S_CLOSED || h->state == S_FAILED) return 0;
    /* The poll flag can stay up with nothing left to send (libssh clears it
     * only in a poll of its own), so ask the flush whether bytes remain. */
    if (ssh_get_poll_flags(h->ss) & SSH_WRITE_PENDING)
        return ssh_blocking_flush(h->ss, 0) == SSH_AGAIN;
    return 0;
}

/* Anything to read without the socket waking us?  libssh reads the socket
 * inside its other calls (a write, a flush), so a packet can sit in its
 * buffers with nothing left on the socket to say so. */
static int s_pending(sm2_sec *s)
{
    ssh *h = (ssh *)s;
    if (h->nout > 0 || h->kick) return 1;
    if (h->state != S_DATA || !h->ch) return 0;
    return ssh_channel_poll(h->ch, 0) != 0 || ssh_channel_poll(h->ch, 1) != 0;
}

static int s_busy(sm2_sec *s)
{
    switch (((ssh *)s)->state) {
    case S_NONE: case S_PASSWORD: case S_KBD: case S_CHANNEL: case S_PTY: case S_SHELL: return 1;
    default: return 0;           /* done, or waiting on the caller's typing */
    }
}

static int s_close(sm2_sec *s)
{
    ssh *h = (ssh *)s;
    if (h->ch) {
        if (h->state == S_DATA && ssh_channel_is_open(h->ch)) ssh_channel_close(h->ch);
        ssh_channel_free(h->ch);
    }
    ssh_disconnect(h->ss);
    ssh_free(h->ss);                      /* closes the socket */
    memset(h, 0, sizeof *h);
    free(h);
    return 1;
}

static const sm2_sec_ops SSH_OPS = { s_handshake, s_read, s_write, s_wants_write, s_pending, s_busy, s_close };

sm2_sec *sm2_ssh_client(sm2_sock s, const char *host, int port, const char *user,
                        const char *password, const char *term,
                        const sm2_sec_cfg *cfg, const char *tag, char *err, int errlen)
{
    static int inited;
    ssh *h;
    socket_t fd = (socket_t)s;
    bool no = false;

    if (!inited) { ssh_init(); inited = 1; }
    h = (ssh *)calloc(1, sizeof *h);
    if (!h) abort();
    h->base.ops = &SSH_OPS;
    h->cfg = *cfg;
    snprintf(h->host, sizeof h->host, "%s", host);
    snprintf(h->user, sizeof h->user, "%s", user && *user ? user : cfg->ssh_user);
    snprintf(h->password, sizeof h->password, "%s", password ? password : "");
    snprintf(h->term, sizeof h->term, "%s", cfg->ssh_term[0] ? cfg->ssh_term : term && *term ? term : "ansi");
    snprintf(h->tag, sizeof h->tag, "%s", tag);
    h->ss = ssh_new();
    if (!h->ss) { free(h); snprintf(err, (size_t)errlen, "SSH: out of memory"); return NULL; }
    ssh_options_set(h->ss, SSH_OPTIONS_HOST, host);
    ssh_options_set(h->ss, SSH_OPTIONS_PORT, &port);
    ssh_options_set(h->ss, SSH_OPTIONS_PROCESS_CONFIG, &no);     /* not ~/.ssh/config */
    ssh_options_set(h->ss, SSH_OPTIONS_KNOWNHOSTS, cfg->known_hosts);
    ssh_options_set(h->ss, SSH_OPTIONS_GLOBAL_KNOWNHOSTS, cfg->known_hosts);
    if (h->user[0]) ssh_options_set(h->ss, SSH_OPTIONS_USER, h->user);
    if (ssh_options_set(h->ss, SSH_OPTIONS_FD, &fd) != SSH_OK) {
        snprintf(err, (size_t)errlen, "SSH: %s", ssh_get_error(h->ss));
        ssh_free(h->ss);
        free(h);
        return NULL;
    }
    ssh_set_blocking(h->ss, 0);
    h->state = S_CONNECT;
    return &h->base;
}

#endif
