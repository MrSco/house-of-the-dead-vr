/* net_sock_web.h -- UDP sockets in the browser (docs/web.md, "Online play"): net_sock.h maps socket(), sendto(),
 * recvfrom(), getaddrinfo() ... onto these when built with Emscripten. Each socket is a WebSocket from the page to a UDP
 * bridge (tools/web/udp_bridge.py), which keeps one UDP socket for it and passes the datagrams both ways, so the lobby
 * server, the relay and every other player see an ordinary NMN2 client. net_sock_web.c. */
#ifndef NET_SOCK_WEB_H
#define NET_SOCK_WEB_H
#include <stddef.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <netdb.h>
#ifdef __cplusplus
extern "C" {
#endif
int web_udp_socket(int domain, int type, int protocol);   /* -1 (errno ENETDOWN) when the page has no bridge */
int web_udp_bind(int s, const struct sockaddr *a, socklen_t len);   /* -1: nothing listens in a browser */
ssize_t web_udp_sendto(int s, const void *buf, size_t n, int flags, const struct sockaddr *to, socklen_t len);
ssize_t web_udp_recvfrom(int s, void *buf, size_t n, int flags, struct sockaddr *from, socklen_t *len);   /* never waits */
int web_udp_close(int s);
/* a name resolves to an address of its own (198.18.x.y, which no one uses) that stands for it: the bridge looks the
 * name up; a dotted address is itself */
int web_getaddrinfo(const char *host, const char *port, const struct addrinfo *hints, struct addrinfo **res);
void web_freeaddrinfo(struct addrinfo *res);
/* the page: a datagram from the bridge for socket s, from host:port (host as the socket named it, or dotted) */
void web_udp_deliver(int s, const unsigned char *data, int len, const char *host, int port);
void web_udp_failed(int s);        /* the page: socket s's WebSocket closed or could not open */
void web_udp_set_bridge(int on);   /* the page, at its start: 1 when it has a bridge's address */
#ifdef __cplusplus
}
#endif
#endif
