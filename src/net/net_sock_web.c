/* net_sock_web.c -- net_sock_web.h: UDP sockets for the browser build, over WebSockets to a UDP bridge (docs/web.md).
 *
 * The WebSockets live on the page's main thread (only it returns to the browser's event loop, where their messages
 * arrive); the network code runs on its own threads. So a send is handed to the main thread (queued, never waited for),
 * and what arrives is queued here by the page (web_udp_deliver) for recvfrom to take. One WebSocket message is one
 * datagram, both ways:
 *   byte 0      1 (the framing's version)
 *   bytes 1-2   the far end's UDP port, big-endian
 *   byte 3      n, the length of its host
 *   n bytes     the host: a name as getaddrinfo was given it ("zonesync.net") or a dotted IPv4 address
 *   the rest    the datagram
 * The bridge resolves names itself; a name stands here for an address of its own in 198.18.0.0/15 (set aside for
 * benchmarks: no real peer has one), so the NMN2 code compares addresses exactly as on every other platform. */
#ifdef __EMSCRIPTEN__   /* (the other builds compile every src/net file: build_quest.py) */
#include "net_sock_web.h"
#include <emscripten.h>
#include <emscripten/threading.h>
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

enum { SOCKS = 16, QUEUE = 256, MAX_DGRAM = 1500, NAMES = 64 };
typedef struct { int len, port; char host[64]; unsigned char data[MAX_DGRAM]; } Dgram;
static struct {
    int used, failed, gen;
    Dgram *q;                 /* QUEUE datagrams, a ring */
    int head, tail;
} S[SOCKS];
static char names[NAMES][64];
static int name_count;
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
/* the page has a bridge to send through (set once by the page before the game starts: no thread waits on the page) */
static volatile int web_udp_bridge;
EMSCRIPTEN_KEEPALIVE void web_udp_set_bridge(int on) { web_udp_bridge = on; }

static int id_of(int slot) { return slot + SOCKS * S[slot].gen; }
static int slot_of(int id) {
    if (id < 0) return -1;
    const int slot = id % SOCKS;
    return S[slot].used && id_of(slot) == id ? slot : -1;
}

int web_udp_socket(int domain, int type, int protocol) {
    (void)protocol;
    if (domain != AF_INET || type != SOCK_DGRAM) { errno = EAFNOSUPPORT; return -1; }
    if (!web_udp_bridge) {
        errno = ENETDOWN;   /* (the page has no bridge: docs/web.md) */
        return -1;
    }
    pthread_mutex_lock(&mu);
    int slot = -1;
    for (int i = 0; i < SOCKS && slot < 0; i++) if (!S[i].used) slot = i;
    if (slot < 0) { pthread_mutex_unlock(&mu); errno = EMFILE; return -1; }
    if (!S[slot].q) S[slot].q = malloc(sizeof(Dgram) * QUEUE);
    if (!S[slot].q) { pthread_mutex_unlock(&mu); errno = ENOMEM; return -1; }
    S[slot].used = 1; S[slot].failed = 0; S[slot].gen++; S[slot].head = S[slot].tail = 0;
    const int id = id_of(slot);
    pthread_mutex_unlock(&mu);
    MAIN_THREAD_ASYNC_EM_ASM({ Module.hotdUdpOpen($0); }, id);
    return id;
}

int web_udp_bind(int s, const struct sockaddr *a, socklen_t len) {
    (void)s; (void)a; (void)len;
    errno = EADDRINUSE;   /* (a page cannot listen: hosting on the local network is for the apps) */
    return -1;
}

/* an address as the bridge is told it: a name's own, or dotted */
static int host_of(const struct sockaddr_in *a, char *out, size_t n) {
    const uint32_t ip = ntohl(a->sin_addr.s_addr);
    if ((ip >> 17) == (0xC6120000u >> 17)) {   /* 198.18.0.0/15: a name */
        const uint32_t i = (ip & 0x1FFFFu) - 1;
        pthread_mutex_lock(&mu);
        const int ok = i < (uint32_t)name_count;
        if (ok) { strncpy(out, names[i], n - 1); out[n - 1] = 0; }
        pthread_mutex_unlock(&mu);
        return ok;
    }
    return inet_ntop(AF_INET, &a->sin_addr, out, (socklen_t)n) != NULL;
}

ssize_t web_udp_sendto(int s, const void *buf, size_t n, int flags, const struct sockaddr *to, socklen_t len) {
    (void)flags;
    pthread_mutex_lock(&mu);
    const int slot = slot_of(s), failed = slot >= 0 && S[slot].failed;
    pthread_mutex_unlock(&mu);
    if (slot < 0) { errno = EBADF; return -1; }
    if (failed) { errno = ENETDOWN; return -1; }
    if (!to || len < (socklen_t)sizeof(struct sockaddr_in) || to->sa_family != AF_INET || n > MAX_DGRAM) { errno = EINVAL; return -1; }
    char host[64];
    if (!host_of((const struct sockaddr_in *)to, host, sizeof host)) { errno = EHOSTUNREACH; return -1; }
    /* the message as the bridge takes it, built here; the page sends it and frees it */
    const size_t hl = strlen(host), total = 4 + hl + n;
    unsigned char *m = malloc(total);
    if (!m) { errno = ENOMEM; return -1; }
    const int port = ntohs(((const struct sockaddr_in *)to)->sin_port);
    m[0] = 1; m[1] = (unsigned char)(port >> 8); m[2] = (unsigned char)port; m[3] = (unsigned char)hl;
    memcpy(m + 4, host, hl);
    memcpy(m + 4 + hl, buf, n);
    MAIN_THREAD_ASYNC_EM_ASM({ Module.hotdUdpSend($0, $1, $2); }, s, m, (int)total);
    return (ssize_t)n;
}

ssize_t web_udp_recvfrom(int s, void *buf, size_t n, int flags, struct sockaddr *from, socklen_t *len) {
    (void)flags;
    pthread_mutex_lock(&mu);
    const int slot = slot_of(s);
    if (slot < 0) { pthread_mutex_unlock(&mu); errno = EBADF; return -1; }
    if (S[slot].head == S[slot].tail) {
        const int failed = S[slot].failed;
        pthread_mutex_unlock(&mu);
        errno = failed ? ENETDOWN : EAGAIN;
        return -1;
    }
    const Dgram *d = &S[slot].q[S[slot].head];
    const size_t got = (size_t)d->len < n ? (size_t)d->len : n;
    memcpy(buf, d->data, got);
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons((uint16_t)d->port);
    if (inet_pton(AF_INET, d->host, &a.sin_addr) != 1) {
        a.sin_addr.s_addr = 0;
        for (int i = 0; i < name_count; i++)
            if (!strcmp(names[i], d->host)) { a.sin_addr.s_addr = htonl(0xC6120000u + (uint32_t)i + 1); break; }
    }
    S[slot].head = (S[slot].head + 1) % QUEUE;
    pthread_mutex_unlock(&mu);
    if (from && len) {
        const socklen_t l = *len < (socklen_t)sizeof a ? *len : (socklen_t)sizeof a;
        memcpy(from, &a, (size_t)l);
        *len = (socklen_t)sizeof a;
    }
    return (ssize_t)got;
}

int web_udp_close(int s) {
    pthread_mutex_lock(&mu);
    const int slot = slot_of(s);
    if (slot >= 0) S[slot].used = 0;
    pthread_mutex_unlock(&mu);
    if (slot < 0) { errno = EBADF; return -1; }
    MAIN_THREAD_ASYNC_EM_ASM({ Module.hotdUdpClose($0); }, s);
    return 0;
}

EMSCRIPTEN_KEEPALIVE void web_udp_deliver(int s, const unsigned char *data, int len, const char *host, int port) {
    if (len < 0 || len > MAX_DGRAM) return;
    pthread_mutex_lock(&mu);
    const int slot = slot_of(s);
    if (slot >= 0) {
        const int next = (S[slot].tail + 1) % QUEUE;
        if (next != S[slot].head) {   /* (full: dropped, as a busy socket's buffer drops) */
            Dgram *d = &S[slot].q[S[slot].tail];
            d->len = len; d->port = port;
            strncpy(d->host, host, sizeof d->host - 1);
            d->host[sizeof d->host - 1] = 0;
            memcpy(d->data, data, (size_t)len);
            S[slot].tail = next;
        }
    }
    pthread_mutex_unlock(&mu);
}
EMSCRIPTEN_KEEPALIVE void web_udp_failed(int s) {
    pthread_mutex_lock(&mu);
    const int slot = slot_of(s);
    if (slot >= 0) S[slot].failed = 1;
    pthread_mutex_unlock(&mu);
}

int web_getaddrinfo(const char *host, const char *port, const struct addrinfo *hints, struct addrinfo **res) {
    (void)hints;
    if (!host || !*host || !res) return EAI_NONAME;
    struct { struct addrinfo ai; struct sockaddr_in sa; } *r = calloc(1, sizeof *r);
    if (!r) return EAI_MEMORY;
    r->sa.sin_family = AF_INET;
    r->sa.sin_port = htons((uint16_t)(port ? atoi(port) : 0));
    if (inet_pton(AF_INET, host, &r->sa.sin_addr) != 1) {
        /* a name: letters, digits, dots and dashes only (it goes to the bridge as it is) */
        const size_t hl = strlen(host);
        int ok = hl < 64;
        for (const char *c = host; ok && *c; c++)
            ok = (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '-';
        if (!ok) { free(r); return EAI_NONAME; }
        pthread_mutex_lock(&mu);
        int i = 0;
        while (i < name_count && strcmp(names[i], host)) i++;
        if (i == name_count && name_count < NAMES) { strcpy(names[name_count], host); name_count++; }
        const int known = i < name_count;
        pthread_mutex_unlock(&mu);
        if (!known) { free(r); return EAI_MEMORY; }
        r->sa.sin_addr.s_addr = htonl(0xC6120000u + (uint32_t)i + 1);
    }
    r->ai.ai_family = AF_INET;
    r->ai.ai_socktype = SOCK_DGRAM;
    r->ai.ai_addrlen = sizeof r->sa;
    r->ai.ai_addr = (struct sockaddr *)&r->sa;
    *res = &r->ai;
    return 0;
}
void web_freeaddrinfo(struct addrinfo *res) { free(res); }
#endif
