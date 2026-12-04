#!/usr/bin/env python3
"""The browser build's UDP bridge (docs/web.md): online play's datagrams, which a page can't send, carried over
WebSockets. Each WebSocket is one UDP socket here; every message, both ways, is one datagram:

    byte 0      1 (the framing's version)
    bytes 1-2   the far end's UDP port, big-endian
    byte 3      n, the length of its host
    n bytes     the host: a name ("zonesync.net") or a dotted IPv4 address (the bridge resolves names)
    the rest    the datagram

(src/net/net_sock_web.c is the other end.) A page plays with every other platform this way: the lobby server and the
other players see an ordinary UDP client, at this machine's address.

    python tools/web/udp_bridge.py [--port 8790] [--ports 27750] [--local]

What it lets through: only UDP port 27750 (online play's: --ports), never to a private, loopback, link-local,
multicast or reserved address (--local allows them, for a lobby server or a friend on this network: never on a public
bridge), datagrams of at most 1400 bytes, 600 a second and 300 KB a second for each socket, 16 sockets from one
address and 2000 in all; and back only datagrams from an address the page sent to (as a NAT does). It keeps no logs of
what it carries.

Also the browser build's local server (scripts/serve_web.py, --static): the page and the module with the headers it
needs (cross-origin isolation: COOP and COEP), crash reports printed here (POST /v1/reports), the bridge at /udp.
Standard library only (asyncio).
"""
import argparse
import asyncio
import base64
import hashlib
import ipaddress
import json
import mimetypes
import os
import socket
import struct
import sys
import time
import urllib.parse

WS_GUID = b'258EAFA5-E914-47DA-95CA-C5AB0DC85B11'
MAX_DGRAM = 1400
RATE_PKTS, RATE_BYTES = 600, 300_000
PER_IP, TOTAL = 16, 2000
HOST_LEN = 255


def log(*a):
    print('[bridge]', *a, flush=True)


def public(ip):
    a = ipaddress.ip_address(ip)
    return not (a.is_private or a.is_loopback or a.is_link_local or a.is_multicast or a.is_reserved or a.is_unspecified
                or ip.endswith('.255'))


class Bucket:
    def __init__(self, rate):
        self.rate, self.tokens, self.t = rate, float(rate), time.monotonic()

    def take(self, n=1):
        now = time.monotonic()
        self.tokens = min(self.rate, self.tokens + (now - self.t) * self.rate)
        self.t = now
        if self.tokens < n: return False
        self.tokens -= n
        return True


class Udp(asyncio.DatagramProtocol):
    def __init__(self, link):
        self.link = link

    def datagram_received(self, data, addr):
        self.link.from_udp(data, addr)

    def error_received(self, exc):   # (ICMP unreachable and the like: UDP loses it quietly)
        pass


class Link:
    """One WebSocket: its UDP socket, the addresses it sent to (only they get back), its limits."""
    def __init__(self, bridge, writer, peer):
        self.bridge, self.writer, self.peer = bridge, writer, peer
        self.udp = None
        self.sent_to = {}           # ip -> last time (an hour's memory)
        self.names = {}             # name -> (ip, when)
        self.name_of = {}           # ip -> the name the page sent to it by
        self.pkts, self.bytes = Bucket(RATE_PKTS), Bucket(RATE_BYTES)
        self.closed = False

    async def open(self):
        loop = asyncio.get_running_loop()
        self.udp, _ = await loop.create_datagram_endpoint(lambda: Udp(self), local_addr=('0.0.0.0', 0), family=socket.AF_INET)

    async def resolve(self, host):
        try:
            ipaddress.IPv4Address(host)
            return host
        except ValueError:
            pass
        hit = self.names.get(host)
        if hit and time.monotonic() - hit[1] < 300: return hit[0]
        try:
            infos = await asyncio.get_running_loop().getaddrinfo(host, None, family=socket.AF_INET, type=socket.SOCK_DGRAM)
        except OSError:
            return None
        ip = infos[0][4][0] if infos else None
        if len(self.names) > 64: self.names.clear(); self.name_of.clear()
        self.names[host] = (ip, time.monotonic())
        return ip

    async def from_ws(self, msg):
        if len(msg) < 4 or msg[0] != 1: return
        port, hl = struct.unpack_from('>H', msg, 1)[0], msg[3]
        host = msg[4:4 + hl].decode('ascii', 'replace')
        data = msg[4 + hl:]
        if not data or len(data) > MAX_DGRAM or port not in self.bridge.ports: return
        if not (self.pkts.take() and self.bytes.take(len(data))): return
        ip = await self.resolve(host)
        if not ip or (not self.bridge.local and not public(ip)): return
        if ip != host: self.name_of[ip] = host   # (its answers come back under the name it was sent to)
        self.sent_to[ip] = time.monotonic()
        if len(self.sent_to) > 256:
            old = time.monotonic() - 3600
            self.sent_to = {k: v for k, v in self.sent_to.items() if v > old}
        self.udp.sendto(data, (ip, port))

    def from_udp(self, data, addr):
        ip, port = addr[0], addr[1]
        if self.closed or ip not in self.sent_to or port not in self.bridge.ports: return
        h = self.name_of.get(ip, ip).encode()   # (the page compares addresses: a name's answers carry the name)
        ws_send(self.writer, bytes([1]) + struct.pack('>H', port) + bytes([len(h)]) + h + data)

    def close(self):
        self.closed = True
        if self.udp: self.udp.close()


def ws_send(writer, payload, opcode=2):
    n = len(payload)
    if writer.transport.get_write_buffer_size() > 1 << 20: return   # (a page that stopped reading: dropped, as UDP would)
    head = bytes([0x80 | opcode])
    if n < 126: head += bytes([n])
    elif n < 65536: head += bytes([126]) + struct.pack('>H', n)
    else: head += bytes([127]) + struct.pack('>Q', n)
    try:
        writer.write(head + payload)
    except (ConnectionError, RuntimeError):
        pass


async def ws_frames(reader):
    """The client's messages (masked frames, fragments joined); None at the close."""
    parts, first_op = [], 0
    while True:
        b0, b1 = await reader.readexactly(2)
        op, fin, n = b0 & 15, b0 & 0x80, b1 & 127
        if n == 126: n = struct.unpack('>H', await reader.readexactly(2))[0]
        elif n == 127: n = struct.unpack('>Q', await reader.readexactly(8))[0]
        if n > 65536: return
        mask = await reader.readexactly(4) if b1 & 0x80 else b'\0\0\0\0'
        data = bytearray(await reader.readexactly(n))
        for i in range(n): data[i] ^= mask[i & 3]
        if op == 8: return
        if op == 9: yield ('ping', bytes(data)); continue
        if op == 10: continue
        if op: first_op = op
        parts.append(bytes(data))
        if fin:
            msg = b''.join(parts)
            parts = []
            if first_op == 2: yield ('msg', msg)


class Bridge:
    def __init__(self, a):
        self.ports = set(a.ports)
        self.local = a.local
        self.static = a.static
        self.headers = a.headers    # path -> {name: value} (serve_web.py: the site's _headers), or None
        self.origins = set(a.origin or [])
        self.links = {}             # peer ip -> count
        self.total = 0

    async def handle(self, reader, writer):
        peer = (writer.get_extra_info('peername') or ('?', 0))[0]
        try:
            head = await asyncio.wait_for(reader.readuntil(b'\r\n\r\n'), 15)
        except (asyncio.TimeoutError, asyncio.IncompleteReadError, asyncio.LimitOverrunError, ConnectionError):
            writer.close()
            return
        lines = head.decode('latin-1').split('\r\n')
        try:
            method, target, _ = lines[0].split(' ', 2)
        except ValueError:
            writer.close()
            return
        h = {}
        for line in lines[1:]:
            if ':' in line:
                k, v = line.split(':', 1)
                h[k.strip().lower()] = v.strip()
        path = urllib.parse.urlsplit(target).path
        if h.get('upgrade', '').lower() == 'websocket' and (path == '/udp' or not self.static):
            await self.websocket(reader, writer, h, peer)
        elif self.static:
            await self.http(reader, writer, method, path, h)
        else:
            writer.write(b'HTTP/1.1 426 Upgrade Required\r\nContent-Length: 0\r\nConnection: close\r\n\r\n')
            writer.close()

    async def websocket(self, reader, writer, h, peer):
        origin = h.get('origin', '')
        if self.origins and origin not in self.origins:
            writer.write(b'HTTP/1.1 403 Forbidden\r\nContent-Length: 0\r\nConnection: close\r\n\r\n')
            writer.close()
            return
        if self.links.get(peer, 0) >= PER_IP or self.total >= TOTAL:
            writer.write(b'HTTP/1.1 429 Too Many Requests\r\nContent-Length: 0\r\nConnection: close\r\n\r\n')
            writer.close()
            return
        key = h.get('sec-websocket-key', '').encode()
        accept = base64.b64encode(hashlib.sha1(key + WS_GUID).digest()).decode()
        writer.write(('HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                      'Sec-WebSocket-Accept: %s\r\n\r\n' % accept).encode())
        link = Link(self, writer, peer)
        self.links[peer] = self.links.get(peer, 0) + 1
        self.total += 1
        try:
            await link.open()
            async for kind, data in ws_frames(reader):
                if kind == 'ping': ws_send(writer, data, 10)
                else: await link.from_ws(data)
        except (asyncio.IncompleteReadError, ConnectionError, OSError):
            pass
        finally:
            link.close()
            self.links[peer] -= 1
            if not self.links[peer]: del self.links[peer]
            self.total -= 1
            try:
                writer.write(b'\x88\x00')
                writer.close()
            except (ConnectionError, RuntimeError):
                pass

    # ------------------------------------------------------------ the local server (scripts/serve_web.py)
    async def http(self, reader, writer, method, path, h):
        def answer(code, body=b'', ctype='text/plain; charset=utf-8'):
            hs = {'Cache-Control': 'no-cache', 'Cross-Origin-Opener-Policy': 'same-origin',
                  'Cross-Origin-Embedder-Policy': 'require-corp', 'Cross-Origin-Resource-Policy': 'same-origin'}
            if self.headers: hs = self.headers(path)
            extra = ''.join('%s: %s\r\n' % kv for kv in hs.items())
            writer.write(('HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %d\r\n%sConnection: close\r\n\r\n'
                          % (code, ctype, len(body), extra)).encode() + (body if method != 'HEAD' else b''))
        try:
            if method == 'POST' and path == '/v1/reports':
                n = min(int(h.get('content-length', '0') or 0), 1 << 20)
                body = await reader.readexactly(n)
                try:
                    r = json.loads(body)
                    log('crash report (%s %s):\n%s' % (r.get('platform'), r.get('build_id'), r.get('crash', '')))
                except ValueError:
                    log('crash report: not JSON')
                answer('202 Accepted', b'{"ok":true}', 'application/json')
            elif method not in ('GET', 'HEAD'):
                answer('405 Method Not Allowed')
            else:
                path = urllib.parse.unquote(path)
                if path == '/play': path = '/play/'
                f = None
                for prefix, root in self.static:
                    if path.startswith(prefix):
                        rel = path[len(prefix):].lstrip('/') or 'index.html'
                        cand = os.path.realpath(os.path.join(root, rel))
                        if cand.startswith(os.path.realpath(root) + os.sep) and os.path.isfile(cand): f = cand
                        if os.path.isdir(cand) and os.path.isfile(os.path.join(cand, 'index.html')): f = os.path.join(cand, 'index.html')
                        if f: break
                if not f:
                    answer('404 Not Found', b'not found')
                else:
                    ctype = mimetypes.guess_type(f)[0] or 'application/octet-stream'
                    if f.endswith('.wasm'): ctype = 'application/wasm'
                    if f.endswith('.js'): ctype = 'text/javascript; charset=utf-8'
                    answer('200 OK', open(f, 'rb').read(), ctype)
            await writer.drain()
        except (ConnectionError, asyncio.IncompleteReadError, ValueError):
            pass
        writer.close()


async def serve(a):
    b = Bridge(a)
    server = await asyncio.start_server(b.handle, a.host, a.port, limit=1 << 16)
    where = 'http://%s:%d/' % ('localhost' if a.host in ('0.0.0.0', '127.0.0.1') else a.host, a.port)
    if a.static: log('serving %s (the bridge at /udp)' % (where + 'play/'))
    else: log('bridge on %s (ports %s%s)' % (where.replace('http', 'ws'), sorted(b.ports), ', local addresses allowed' if b.local else ''))
    async with server:
        await server.serve_forever()


def main(argv=None, static=None, headers=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--host', default='0.0.0.0', help='the address to listen on (default all)')
    ap.add_argument('--port', type=int, default=8790, help='the port to listen on (default 8790)')
    ap.add_argument('--ports', type=int, nargs='+', default=[27750], help='the UDP ports pages may send to (default 27750)')
    ap.add_argument('--local', action='store_true', help='allow private and loopback addresses (a local lobby server)')
    ap.add_argument('--origin', nargs='*', help='only pages from these origins (https://hotdvr.example.com)')
    a = ap.parse_args(argv)
    a.static = static or []
    a.headers = headers
    try:
        asyncio.run(serve(a))
    except KeyboardInterrupt:
        pass


if __name__ == '__main__':
    sys.exit(main())
