/*
 * SPDX-License-Identifier: GPL-3.0-or-later
 * Copyright (C) 2026 Joseph Quinn
 *
 * TCP helpers (see net.h).
 */
#ifndef _WIN32
#  define _POSIX_C_SOURCE 200809L
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "net.h"

#ifdef _WIN32
typedef int socklen_t_;
#  define SOCK_ERR() WSAGetLastError()
#  define IN_PROGRESS(e) ((e) == WSAEWOULDBLOCK || (e) == WSAEINPROGRESS)
#  define IS_REFUSED(e) ((e) == WSAECONNREFUSED)
#else
#  include <errno.h>
#  include <netdb.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <arpa/inet.h>
#  include <sys/socket.h>
#  include <unistd.h>
typedef socklen_t socklen_t_;
#  define SOCK_ERR() errno
#  define IN_PROGRESS(e) ((e) == EINPROGRESS || (e) == EWOULDBLOCK)
#  define IS_REFUSED(e) ((e) == ECONNREFUSED)
#endif

static void err_text(int e, char *buf, int len)
{
#ifdef _WIN32
    char m[160];
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, (DWORD)e, 0, m, sizeof m, NULL);
    while (n && (m[n - 1] == '\r' || m[n - 1] == '\n' || m[n - 1] == '.')) m[--n] = 0;
    snprintf(buf, (size_t)len, "%s", n ? m : "socket error");
#else
    snprintf(buf, (size_t)len, "%s", strerror(e));
#endif
}

int sm2_parse_hostport(const char *s, char *host, int hostlen, int *port)
{
    const char *colon;
    char *end;
    long v;
    host[0] = 0;
    if (s[0] == '[') {
        const char *rb = strchr(s, ']');
        if (!rb || rb[1] != ':') return -1;
        snprintf(host, (size_t)hostlen, "%.*s", (int)(rb - s - 1), s + 1);
        colon = rb + 1;
    } else {
        colon = strrchr(s, ':');
        if (colon && strchr(s, ':') != colon) return -1;    /* bare IPv6 needs brackets */
        if (colon) snprintf(host, (size_t)hostlen, "%.*s", (int)(colon - s), s);
    }
    v = strtol(colon ? colon + 1 : s, &end, 10);
    if (*end || end == (colon ? colon + 1 : s) || v < 0 || v > 65535) return -1;
    *port = (int)v;
    return 0;
}

void sm2_tcp_nodelay(sm2_sock s)
{
    int on = 1;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof on);
}

static struct addrinfo *resolve(const char *host, int port, int passive, char *err, int errlen)
{
    struct addrinfo hints, *res = NULL;
    char ps[16];
    int r;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    if (passive) hints.ai_flags = AI_PASSIVE;
    snprintf(ps, sizeof ps, "%d", port);
    r = getaddrinfo(host && host[0] ? host : NULL, ps, &hints, &res);
    if (r || !res) {
        snprintf(err, (size_t)errlen, "%s: %s", host && host[0] ? host : "*", gai_strerror(r));
        return NULL;
    }
    return res;
}

static sm2_sock try_listen(const struct addrinfo *a, int dual, char *err, int errlen)
{
    int on = 1, off = 0;
    sm2_sock s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
    if (s == SM2_BAD_SOCK) { err_text(SOCK_ERR(), err, errlen); return s; }
#ifndef _WIN32
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof on);
#else
    (void)on;
#endif
    if (dual && a->ai_family == AF_INET6)
        setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (const char *)&off, sizeof off);
    if (bind(s, a->ai_addr, (socklen_t_)a->ai_addrlen) == 0 && listen(s, 8) == 0) {
        sm2_sock_nonblock(s);
        return s;
    }
    err_text(SOCK_ERR(), err, errlen);
    sm2_sock_close(s);
    return SM2_BAD_SOCK;
}

sm2_sock sm2_tcp_listen(const char *host, int port, char *err, int errlen)
{
    struct addrinfo *res, *a;
    sm2_sock s = SM2_BAD_SOCK;
    int any = !(host && host[0]);

    res = resolve(host, port, 1, err, errlen);
    if (!res) return SM2_BAD_SOCK;
    /* Every address: IPv6 with IPv4 mapped onto it where the system allows,
     * else the addresses in the order the resolver gave them. */
    if (any)
        for (a = res; a && s == SM2_BAD_SOCK; a = a->ai_next)
            if (a->ai_family == AF_INET6) s = try_listen(a, 1, err, errlen);
    for (a = res; a && s == SM2_BAD_SOCK; a = a->ai_next)
        if (!any || a->ai_family != AF_INET6) s = try_listen(a, 0, err, errlen);
    freeaddrinfo(res);
    return s;
}

int sm2_sock_local_port(sm2_sock s)
{
    struct sockaddr_storage ss;
    socklen_t_ len = sizeof ss;
    if (getsockname(s, (struct sockaddr *)&ss, &len)) return -1;
    if (ss.ss_family == AF_INET) return ntohs(((struct sockaddr_in *)&ss)->sin_port);
    if (ss.ss_family == AF_INET6) return ntohs(((struct sockaddr_in6 *)&ss)->sin6_port);
    return -1;
}

sm2_sock sm2_tcp_accept(sm2_sock l, char *peer, int peerlen)
{
    struct sockaddr_storage ss;
    socklen_t_ len = sizeof ss;
    char h[256] = "?", p[32] = "?";
    sm2_sock s = accept(l, (struct sockaddr *)&ss, &len);
    if (s == SM2_BAD_SOCK) return s;
    getnameinfo((struct sockaddr *)&ss, len, h, sizeof h, p, sizeof p, NI_NUMERICHOST | NI_NUMERICSERV);
    if (peer) snprintf(peer, (size_t)peerlen, strchr(h, ':') ? "[%s]:%s" : "%s:%s", h, p);
    sm2_sock_nonblock(s);
    sm2_tcp_nodelay(s);
    return s;
}

sm2_sock sm2_tcp_connect_start(const char *host, int port, char *err, int errlen)
{
    struct addrinfo *res = resolve(host, port, 0, err, errlen), *a;
    sm2_sock s = SM2_BAD_SOCK;
    if (!res) return SM2_BAD_SOCK;
    /* The first address that a connect can start on; a refusal shows up later. */
    for (a = res; a; a = a->ai_next) {
        int e;
        s = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        if (s == SM2_BAD_SOCK) continue;
        sm2_sock_nonblock(s);
        sm2_tcp_nodelay(s);
        if (connect(s, a->ai_addr, (socklen_t_)a->ai_addrlen) == 0) break;
        e = SOCK_ERR();
        if (IN_PROGRESS(e)) break;
        err_text(e, err, errlen);
        sm2_sock_close(s);
        s = SM2_BAD_SOCK;
    }
    freeaddrinfo(res);
    return s;
}

int sm2_tcp_connect_result(sm2_sock s, int *refused, char *err, int errlen)
{
    int e = 0;
    socklen_t_ len = sizeof e;
    *refused = 0;
    if (getsockopt(s, SOL_SOCKET, SO_ERROR, (char *)&e, &len)) e = SOCK_ERR();
    if (!e) return 0;
    *refused = IS_REFUSED(e);
    err_text(e, err, errlen);
    return -1;
}
