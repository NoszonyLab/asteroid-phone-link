#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The internet of the tests: HTTP, TCP and UDP echo, DNS."""
import http.server
import os
import socket
import socketserver
import struct
import sys
import threading
import time

HOSTS = {b"www.test": "203.0.113.10", b"lan.test": "10.99.0.2"}
from servers_blob import BLOB  # noqa: E402


class Http(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def do_GET(self):
        path = self.path.strip("/")
        if path.startswith("slow"):
            time.sleep(float(path[4:]))
            body = b"late"
        elif path == "who":
            body = self.client_address[0].encode()
        else:
            body = BLOB[: int(path or 0)]
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def do_POST(self):
        left = int(self.headers["Content-Length"])
        bad = got = 0
        while left:
            b = self.rfile.read(min(left, 65536))
            if not b:
                break
            bad |= b != BLOB[got : got + len(b)]
            got += len(b)
            left -= len(b)
        body = b"%d %s" % (got, b"bad" if bad else b"good")
        self.send_response(200)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *a):
        pass


class Threads(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    request_queue_size = 128


def each(kind, port, handle, addr="0.0.0.0"):
    s = socket.socket(socket.AF_INET, kind)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    s.bind((addr, port))
    if kind == socket.SOCK_STREAM:
        s.listen(64)

        def loop():
            while True:
                c, _ = s.accept()
                threading.Thread(target=handle, args=(c,), daemon=True).start()
    else:

        def loop():
            while True:
                data, who = s.recvfrom(65536)
                handle(s, data, who)

    threading.Thread(target=loop, daemon=True).start()


def echo(c):
    # reads to the end before it answers: both halves are used separately
    data = b""
    while b := c.recv(65536):
        data += b
    c.sendall(data[::-1])
    c.close()


def banner(c):
    c.sendall(b"hello first\n")
    c.close()


def rude(c):
    c.recv(10)
    c.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack("ii", 1, 0))
    c.close()


def silent(c):
    c.recv(10)
    time.sleep(3600)


def dns(s, q, who):
    name, at = [], 12
    while q[at]:
        name.append(q[at + 1 : at + 1 + q[at]])
        at += 1 + q[at]
    end = at + 5
    kind = struct.unpack(">H", q[at + 1 : at + 3])[0]
    addr = HOSTS.get(b".".join(name).lower())
    print("dns", b".".join(name).decode(), kind, flush=True)
    if addr and kind == 1:
        head = q[:2] + b"\x81\x80\0\1\0\1\0\0\0\0"
        s.sendto(head + q[12:end] + b"\xc0\x0c\0\1\0\1\0\0\0\x3c\0\4" + socket.inet_aton(addr), who)
    else:
        s.sendto(q[:2] + (b"\x81\x83" if not addr else b"\x81\x80") + b"\0\1\0\0\0\0\0\0" + q[12:end], who)


each(socket.SOCK_STREAM, 7, echo)
each(socket.SOCK_STREAM, 13, banner)
each(socket.SOCK_STREAM, 14, rude)
each(socket.SOCK_STREAM, 15, silent)
each(socket.SOCK_DGRAM, 7, lambda s, d, w: s.sendto(d[::-1], w), "203.0.113.10")
each(socket.SOCK_DGRAM, 53, dns)
threading.Thread(target=Threads(("0.0.0.0", 80), Http).serve_forever, daemon=True).start()
print("ready", flush=True)
sys.stdin.read()
