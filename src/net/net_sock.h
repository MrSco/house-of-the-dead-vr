/* TIME CRISIS 2'S OWN COPY of namco-2x-systems engine/net_sock.h (copied 2026-10-21). TC2 is independent of the System 22 project: change it here. */
/* net_sock.h -- the small UDP portability layer of the online-play library (engine/net.c client, engine/net_host.c built-in
 * host). Windows: link ws2_32 (and iphlpapi is NOT needed: LAN discovery uses the limited broadcast + loopback there). */
#ifndef ENG_NET_SOCK_H
#define ENG_NET_SOCK_H
#include <stdint.h>
#include <string.h>
#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET eng_sock_t;
#define ENG_SOCK_BAD INVALID_SOCKET
static inline int eng_sock_would_block(void) { return WSAGetLastError() == WSAEWOULDBLOCK || WSAGetLastError() == WSAECONNRESET; }
#elif defined(__EMSCRIPTEN__)
/* The browser (docs/web.md): no UDP, so each socket is a WebSocket to a UDP bridge (tools/web/udp_bridge.py) that sends
 * and receives the very same datagrams for it (net_sock_web.c). The calls below keep their POSIX names here. */
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <net/if.h>
#include "net_sock_web.h"
typedef int eng_sock_t;
#define ENG_SOCK_BAD (-1)
#define socket(d, t, p) web_udp_socket(d, t, p)
#define bind(s, a, l) web_udp_bind(s, a, l)
#define sendto(s, b, n, f, a, l) web_udp_sendto(s, b, n, f, a, l)
#define recvfrom(s, b, n, f, a, l) web_udp_recvfrom(s, b, n, f, a, l)
#define setsockopt(s, l, o, v, n) ((void)(s), (void)(v), 0)
#define getaddrinfo(h, p, i, r) web_getaddrinfo(h, p, i, r)
#define freeaddrinfo(r) web_freeaddrinfo(r)
#define closesocket web_udp_close
#include <ifaddrs.h>
#define getifaddrs(p) ((void)(p), -1)   /* (the browser lists no network interfaces) */
#define freeifaddrs(p) ((void)(p))
static inline int eng_sock_would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNREFUSED; }
#else
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <ifaddrs.h>
#include <net/if.h>
typedef int eng_sock_t;
#define ENG_SOCK_BAD (-1)
#ifndef closesocket
#define closesocket close
#endif
static inline int eng_sock_would_block(void) { return errno == EAGAIN || errno == EWOULDBLOCK || errno == ECONNREFUSED; }
#endif

static inline void eng_sock_init(void)              /* Winsock must be up before getaddrinfo AND socket */
{
#ifdef _WIN32
    static int wsa;
    if (!wsa) { WSADATA w; wsa = WSAStartup(MAKEWORD(2, 2), &w) == 0; }
#endif
}
static inline void eng_sock_nonblock(eng_sock_t s)
{
#ifdef _WIN32
    u_long nb = 1; ioctlsocket(s, FIONBIO, &nb);
#elif defined(__EMSCRIPTEN__)
    (void)s;   /* (always: web_udp_recvfrom never waits) */
#else
    fcntl(s, F_SETFL, fcntl(s, F_GETFL) | O_NONBLOCK);
#endif
}
static inline int eng_addr_eq(const struct sockaddr_storage *a, const struct sockaddr_storage *b)
{
    if (a->ss_family != b->ss_family) return 0;
    if (a->ss_family == AF_INET) {
        const struct sockaddr_in *x = (const struct sockaddr_in *)a, *y = (const struct sockaddr_in *)b;
        return x->sin_port == y->sin_port && x->sin_addr.s_addr == y->sin_addr.s_addr;
    }
    if (a->ss_family == AF_INET6) {
        const struct sockaddr_in6 *x = (const struct sockaddr_in6 *)a, *y = (const struct sockaddr_in6 *)b;
        return x->sin6_port == y->sin6_port && !memcmp(&x->sin6_addr, &y->sin6_addr, sizeof x->sin6_addr);
    }
    return 0;
}
#endif
