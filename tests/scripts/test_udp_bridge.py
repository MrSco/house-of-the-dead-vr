"""The browser build's UDP bridge (tools/web/udp_bridge.py, docs/web.md): a WebSocket client sends framed datagrams
through it to a UDP echo on this machine and gets them back.

  python -m unittest discover -s tests/scripts -p test_udp_bridge.py -v
"""
import asyncio
import base64
import os
import socket
import struct
import sys
import threading
import unittest
import argparse

sys.path.insert(0, os.path.join(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))), 'tools', 'web'))
import udp_bridge  # noqa: E402


def frame(port, host, data):
    h = host.encode()
    return bytes([1]) + struct.pack('>H', port) + bytes([len(h)]) + h + data


def unframe(msg):
    port, hl = struct.unpack_from('>H', msg, 1)[0], msg[3]
    return port, msg[4:4 + hl].decode(), msg[4 + hl:]


class Client:
    """A minimal WebSocket client: the handshake, masked binary frames out, frames in."""
    def __init__(self, port):
        self.s = socket.create_connection(('127.0.0.1', port), timeout=3)
        key = base64.b64encode(os.urandom(16)).decode()
        self.s.sendall(('GET /udp HTTP/1.1\r\nHost: localhost\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n'
                        'Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n' % key).encode())
        head = b''
        while b'\r\n\r\n' not in head: head += self.s.recv(1)
        assert head.startswith(b'HTTP/1.1 101'), head

    def send(self, payload):
        mask = os.urandom(4)
        n = len(payload)
        hdr = bytes([0x82]) + (bytes([0x80 | n]) if n < 126 else bytes([0x80 | 126]) + struct.pack('>H', n))
        self.s.sendall(hdr + mask + bytes(b ^ mask[i & 3] for i, b in enumerate(payload)))

    def recv(self, timeout=1.0):
        self.s.settimeout(timeout)
        try:
            b0, b1 = self._exact(2)
        except socket.timeout:
            return None
        n = b1 & 127
        if n == 126: n = struct.unpack('>H', self._exact(2))[0]
        return self._exact(n)

    def _exact(self, n):
        out = b''
        while len(out) < n:
            got = self.s.recv(n - len(out))
            if not got: raise ConnectionError
            out += got
        return out

    def close(self):
        self.s.close()


class BridgeTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        # a UDP echo on this machine
        cls.echo = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        cls.echo.bind(('127.0.0.1', 0))
        cls.echo_port = cls.echo.getsockname()[1]
        cls.stop = False

        def echo():
            cls.echo.settimeout(0.2)
            while not cls.stop:
                try:
                    d, a = cls.echo.recvfrom(2048)
                    cls.echo.sendto(d, a)
                except socket.timeout:
                    pass
        threading.Thread(target=echo, daemon=True).start()
        cls.loop = asyncio.new_event_loop()
        cls.bridges = {}
        threading.Thread(target=cls.loop.run_forever, daemon=True).start()

    @classmethod
    def tearDownClass(cls):
        cls.stop = True
        cls.loop.call_soon_threadsafe(cls.loop.stop)

    def bridge(self, local):
        if local in self.bridges: return self.bridges[local]
        a = argparse.Namespace(ports=[self.echo_port], local=local, static=[], headers=None, origin=None)
        b = udp_bridge.Bridge(a)

        async def start():
            return await asyncio.start_server(b.handle, '127.0.0.1', 0)
        server = asyncio.run_coroutine_threadsafe(start(), self.loop).result(5)
        self.bridges[local] = server.sockets[0].getsockname()[1]
        return self.bridges[local]

    def test_round_trip_by_address(self):
        c = Client(self.bridge(local=True))
        c.send(frame(self.echo_port, '127.0.0.1', b'hello'))
        self.assertEqual(unframe(c.recv()), (self.echo_port, '127.0.0.1', b'hello'))
        c.close()

    def test_answers_come_back_under_the_name_sent_to(self):
        # (the page's code compares the answer's address with the name's own: it must come back as that name)
        c = Client(self.bridge(local=True))
        c.send(frame(self.echo_port, 'localhost', b'by name'))
        self.assertEqual(unframe(c.recv()), (self.echo_port, 'localhost', b'by name'))
        c.close()

    def test_other_ports_are_refused(self):
        c = Client(self.bridge(local=True))
        c.send(frame(self.echo_port + 1 if self.echo_port < 65535 else 1, '127.0.0.1', b'no'))
        self.assertIsNone(c.recv(0.5))
        c.close()

    def test_local_addresses_need_local(self):
        c = Client(self.bridge(local=False))
        c.send(frame(self.echo_port, '127.0.0.1', b'no'))
        self.assertIsNone(c.recv(0.5))
        c.close()

    def test_bad_frames_are_ignored(self):
        c = Client(self.bridge(local=True))
        c.send(b'\x02\x00')                                            # another framing version, too short
        c.send(frame(self.echo_port, '127.0.0.1', b'x' * 1401))         # over the largest datagram
        c.send(frame(self.echo_port, '127.0.0.1', b'still fine'))
        self.assertEqual(unframe(c.recv())[2], b'still fine')
        c.close()

    def test_public(self):
        self.assertTrue(udp_bridge.public('8.8.8.8'))
        for ip in ('127.0.0.1', '10.0.0.1', '192.168.1.5', '169.254.0.1', '224.0.0.1', '255.255.255.255', '0.0.0.0'):
            self.assertFalse(udp_bridge.public(ip), ip)


if __name__ == '__main__':
    unittest.main()
