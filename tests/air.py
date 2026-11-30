# SPDX-License-Identifier: GPL-2.0-or-later
"""A radio link: a relay between two unix sockets with rate, delay, cuts and losses."""
import os
import queue
import socket
import threading
import time


class Air:
    def __init__(self, path, to, stream=False):
        self.to = to
        self.stream = stream  # RFCOMM: bytes; else a packet is a record
        self.rate = 0  # bytes per second each way
        self.delay = 0.0
        self.lose = 0  # records towards the watch to drop, as a packet is a record
        self.down = False
        self.refuse = 0  # so many attempts find the other side busy
        self.frozen = False  # connected, and nothing moves
        self.pairs = []
        self.s = socket.socket(socket.AF_UNIX)
        if os.path.exists(path):
            os.unlink(path)
        self.s.bind(path)
        self.s.listen(4)
        threading.Thread(target=self.accept, daemon=True).start()

    def accept(self):
        while True:
            c, _ = self.s.accept()
            u = socket.socket(socket.AF_UNIX)
            try:
                if self.down or self.refuse:
                    self.refuse = max(0, self.refuse - 1)
                    raise OSError
                u.connect(self.to)
            except OSError:
                c.close()
                continue
            for x in (c, u):
                x.setsockopt(socket.SOL_SOCKET, socket.SO_SNDBUF, 4096)
                x.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 4096)
            self.pairs.append((c, u))
            for a, b, up in ((c, u, True), (u, c, False)):
                q = queue.Queue(64)
                threading.Thread(target=self.pump_in, args=(a, b, q, up), daemon=True).start()
                threading.Thread(target=self.pump_out, args=(a, b, q), daemon=True).start()

    def pump_in(self, a, b, q, up):
        buf = b""
        try:
            while d := a.recv(1024):
                if self.rate:
                    time.sleep(len(d) / self.rate)
                if self.stream:
                    q.put((time.monotonic() + self.delay, d))
                    continue
                buf += d
                while len(buf) >= 4 and len(buf) >= (n := 4 + (int.from_bytes(buf[:2], "big") & 0x7FFF)):
                    d, buf = buf[:n], buf[n:]
                    if self.lose and up:
                        self.lose -= 1
                    else:
                        q.put((time.monotonic() + self.delay, d))
        except OSError:
            pass
        q.put((0, b""))

    def pump_out(self, a, b, q):
        try:
            while True:
                at, d = q.get()
                if not d:
                    break
                while self.frozen:
                    time.sleep(0.02)
                time.sleep(max(0, at - time.monotonic()))
                b.sendall(d)
        except OSError:
            pass
        self.close(a, b)

    @staticmethod
    def close(*socks):
        for s in socks:
            try:
                s.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass

    def cut(self):
        for p in self.pairs:
            self.close(*p)
        self.pairs = []
