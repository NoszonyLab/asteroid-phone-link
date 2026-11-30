#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The daemon with its interface in a network namespace, AsteroidOSSync's proxy as
the phone in a second one, servers in a third. Needs root, /dev/net/tun and a JDK
in the path.

run.py DAEMON CTL ASTEROIDOSSYNC [--soak SECONDS] [test...]"""
import os
import random
import re
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import threading
import time

from servers_blob import BLOB
from air import Air

HERE = os.path.dirname(os.path.abspath(__file__))
TMP = tempfile.mkdtemp(prefix="phone-link-")
os.chmod(TMP, 0o755)
WEB = "203.0.113.10"


def sh(cmd, check=True):
    r = subprocess.run(cmd, shell=True, capture_output=True, text=True)
    if check and r.returncode:
        raise AssertionError(f"{cmd}: {r.stdout}{r.stderr}")
    return r.stdout + r.stderr


def ns(name, cmd, uid=None, **kw):
    su = ["setpriv", "--reuid", str(uid), "--regid", str(uid), "--clear-groups"] if uid else []
    return subprocess.run(["nsenter", "--net=/run/netns/" + name, *su, "sh", "-c", cmd], capture_output=True, text=True, **kw)


SERVFAIL = """
import socket
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.bind(("127.0.0.1",53)); print("ready",flush=True)
while True:
    q,a=s.recvfrom(2000); s.sendto(q[:2]+bytes([0x80|q[2]&1,2])+bytes(8),a)
"""


def until(what, seconds=10, why=""):
    end = time.monotonic() + seconds
    while time.monotonic() < end:
        if v := what():
            return v
        time.sleep(0.05)
    raise AssertionError("timeout: " + (why or str(what)))


class Proc:
    def __init__(self, netns, cmd, **env):
        self.lines = []
        self.p = subprocess.Popen(
            ["nsenter", "--net=/run/netns/" + netns, *cmd], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT, text=True, env={**os.environ, **env})
        threading.Thread(target=self.read, daemon=True).start()

    def read(self):
        for l in self.p.stdout:
            self.lines.append(l.rstrip())

    def has(self, text):
        return any(text in l for l in self.lines)

    def wait(self, text, seconds=15):
        until(lambda: self.has(text), seconds, f"{text!r} in {self.lines[-8:]}")

    def say(self, text):
        self.p.stdin.write(text + "\n")
        self.p.stdin.flush()

    def stop(self, sig=signal.SIGTERM):
        if self.p.poll() is None:
            self.p.send_signal(sig)
        return self.p.wait(15)


class World:
    daemon = phone = None
    opts = []
    fast = False

    def __init__(self, daemon, ctl, sync):
        self.bin, self.ctlbin = daemon, ctl
        sh(f"javac -d {TMP}/classes {HERE}/FakePhone.java -sourcepath {sync}/app/src/main/java")
        self.fake = ["java", "-cp", TMP + "/classes", "FakePhone"]
        self.sock, self.air_sock = TMP + "/watch", TMP + "/air"
        self.state, self.wake = TMP + "/state", TMP + "/wake"
        for n in ("watch", "phone", "net"):
            sh(f"ip netns add {n}; nsenter --net=/run/netns/{n} ip link set lo up")
        sh("nsenter --net=/run/netns/phone ip link add eth0 type veth peer name eth0 netns net")
        sh("nsenter --net=/run/netns/phone ip addr add 192.0.2.1/24 dev eth0; nsenter --net=/run/netns/phone ip link set eth0 up; nsenter --net=/run/netns/phone ip route add default via 192.0.2.2")
        sh("nsenter --net=/run/netns/net ip addr add 192.0.2.2/24 dev eth0; nsenter --net=/run/netns/net ip link set eth0 up")
        sh(f"nsenter --net=/run/netns/net ip addr add {WEB}/32 dev lo; nsenter --net=/run/netns/net ip addr add 10.99.0.2/32 dev lo")
        # the watch's Wi-Fi, down until a test needs it
        sh("nsenter --net=/run/netns/watch ip link add wlan0 type veth peer name wlan0 netns net")
        sh("nsenter --net=/run/netns/watch ip addr add 192.0.3.1/24 dev wlan0; nsenter --net=/run/netns/net ip addr add 192.0.3.2/24 dev wlan0; nsenter --net=/run/netns/net ip link set wlan0 up")
        sh("nsenter --net=/run/netns/watch sysctl -q -w net.ipv4.conf.all.rp_filter=2 net.ipv4.conf.default.rp_filter=2", check=False)
        shutil.copyfile(HERE + "/../watch/data/resolv.conf", "/etc/resolv.conf")
        with open(TMP + "/bus.conf", "w") as f:
            f.write(f"""<busconfig><type>system</type><listen>unix:path={TMP}/bus</listen><auth>EXTERNAL</auth>
<policy context="default"><allow user="*"/><deny own="*"/><deny send_type="method_call"/><allow send_type="signal"/>
<allow send_requested_reply="true" send_type="method_return"/><allow send_requested_reply="true" send_type="error"/>
<allow receive_type="method_call"/><allow receive_type="method_return"/><allow receive_type="error"/><allow receive_type="signal"/>
<allow send_destination="org.freedesktop.DBus"/><allow own="com.nokia.mce"/><allow send_destination="com.nokia.mce"/></policy>
<include>{os.path.abspath(HERE)}/../watch/data/org.asteroidos.PhoneLink.conf</include></busconfig>""")
        self.bus_env = {"DBUS_SYSTEM_BUS_ADDRESS": f"unix:path={TMP}/bus"}
        self.bus = Proc("watch", ["dbus-daemon", "--config-file", TMP + "/bus.conf", "--nofork", "--nopidfile"])
        until(lambda: os.path.exists(TMP + "/bus"))
        self.servers = Proc("net", ["python3", HERE + "/servers.py"])
        self.servers.wait("ready")
        # connman's proxy without a network
        self.proxy = Proc("watch", ["python3", "-c", SERVFAIL])
        self.proxy.wait("ready")
        self.air = Air(self.air_sock, self.sock)
        self.fast_sock, self.fast_air_sock = TMP + "/fast", TMP + "/fast-air"
        self.fast_air = Air(self.fast_air_sock, self.fast_sock, stream=True)

    def start(self, wait=True):
        self.daemon = Proc("watch", [self.bin, "-U", self.sock, "-s", self.state, "-w", self.wake, "-F", self.fast_air_sock, *self.opts], **self.bus_env)
        if wait:
            until(lambda: self.status("State"), 10, "daemon")

    def fresh(self, connect=True, fast=None, opts=()):
        self.stop()
        self.fast, self.opts = fast is not None, list(opts)
        self.fast_air.rate, self.fast_air.delay, self.fast_air.down = fast or 0, 0.02, False
        self.fast_air.refuse, self.fast_air.frozen, self.fast_air.to = 0, False, self.fast_sock
        shutil.rmtree(self.state, ignore_errors=True)
        open(self.wake, "w").close()
        self.air.rate, self.air.delay, self.air.lose, self.air.down = 0, 0, 0, False
        self.start()
        if connect:
            self.connect()

    def connect(self, *args):
        self.phone = Proc("phone", [*self.fake, "--socket", self.air_sock, "--dns", WEB, *args,
                                    *(["--fast", self.fast_sock] if self.fast else [])])
        self.phone.wait("online")
        until(lambda: self.status("State") in ("idle", "active"))

    def stop(self):
        for p in (self.phone, self.daemon):
            if p:
                r = p.stop()
                if p is self.daemon:
                    assert r == 0, (r, p.lines[-40:])
        self.phone = self.daemon = None
        self.air.cut()
        self.fast_air.cut()

    def ctl(self, args, ok=True, uid=None):
        r = ns("watch", f"DBUS_SYSTEM_BUS_ADDRESS=unix:path={TMP}/bus {self.ctlbin} {args}", uid)
        if ok is not None:
            assert (r.returncode == 0) == ok, r
        return r.stdout + r.stderr

    def status(self, key=None):
        s = dict(l.split(": ", 1) for l in self.ctl("status", ok=None).splitlines() if ": " in l)
        return s.get(key) if key else s

    def curl(self, url, *a, uid=1000, seconds=60):
        return ns("watch", f"curl -sS -4 --noproxy '*' -m {seconds} {' '.join(a)} {url}", uid)

    def get(self, n, host="www.test"):
        r = subprocess.run(["nsenter", "--net=/run/netns/watch", "setpriv", "--reuid", "1000", "--regid", "1000",
                            "--clear-groups", "curl", "-sS", "-4", "-m", "100", f"http://{host}/{n}"], capture_output=True)
        assert r.stdout == BLOB[:n], (len(r.stdout), r.stderr)

    def py(self, code, uid=1000, seconds=60):
        r = ns("watch", f"python3 -c '{code}'", uid, timeout=seconds)
        return r.stdout.strip() + r.stderr.strip()[-200:]


def fails(w, what, name):
    r = w.py(f"""
import socket,time
t=time.time()
s=socket.socket(); s.settimeout(30)
try:
    s.connect({what}); print("connected")
except OSError as e:
    import errno; print(errno.errorcode.get(e.errno,e), round(time.time()-t))
""".replace("'", '"'))
    assert r.startswith(name), r
    return int(r.split()[1])


# Tests

def test_no_phone(w):
    w.fresh(connect=False)
    assert w.status("State") == "disconnected" and w.status("Psm") == "0xd7"
    # at once, without waiting for anybody
    t0 = time.monotonic()
    r = w.curl("http://1.1.1.1/", seconds=5)
    assert r.returncode == 7 and time.monotonic() - t0 < 1, r
    assert "gaierror" in w.py('import socket; socket.gethostbyname("www.test")')
    assert time.monotonic() - t0 < 2
    w.connect()
    w.get(1000)
    # the routes go some time after the phone has
    w.phone.stop()
    until(lambda: "32800:" not in sh("nsenter --net=/run/netns/watch ip rule"), 25)


def test_http(w):
    w.fresh()
    for n in (0, 1, 1000, 100_000, 1_000_000):
        w.get(n)
    w.get(5000, WEB)
    open(TMP + "/up", "wb").write(BLOB[:700_000])
    r = w.curl("http://www.test/", "--data-binary", f"@{TMP}/up", "-H", "'Expect:'")
    assert r.stdout == "700000 good", r
    assert int(w.status("RxBytes")) > 1_100_000 and int(w.status("TxBytes")) > 700_000


def test_dns(w):
    w.fresh()
    r = w.py('import socket; print(socket.gethostbyname("www.test"))')
    assert r == WEB, r
    r = w.py('import socket; socket.gethostbyname("nowhere.test")')
    assert "gaierror" in r, r
    n = len([l for l in w.servers.lines if l.startswith("dns") and l.endswith(" 28")])
    r = w.py('import socket; print(socket.getaddrinfo("www.test",80,0,socket.SOCK_STREAM))')
    assert WEB in r and "AF_INET6" not in r, r
    assert n == len([l for l in w.servers.lines if l.startswith("dns") and l.endswith(" 28")]), "AAAA went out"


def test_only_the_user(w):
    w.fresh()
    r = w.curl(f"http://{WEB}/10", uid=0, seconds=10)
    assert r.returncode == 7, r
    r = w.py('import socket; socket.gethostbyname("www.test")', uid=0)
    assert "gaierror" in r, r
    assert w.curl(f"http://{WEB}/10", uid=1001).returncode == 7


def test_wifi_wins(w):
    w.fresh()
    assert w.curl(f"http://{WEB}/who").stdout == "192.0.2.1"
    sh("nsenter --net=/run/netns/watch ip link set wlan0 up; nsenter --net=/run/netns/watch ip route add default via 192.0.3.2")
    try:
        before = w.status("TxBytes")
        assert w.curl(f"http://{WEB}/who").stdout == "192.0.3.1"
        assert w.status("TxBytes") == before
    finally:
        sh("nsenter --net=/run/netns/watch ip route del default; nsenter --net=/run/netns/watch ip link set wlan0 down")
    assert w.curl(f"http://{WEB}/who").stdout == "192.0.2.1"


def test_errors(w):
    w.fresh()
    fails(w, (WEB, 81), "ECONNREFUSED")
    fails(w, ("10.99.0.2", 80), "EHOSTUNREACH")   # the phone's LAN
    fails(w, ("192.0.2.1", 80), "EHOSTUNREACH")   # the phone itself
    fails(w, ("127.0.0.1", 81), "ECONNREFUSED")   # not routed at all
    fails(w, ("224.0.0.1", 80), "ENETUNREACH")
    r = w.py(f'import socket; s=socket.create_connection(("{WEB}",14)); s.send(b"x"); print(s.recv(9))')
    assert "ConnectionResetError" in r, r
    w.phone.stop()
    w.connect("--lan")
    assert w.curl("http://10.99.0.2/who").stdout == "192.0.2.1"
    w.phone.say("offline")
    fails(w, (WEB, 80), "EHOSTUNREACH")
    until(lambda: w.status("Online") == "no")
    w.phone.say("online")
    w.get(10)
    until(lambda: w.status("Online") == "yes")


def test_halves(w):
    w.fresh()
    r = w.py(f"""
import socket
s=socket.create_connection(("{WEB}",7))
s.sendall(b"abc"*50000); s.shutdown(socket.SHUT_WR)
d=b""
while True:
    b=s.recv(65536)
    if not b: break
    d+=b
print(d==b"cba"*50000)
s=socket.create_connection(("{WEB}",13))
print(s.recv(100), s.recv(100))
""")
    assert r == "True\nb'hello first\\n' b''".replace("'", "'"), r


def test_udp(w):
    w.fresh()
    r = w.py(f"""
import socket
s=socket.socket(socket.AF_INET,socket.SOCK_DGRAM); s.settimeout(5)
for n in (1,100,1400,1472):
    s.sendto(bytes(range(256))*6 if n==1536 else (b"xy"*800)[:n],("{WEB}",7))
    d,a=s.recvfrom(4000); print(len(d),a[0],a[1])
s.connect(("{WEB}",9)); s.send(b"x")
try: s.recv(10)
except OSError as e: print(type(e).__name__)
""")
    assert r == f"1 {WEB} 7\n100 {WEB} 7\n1400 {WEB} 7\n1472 {WEB} 7\nConnectionRefusedError", r


def test_many(w):
    w.fresh()
    w.air.rate = 400_000
    out = []
    ts = [threading.Thread(target=lambda i=i: out.append((i, w.get(20_000 + i, WEB)))) for i in range(60)]
    [t.start() for t in ts]
    [t.join() for t in ts]
    assert len(out) == 60, len(out)


def test_slow_reader(w):
    """One that does not read keeps nobody else waiting and no memory beyond its window."""
    w.fresh()
    p = subprocess.Popen(["nsenter", "--net=/run/netns/watch", "setpriv", "--reuid", "1000", "--clear-groups", "python3", "-c",
                          f"import socket,time\ns=socket.create_connection(('{WEB}',80)); s.send(b'GET /1048576 HTTP/1.0\\r\\n\\r\\n'); time.sleep(8)\n"
                          "n=0\nwhile True:\n b=s.recv(65536)\n if not b: break\n n+=len(b)\nprint(n>1048576)"],
                         stdout=subprocess.PIPE, text=True)
    time.sleep(1.5)
    rx = int(w.status("RxBytes"))
    assert rx < 200_000, rx
    w.get(200_000, WEB)
    assert p.communicate()[0].strip() == "True"


def test_latency_under_load(w):
    w.fresh()
    w.air.rate, w.air.delay = 40_000, 0.03
    t = threading.Thread(target=w.get, args=(400_000, WEB))
    t.start()
    time.sleep(2)
    r = w.ctl("ping 5 100")
    t.join()
    worst = float(r.split("/")[-1].split()[0])
    print(f"   ping while 40 kB/s are full: {r.strip()}")
    assert worst < 1500, r


def test_cut(w):
    w.fresh()
    w.phone.stop()
    w.connect("--reconnect")
    w.air.rate = 50_000
    t0 = time.monotonic()
    threading.Timer(2, w.air.cut).start()
    r = w.curl(f"http://{WEB}/1000000", "-o /dev/null")
    assert r.returncode in (18, 56) and time.monotonic() - t0 < 4, (r, time.monotonic() - t0)
    w.air.rate = 0
    until(lambda: w.status("State") == "idle")
    w.get(100_000)
    # a connection that begins while the link is gone waits for it
    w.air.down = True
    w.air.cut()
    until(lambda: w.status("State") == "disconnected")
    threading.Timer(1.5, lambda: setattr(w.air, "down", False)).start()
    t0 = time.monotonic()
    w.get(1000)
    assert 1 < time.monotonic() - t0 < 5
    # and fails soon if it does not come back
    w.air.down = True
    w.air.cut()
    until(lambda: w.status("State") == "disconnected")
    s = fails(w, (WEB, 80), "EHOSTUNREACH")
    assert 2 <= s <= 6, s
    r = w.py('import socket,time; t=time.time()\ntry: socket.gethostbyname("www.test")\nexcept OSError: print(round(time.time()-t))')
    assert 2 <= int(r) <= 6, r


def test_lost_record(w):
    """The kernel of the watch drops what does not fit a socket: noticed, not delivered wrong."""
    w.fresh()
    w.phone.stop()
    w.connect("--reconnect")
    w.air.rate = 200_000
    threading.Timer(1, lambda: setattr(w.air, "lose", 1)).start()
    r = w.curl(f"http://{WEB}/1000000", "-o /dev/null")
    assert r.returncode in (18, 56), r
    assert w.daemon.has("record lost"), w.daemon.lines
    w.air.rate = 0
    until(lambda: w.status("State") == "idle")
    w.get(50_000)


def test_strangers(w):
    """Connections that are not the phone's protocol. Who may connect at all is the kernel's business."""
    w.fresh()
    sessions = w.status("Sessions")
    w.air.rate = 100_000
    t = threading.Thread(target=w.get, args=(400_000, WEB))
    t.start()

    def stranger(data):
        s = socket.socket(socket.AF_UNIX)
        s.settimeout(15)
        s.connect(w.sock)
        s.sendall(data)
        got = b""
        try:
            while b := s.recv(1000):
                got += b
        except (ConnectionResetError, TimeoutError):
            pass
        s.close()
        return got

    hello = 4 + 5 + 8
    assert len(stranger(b"GET / HTTP/1.0\r\n\r\n")) <= hello
    assert len(stranger(b"\0\x05\0\0\x0d\0\0\0\0")) <= hello
    # one that says nothing is dropped after a while
    t0 = time.monotonic()
    assert len(stranger(b"")) == hello and 8 < time.monotonic() - t0 < 13
    t.join()
    assert w.status("Sessions") == sessions and w.status("State") in ("idle", "active")
    assert int(w.status("Refused")) >= 3
    # after a series of them nobody is listened to for a while, the phone stays
    for i in range(6):
        try:
            stranger(b"\xff" * 50)
        except OSError:
            pass
    try:
        socket.socket(socket.AF_UNIX).connect(w.sock)
        raise AssertionError("still listening")
    except OSError:
        pass
    assert w.status("Psm") == "0x00"
    w.get(1000)


def test_replace(w):
    """The phone comes back before its old connection has timed out."""
    w.fresh()
    first = w.phone
    w.connect()
    first.wait("ended")
    w.get(1000)
    first.stop()


def test_speed(w):
    w.fresh()
    w.air.rate, w.air.delay = 60_000, 0.02
    for d in ("down", "up"):
        r = w.ctl(f"speed {d} 200")
        print("   " + r.strip())
        assert 25 < float(re.search(r"([\d.]+) kB/s", r).group(1)) < 80, r
    r = w.ctl("ping 5 50")
    print("   " + r.strip())
    assert 40 < float(r.split("/")[1]) < 150, r
    w.phone.say("speed to 100000")
    w.phone.wait("speed to 100000")
    w.phone.say("speed from 100000")
    w.phone.wait("speed from 100000")
    w.phone.say("ping")
    w.phone.wait("ping ")
    # cut in the middle
    threading.Timer(0.5, w.air.cut).start()
    w.ctl("speed down 2000", ok=False)


def test_quota(w):
    w.fresh()
    w.phone.stop()
    w.connect("--limit", "50000")
    assert w.status("Metered") == "yes"
    r = w.curl(f"http://{WEB}/200000", "-o /dev/null")
    assert r.returncode in (18, 56), r
    fails(w, (WEB, 80), "EHOSTUNREACH")
    assert "gaierror" in w.py('import socket; socket.gethostbyname("www.test")')


def test_modes(w):
    w.fresh()
    w.ctl("mode request")
    assert w.curl(f"http://{WEB}/10", seconds=5).returncode == 7
    dbus = f"dbus-send --system --print-reply --dest=org.asteroidos.PhoneLink /org/asteroidos/PhoneLink "
    env = f"DBUS_SYSTEM_BUS_ADDRESS=unix:path={TMP}/bus "
    # the holder is gone with its connection
    ns("watch", env + dbus + "org.asteroidos.PhoneLink1.Acquire", 1000)
    assert w.curl(f"http://{WEB}/10", seconds=5).returncode == 7
    hold = Proc("watch", ["setpriv", "--reuid", "1000", "--clear-groups", "python3", "-c", HOLD], **w.bus_env)
    hold.wait("held")
    w.get(1000)
    hold.stop(signal.SIGKILL)
    until(lambda: w.curl(f"http://{WEB}/10", seconds=5).returncode == 7)
    # what the user may not do
    for m in ("Admin.Ping uint32:1 uint32:1", "Admin.SpeedTest string:down uint32:1 string:any"):
        r = ns("watch", env + dbus + "org.asteroidos.PhoneLink1." + m, 1000)
        assert "AccessDenied" in r.stderr, r
    r = ns("watch", env + dbus + "org.freedesktop.DBus.Properties.Set string:org.asteroidos.PhoneLink1 string:Mode variant:string:off", 1000)
    assert "AccessDenied" in r.stderr and w.status("Mode") == "request", r
    # what it may: the settings
    for m, key, to in (("SetMode", "Mode", "auto"), ("SetFast", "FastMode", "off"), ("SetFast", "FastMode", "auto"),
                       ("SetMode", "Mode", "request")):
        r = ns("watch", env + dbus + f"org.asteroidos.PhoneLink1.Admin.{m} string:{to}", 1000)
        assert r.returncode == 0 and w.status(key) == to, r
        r = ns("watch", env + dbus + f"org.asteroidos.PhoneLink1.Admin.{m} string:wrong", 1000)
        assert "InvalidArgs" in r.stderr and w.status(key) == to, r
        # anybody else not
        r = ns("watch", env + dbus + f"org.asteroidos.PhoneLink1.Admin.{m} string:{to}", 1001)
        assert "AccessDenied" in r.stderr, r
    r = ns("watch", env + dbus + "org.freedesktop.DBus.Properties.Get string:org.asteroidos.PhoneLink1 string:State", 1000)
    assert "idle" in r.stdout, r
    r = ns("watch", env + dbus + "org.asteroidos.PhoneLink1.Acquire", 1001)
    assert "AccessDenied" in r.stderr, r
    w.ctl("mode off")
    w.phone.wait("ended")
    assert w.status("State") == "off"
    w.daemon.stop()
    w.start()
    assert w.status("Mode") == "off"
    w.ctl("mode auto")
    w.connect()
    w.get(1000)


def test_saved(w):
    """The settings survive a restart, and a write that was interrupted; both are announced."""
    w.fresh(fast=400_000)
    mon = Proc("watch", ["dbus-monitor", "--address", f"unix:path={TMP}/bus", "type='signal',interface='org.freedesktop.DBus.Properties'"])
    mon.wait("NameAcquired")
    w.ctl("fast off")
    mon.wait("FastMode")
    mon.wait("switched off")
    w.ctl("mode request")
    mon.stop()
    w.daemon.stop()
    w.start()
    assert w.status("Mode") == "request" and w.status("FastMode") == "off", w.status()
    # it died before the new file took the place of the old one
    w.daemon.stop()
    for f in ("mode", "fast"):
        open(f"{w.state}/{f}.new", "w").write("au")
    w.start()
    assert w.status("Mode") == "request" and w.status("FastMode") == "off", w.status()
    # nothing can be written: told, and still obeyed until the restart
    for f in ("mode", "fast"):
        os.unlink(f"{w.state}/{f}.new")
        os.mkdir(f"{w.state}/{f}.new")
    w.ctl("mode off")
    w.ctl("fast auto")
    assert w.status("Mode") == "off" and w.status("FastMode") == "auto" and w.daemon.has("/mode: "), w.daemon.lines
    w.daemon.stop()
    w.start()
    assert w.status("Mode") == "request" and w.status("FastMode") == "off", w.status()
    for f in ("mode", "fast"):
        os.rmdir(f"{w.state}/{f}.new")
    # killed in the middle of many
    for i in range(10):
        p = Proc("watch", ["sh", "-c", f"while :; do {w.ctlbin} mode off; {w.ctlbin} fast off; {w.ctlbin} mode request; done"], **w.bus_env)
        time.sleep(0.2 + i * 0.013)
        w.daemon.stop(signal.SIGKILL)
        p.stop(signal.SIGKILL)
        w.start()
        assert w.status("Mode") in ("off", "request") and w.status("FastMode") == "off", w.status()
    w.ctl("fast auto")
    w.ctl("mode auto")
    until(lambda: w.status("Psm") == "0xd7")


# a D-Bus client without libraries: says hello, calls Acquire, stays
HOLD = r'''
import os,socket,struct,time
s=socket.socket(socket.AF_UNIX); s.connect(os.environ["DBUS_SYSTEM_BUS_ADDRESS"].split("path=")[1])
s.sendall(b"\0AUTH EXTERNAL "+str(os.getuid()).encode().hex().encode()+b"\r\n"); s.recv(100); s.sendall(b"BEGIN\r\n")
def call(n,dest,path,iface,member):
    f=b""
    for code,sig,v in ((1,b"o",path),(2,b"s",iface),(3,b"s",member),(6,b"s",dest)):
        f+=b"\0"*(-len(f)%8)+bytes([code,1])+sig+b"\0"+struct.pack("<I",len(v))+v+b"\0"
    m=b"l\1\0\1"+struct.pack("<III",0,n,len(f))+f
    s.sendall(m+b"\0"*(-len(m)%8))
call(1,b"org.freedesktop.DBus",b"/org/freedesktop/DBus",b"org.freedesktop.DBus",b"Hello"); time.sleep(.3)
call(2,b"org.asteroidos.PhoneLink",b"/org/asteroidos/PhoneLink",b"org.asteroidos.PhoneLink1",b"Acquire"); time.sleep(.5)
print("held",flush=True); time.sleep(100)
'''


def test_idle(w):
    """Nothing runs and no wake lock is taken while nobody uses the link."""
    w.fresh()
    w.get(1000)
    time.sleep(9)
    size = os.path.getsize(w.wake)
    assert size > 0
    pid = sh("pgrep -f 'phone-linkd.* -U'").split()[0]
    # attaching interrupts the wait once
    r = ns("watch", f"timeout -s INT 12 strace -f -p {pid} 2>&1 | grep -v -E 'attached|detached|^$'", 0)
    calls = r.stdout.strip().splitlines()
    print(f"   system calls in 12 s: {[c.split('(')[0] for c in calls]}")
    assert len(calls) <= 3 and all("epoll_wait" in c or "EAGAIN" in c for c in calls), r.stdout
    assert os.path.getsize(w.wake) == size
    # a held connection that says nothing is idle as well
    p = subprocess.Popen(["nsenter", "--net=/run/netns/watch", "setpriv", "--reuid", "1000", "--clear-groups", "python3", "-c",
                          f"import socket,time; s=socket.create_connection(('{WEB}',15)); s.send(b'x'); time.sleep(30)"])
    time.sleep(10)
    size = os.path.getsize(w.wake)
    time.sleep(6)
    assert os.path.getsize(w.wake) == size
    p.kill()


def bytes_of(w):
    s = w.status()
    return int(s["LeBytes"]), int(s["FastBytes"])


def timed(w, n):
    t = time.monotonic()
    w.get(n, WEB)
    return time.monotonic() - t


def test_fast(w):
    """A large transfer gets the fast path by itself, a small one does not, and it goes again."""
    w.fresh(fast=400_000, opts=["-f", "quiet=2000"])
    w.air.rate, w.air.delay = 50_000, 0.03
    w.get(40_000, WEB)
    assert w.status("Fast") == "idle" and bytes_of(w)[1] == 0
    t = timed(w, 1_000_000)
    le, fast = bytes_of(w)
    print(f"   1 MB in {t:.1f} s, LE {le}, fast {fast}")
    assert t < 8 and fast > 700_000, (t, le, fast)
    assert w.status("Fast") == "on" and w.phone.has("fast")
    w.phone.wait("slow", 6)
    until(lambda: w.status("Fast") == "idle")
    fast = bytes_of(w)[1]
    w.get(20_000, WEB)
    assert bytes_of(w)[1] == fast, "small things stay on LE"
    open(TMP + "/up", "wb").write(BLOB[:700_000])
    r = w.curl(f"http://{WEB}/", "--data-binary", f"@{TMP}/up", "-H", "'Expect:'")
    assert r.stdout == "700000 good" and bytes_of(w)[1] > fast + 400_000, r


def test_fast_awake(w):
    """Kept awake for as long as it is on, and not after it."""
    w.fresh(fast=400_000, opts=["-f", "bytes=20000", "-f", "quiet=6000"])
    w.air.rate = 60_000
    w.get(400_000, WEB)
    time.sleep(2)
    for grows in (True, False):
        size = os.path.getsize(w.wake)
        time.sleep(3)
        assert (os.path.getsize(w.wake) > size) == grows and (w.status("Fast") == "on") == grows, w.status()
        until(lambda: w.status("Fast") == "idle")
        time.sleep(5)


def test_fast_queue(w):
    """A transfer that takes long is a reason as well, a trickle is not."""
    w.fresh(fast=400_000, opts=["-f", "bytes=100000000", "-f", "queue=1500"])
    w.air.rate = 20_000
    open(TMP + "/up", "wb").write(BLOB[:300_000])
    r = w.curl(f"http://{WEB}/", "--data-binary", f"@{TMP}/up", "-H", "'Expect:'")
    assert r.stdout == "300000 good" and bytes_of(w)[1] > 100_000, r
    w.fresh(fast=400_000, opts=["-f", "bytes=100000000", "-f", "queue=1500"])
    for _ in range(12):
        w.get(800, WEB)
        time.sleep(0.4)
    assert bytes_of(w)[1] == 0


def test_fast_breaks(w):
    """It can break at any moment; nothing is lost and nothing comes twice."""
    w.fresh(fast=200_000, opts=["-f", "bytes=20000", "-f", "rest=100", "-f", "restmax=100"])
    w.air.rate, w.air.delay = 60_000, 0.02
    for k in range(6):
        threading.Timer(0.5 + 0.37 * k, w.fast_air.cut).start()
    w.get(1_000_000, WEB)
    assert w.daemon.has("closed by the phone"), w.daemon.lines
    assert int(w.status("Sessions")) == 1
    le, fast = bytes_of(w)
    assert fast > 100_000 and le > 10_000


def test_fast_not_there(w):
    """No way through: the transfer goes on over LE, and nobody tries again at once."""
    w.fresh(fast=200_000, opts=["-f", "bytes=20000", "-f", "attempts=2"])
    w.fast_air.down = True
    w.air.rate = 100_000
    w.get(600_000, WEB)
    until(lambda: w.status("Fast") == "resting", 10)
    assert w.status("Sessions") == "1", w.status()
    tries = sum("not accepted" in l for l in w.daemon.lines)
    w.get(300_000, WEB)
    assert sum("not accepted" in l for l in w.daemon.lines) == tries == 2, w.daemon.lines
    # somebody who takes the connection and says nothing
    w.fresh(fast=200_000, opts=["-f", "bytes=20000", "-f", "attempts=1"])
    w.fast_air.to = TMP + "/dead"
    dead = socket.socket(socket.AF_UNIX)
    dead.bind(TMP + "/dead")
    dead.listen(4)
    w.air.rate = 60_000
    w.get(600_000, WEB)
    assert w.daemon.has("fast path: no greeting") and w.status("Sessions") == "1", w.daemon.lines
    # somebody else's service
    w.fresh(fast=200_000, opts=["-f", "bytes=20000", "-f", "attempts=1"])
    w.fast_air.to = TMP + "/other"
    other = socket.socket(socket.AF_UNIX)
    other.bind(TMP + "/other")
    other.listen(4)

    def serve():
        c = other.accept()[0]
        c.send(b"HTTP/1.0 400 Bad Request\r\n\r\n" * 100)
        c.recv(1000), time.sleep(5)

    threading.Thread(target=serve, daemon=True).start()
    w.air.rate = 60_000
    w.get(600_000, WEB)
    assert w.daemon.has("fast path: not the phone's service") and w.status("Sessions") == "1", w.daemon.lines
    w.get(1000)


def test_fast_busy_phone(w):
    """The phone is busy for the first attempts; the transfer goes on at its pace and then gets the fast path."""
    w.fresh(fast=400_000, opts=["-f", "bytes=40000"])
    w.air.rate, w.air.delay = 50_000, 0.03
    w.fast_air.refuse = 3
    t = timed(w, 1_500_000 // 2)
    le, fast = bytes_of(w)
    failed = sum("not accepted" in l for l in w.daemon.lines)
    print(f"   750 kB in {t:.1f} s, LE {le}, fast {fast}, {failed} attempts failed")
    assert failed == 3 and not w.daemon.has("send failed") and fast > 100_000 and t < 15, w.daemon.lines


def test_fast_never_there(w):
    """All attempts fail: not slower than without any."""
    w.fresh(fast=400_000, opts=["-f", "bytes=40000"])
    w.air.rate, w.air.delay = 50_000, 0.03
    w.ctl("fast off")
    alone = timed(w, 500_000)
    w.ctl("fast auto")
    w.fast_air.down = True
    t = timed(w, 500_000)
    print(f"   500 kB in {alone:.1f} s, with attempts {t:.1f} s")
    assert t < alone * 1.1 + 0.5 and bytes_of(w)[1] < 1000


def test_fast_download_first(w):
    """Opened for a download, with nothing that the watch has to send. And again after it was closed."""
    for k in range(2):
        if not k:
            w.fresh(fast=300_000, opts=["-f", "quiet=1500"])
            w.air.rate, w.air.delay = 50_000, 0.03
        r = w.ctl("speed down 600 classic")
        print("   " + r.splitlines()[0])
        assert float(re.search(r"([\d.]+) kB/s", r).group(1)) > 120, r
        until(lambda: w.status("Fast") == "idle", 10)


def stalls(w, rate, frozen, up, *reasons):
    w.fresh(fast=400_000, opts=["-f", "bytes=40000"])
    w.air.rate, w.air.delay = 50_000, 0.03
    open(TMP + "/up", "wb").write(BLOB[:700_000])
    done = []

    def transfer():
        if up:
            done.append(w.curl(f"http://{WEB}/", "--data-binary", f"@{TMP}/up", "-H", "'Expect:'").stdout == "700000 good")
        else:
            w.get(700_000, WEB)
            done.append(True)

    t0 = time.monotonic()
    t = threading.Thread(target=transfer)
    t.start()
    until(lambda: w.status("Fast") == "on", 15)
    time.sleep(0.3)
    w.fast_air.frozen, w.fast_air.rate = frozen, rate
    if frozen:
        until(lambda: w.status("Fast") != "on", 9)
        w.fast_air.frozen = False
    t.join()
    took = time.monotonic() - t0
    print(f"   {'up' if up else 'down'}, {reasons[0]}: 700 kB in {took:.1f} s, LE and fast {bytes_of(w)}")
    assert done == [True] and w.status("Sessions") == "1"
    assert any(w.daemon.has("fast path: " + x) or w.phone.has(x) for x in reasons), w.daemon.lines[-10:]
    return took


def test_fast_stalls(w):
    """A fast path that has stopped, or crawls, is given up within seconds, with every byte."""
    assert stalls(w, 400_000, True, True, "stalled") < 32
    assert stalls(w, 400_000, True, False, "nothing confirmed") < 32
    assert stalls(w, 8_000, False, True, "slower than LE", "stalled") < 60
    # whichever side notices first: the confirmations wait behind the data, so the watch can
    assert stalls(w, 8_000, False, False, "bytes in 5 s", "nothing confirmed", "stalled") < 60


def test_fast_lines(w):
    """The speed test says every second what is going on."""
    w.fresh(fast=100_000)
    w.air.rate = 50_000
    w.ctl("speed down 300 le")
    w.ctl("speed down 400 classic")
    lines = [l for l in w.daemon.lines if l.startswith("speed: ")]
    assert sum("begin" in l for l in lines) == 2 and sum("end" in l for l in lines) == 2 and len(lines) >= 10, lines
    assert any("unconfirmed" in l for l in lines) and any("LE " in l and "window" in l for l in lines), lines
    assert any("stats: test: out LE" in l for l in w.phone.lines)
    print("   " + [l for l in lines if "unconfirmed" in l][1])
    print("   " + [l for l in w.phone.lines if "stats: test" in l][1])


def test_fast_forbidden(w):
    """Battery saver on either side, and both switches."""
    w.fresh(fast=400_000, opts=["-f", "bytes=20000", "-f", "rest=200"])
    w.air.rate = 200_000
    w.phone.say("saving on")
    w.get(200_000, WEB)
    assert bytes_of(w)[1] == 0 and w.status("FastReason") == "the phone saves power", w.status()
    w.phone.say("saving off")
    w.phone.say("fast off")
    time.sleep(0.5)
    w.get(200_000, WEB)
    assert bytes_of(w)[1] == 0 and w.status("FastReason") == "switched off on the phone", w.status()
    w.phone.say("fast on")
    mce = Proc("watch", ["python3", "-c", MCE], **w.bus_env)
    mce.wait("ready")
    time.sleep(1)
    w.get(200_000, WEB)
    assert bytes_of(w)[1] == 0 and w.status("FastReason") == "power saving", w.status()
    mce.stop(signal.SIGKILL)
    w.ctl("fast off")
    w.get(200_000, WEB)
    assert bytes_of(w)[1] == 0 and w.status("Fast") == "off"
    w.ctl("fast auto")
    w.air.rate = 60_000
    w.get(500_000, WEB)
    assert bytes_of(w)[1] > 100_000
    # while it is on
    w.phone.say("saving on")
    w.phone.wait("slow", 5)
    until(lambda: w.status("Fast") in ("idle", "resting"))
    w.get(20_000, WEB)
    # an app without it
    w.fresh(opts=["-f", "bytes=20000"])
    w.get(200_000, WEB)
    assert w.status("FastReason") == "the phone's app is older" and w.status("Fast") == "not possible"


# mce, saving power
MCE = r'''
import os,socket,struct
s=socket.socket(socket.AF_UNIX); s.connect(os.environ["DBUS_SYSTEM_BUS_ADDRESS"].split("path=")[1])
s.sendall(b"\0AUTH EXTERNAL "+str(os.getuid()).encode().hex().encode()+b"\r\n"); s.recv(100); s.sendall(b"BEGIN\r\n")
def field(code,sig,v): return bytes([code,1])+sig+b"\0"+struct.pack("<I",len(v))+v+b"\0"
def send(kind,serial,fields,body=b""):
    f=b""
    for x in fields: f+=b"\0"*(-len(f)%8)+x
    m=b"l"+bytes([kind,0,1])+struct.pack("<III",len(body),serial,len(f))+f
    s.sendall(m+b"\0"*(-len(m)%8)+body)
D=b"org.freedesktop.DBus"
def call(n,member,sig=None,body=b""):
    send(1,n,[field(1,b"o",b"/org/freedesktop/DBus"),field(2,b"s",D),field(3,b"s",member),field(6,b"s",D)]+([bytes([8,1])+b"g\0"+bytes([len(sig)])+sig+b"\0"] if sig else []),body)
call(1,b"Hello"); call(2,b"RequestName",b"su",struct.pack("<I",13)+b"com.nokia.mce\0"+b"\0\0"+struct.pack("<I",4))
print("ready",flush=True)
buf=b""; n=10
while True:
    buf+=s.recv(65536)
    while len(buf)>=16:
        bl,serial,fl=struct.unpack("<III",buf[4:16]); total=16+fl+(-fl%8)+bl
        if len(buf)<total: break
        m,buf=buf[:total],buf[total:]
        if m[1]==1 and b"get_psm_state" in m:
            i=m.index(b"\x07\x01s\0")+4; l=struct.unpack("<I",m[i:i+4])[0]; who=m[i+4:i+4+l]
            n+=1; send(2,n,[bytes([5,1])+b"u\0"+struct.pack("<I",serial),field(6,b"s",who),bytes([8,1])+b"g\0\1b\0"],struct.pack("<I",1))
'''


def test_fast_speed(w):
    w.fresh(fast=300_000)
    w.air.rate = 50_000
    for on, low, high in (("le", 30, 60), ("classic", 150, 330)):
        r = w.ctl(f"speed down 600 {on}" if on == "classic" else f"speed down 200 {on}")
        print("   " + on + " " + r.strip())
        assert low < float(re.search(r"([\d.]+) kB/s", r).group(1)) < high, r
    r = w.ctl("speed up 600 classic")
    assert float(re.search(r"([\d.]+) kB/s", r).group(1)) > 150, r
    r = w.ctl("speed up 200 le")
    assert float(re.search(r"([\d.]+) kB/s", r).group(1)) < 60, r
    w.fast_air.down = True
    assert "not accepted" in w.ctl("speed down 100 classic", ok=False)


def test_restart(w):
    w.fresh()
    rules = lambda: sh("nsenter --net=/run/netns/watch ip rule; nsenter --net=/run/netns/watch ip route show table 7410")
    assert rules().count("7410") >= 3
    w.daemon.stop(signal.SIGKILL)
    w.phone.stop()
    w.start()
    w.connect()
    w.get(1000)
    assert sh("nsenter --net=/run/netns/watch ip rule").count("9000:") == 1
    w.phone.stop()
    assert w.daemon.stop() == 0
    w.daemon = w.phone = None
    assert "7410" not in rules() and "phone0" not in sh("nsenter --net=/run/netns/watch ip link"), rules()


def test_injected(w):
    """Other programs on the watch cannot use the listener behind the interface."""
    w.fresh()
    port = re.search(r"198\.18\.55\.1:(\d+)", sh("nsenter --net=/run/netns/watch ss -ltn")).group(1)
    r = w.py(f"""
import socket
for b in ("198.18.55.1","127.0.0.1"):
    s=socket.socket(); s.settimeout(3)
    try:
        s.bind((b,0)); s.connect(("198.18.55.1",{port})); s.send(b"x"); print(s.recv(10))
    except OSError as e: print(type(e).__name__)
""")
    assert "b'" not in r or "b''" in r, r
    assert "Reset" in r or "Refused" in r, r
    w.get(1000)


def soak(w, seconds):
    w.fresh(fast=400_000, opts=["-f", "bytes=30000", "-f", "quiet=1000", "-f", "timeout=1500", "-f", "rest=200", "-f", "restmax=500", "-f", "stall=2000"])
    w.phone.stop()
    w.connect("--reconnect")
    w.air.rate, w.air.delay = 300_000, 0.01
    rnd, end, stats = random.Random(1), time.monotonic() + seconds, {"ok": 0, "cut": 0, "failed": 0}
    pid = sh("pgrep -f 'phone-linkd.* -U'").split()[0]
    fds = len(os.listdir(f"/proc/{pid}/fd"))
    lock = threading.Lock()

    def user(k):
        r = random.Random(k)
        while time.monotonic() < end:
            n = r.choice([10, 1000, 30_000, 300_000])
            x = subprocess.run(["nsenter", "--net=/run/netns/watch", "setpriv", "--reuid", "1000", "--clear-groups", "curl",
                                "-sS", "-4", "-m", "40", f"http://{'www.test' if r.random() < .5 else WEB}/{n}"], capture_output=True)
            # whole or an error, never wrong
            assert x.returncode or x.stdout == BLOB[:n]
            assert BLOB.startswith(x.stdout)
            with lock:
                stats["failed" if x.returncode else "ok"] += 1
            time.sleep(r.random() / 3)

    bad = []

    def guarded(k):
        try:
            user(k)
        except AssertionError:
            bad.append(k)

    ts = [threading.Thread(target=guarded, args=(k,)) for k in range(12)]
    [t.start() for t in ts]
    while time.monotonic() < end:
        time.sleep(rnd.uniform(1, 8))
        x = rnd.random()
        for _ in range(rnd.randint(0, 6)):
            time.sleep(rnd.random() / 2)
            w.fast_air.cut()
        if x < .15:
            w.fast_air.down = not w.fast_air.down
        elif x < .2:
            w.fast_air.refuse = rnd.randint(1, 4)
        elif x < .28:
            w.fast_air.frozen = True
            time.sleep(rnd.uniform(0, 8))
            w.fast_air.frozen = False
        elif x < .34:
            w.fast_air.rate = rnd.choice([6_000, 400_000, 400_000])
        elif x < .4:
            w.phone.say(rnd.choice(["saving on", "saving off", "fast off", "fast on"]))
        elif x < .5:
            w.air.cut()
        elif x < .7:
            w.air.lose = rnd.randint(1, 3)
        elif x < .85:
            w.air.down = True
            w.air.cut()
            time.sleep(rnd.uniform(0, 6))
            w.air.down = False
        else:
            w.phone.say("drop")
        stats["cut"] += 1
    [t.join() for t in ts]
    w.air.lose = 0
    assert not bad, bad
    until(lambda: w.status("State") in ("idle", "active"), 40)
    w.get(100_000)
    time.sleep(8)
    rss = re.search(r"VmRSS:\s+(\d+)", open(f"/proc/{pid}/status").read()).group(1)
    now = len(os.listdir(f"/proc/{pid}/fd"))
    print(f"   LE and fast bytes {bytes_of(w)}, times fast {sum(l == 'fast path: on' for l in w.daemon.lines)}, "
          f"ended {sum(l.startswith('fast path: ') for l in w.daemon.lines)}")
    reasons = {}
    for l in w.daemon.lines:
        if l.startswith("phone: "):
            reasons[l] = reasons.get(l, 0) + 1
    print(f"   {reasons}")
    print(f"   {stats}, sessions {w.status('Sessions')}, fds {fds} -> {now}, RSS {rss} kB")
    assert now <= fds and stats["ok"] > stats["cut"]


def main():
    args = sys.argv[1:]
    seconds = 0
    if "--soak" in args:
        i = args.index("--soak")
        seconds = int(args[i + 1])
        del args[i : i + 2]
    w = World(*map(os.path.abspath, args[:3]))
    tests = [(n, f) for n, f in globals().items() if n.startswith("test_") and (not args[3:] or n[5:] in args[3:])]
    failed = 0
    if seconds:
        tests.append(("soak", lambda w: soak(w, seconds)))
    for name, f in tests:
        t = time.monotonic()
        try:
            f(w)
            print(f"ok   {name} ({time.monotonic() - t:.1f} s)", flush=True)
        except Exception as e:
            failed += 1
            print(f"FAIL {name}: {type(e).__name__}: {e}", flush=True)
            for p in (w.daemon, w.phone, w.bus):
                if p:
                    print("     " + "\n     ".join(p.lines[-12:]), flush=True)
    try:
        w.stop()
    except AssertionError as e:
        failed += 1
        print("FAIL stop", e)
    for n in ("watch", "phone", "net"):
        sh(f"ip netns del {n}", check=False)
    w.bus.stop(), w.servers.stop(), w.proxy.stop()
    shutil.rmtree(TMP, ignore_errors=True)
    sys.exit(1 if failed else 0)


main()
