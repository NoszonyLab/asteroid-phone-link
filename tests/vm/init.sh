#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# First process of the virtual machine: two virtual controllers, the daemon as
# it is installed, the phone's side of the radio in l2peer.
export PATH=/jre/bin:/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev; mount -t tmpfs run /run; mount -t tmpfs tmp /tmp
mkdir -p /var/lib /run/dbus; ip link set lo up 2>/dev/null
depmod -a 2>/dev/null
for m in cryptomgr sha256_generic hmac seqiv ctr jitterentropy_rng drbg aes_generic af_alg algif_skcipher algif_hash crc16 ecdh_generic cmac ecb aes_x86_64 bluetooth rfcomm hci_vhci tun; do modprobe $m 2>/dev/null; done
echo "kernel $(uname -r)"
(sleep 1000 | btvirt -l2 -L) >/tmp/btvirt.log 2>&1 &
sleep 4; ls /sys/class/bluetooth; cat /tmp/btvirt.log
fail=0
step() { name=$1; shift; echo "== $name"; if "$@"; then echo "ok   $name"; else echo "FAIL $name"; fail=1; fi; }
only=$(sed -n 's/.*only=//p' /proc/cmdline | cut -d' ' -f1)
cat > /tmp/bus.conf <<X
<busconfig><type>system</type><listen>unix:path=/tmp/bus</listen><auth>EXTERNAL</auth>
<policy context="default"><allow user="*"/><allow own="*"/><allow send_type="method_call"/><allow send_type="signal"/><allow send_requested_reply="true" send_type="method_return"/><allow send_requested_reply="true" send_type="error"/><allow receive_type="method_call"/><allow receive_type="method_return"/><allow receive_type="error"/><allow receive_type="signal"/></policy></busconfig>
X
dbus-daemon --config-file /tmp/bus.conf --nofork --nopidfile &
sleep 1; export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/tmp/bus
if [ "$only" != classic ]; then
step "adapters" l2peer setup
phone-linkd -w /dev/null 2>/tmp/daemon.log &
sleep 1
# The kernel's client pairs by itself when it is refused, without a comparison
# of numbers; Android's does not. That is not enough either.
step "stranger" l2peer shut1
step "bond that nobody has compared" l2peer shut1 shut2
step "forgotten" l2peer unpair
step "compared by the users" l2peer pair
step "authenticated bond" l2peer open1
step "encrypted again after a reconnect" l2peer disconnect open3
phone-linkctl status
l2peer bridge /tmp/l2 & 
sleep 1
java -cp "/classes:/classes/*" FakePhone --socket /tmp/l2 --dns 127.0.0.1 --limit 100000000 > /tmp/phone.log 2>&1 &
sleep 4
step "state" sh -c 'phone-linkctl status | grep -q "State: idle"'
step "down" phone-linkctl speed down 4000
step "up" phone-linkctl speed up 4000
step "ping" phone-linkctl ping 20 10
# a daemon that does not get to read for a while
D=$(pidof phone-linkd)
phone-linkctl speed down 2000 > /tmp/stall.log 2>&1 & S=$!
sleep .05; kill -STOP $D; sleep 3; kill -CONT $D
step "stalled daemon" sh -c "wait $S 2>/dev/null; sleep 5; cat /tmp/stall.log; grep -q 2000000 /tmp/stall.log"
step "no record lost" sh -c '! grep -E "lost|error" /tmp/daemon.log'
# the radio goes away under it
phone-linkctl speed down 16000 > /tmp/cut.log 2>&1 & 
sleep .1; l2peer disconnect; sleep 2
step "cut" sh -c 'phone-linkctl status | grep -q "State: disconnected" && grep -q broken /tmp/cut.log'
step "again" l2peer open3
# as with the patch in kernel/
mount -t debugfs d /sys/kernel/debug && echo 32 > /sys/kernel/debug/bluetooth/l2cap_le_max_credits
l2peer bridge /tmp/l2 &
sleep 1
java -cp "/classes:/classes/*" FakePhone --socket /tmp/l2 --dns 127.0.0.1 --limit 100000000 > /tmp/phone.log 2>&1 &
sleep 4
D=$(pidof phone-linkd)
phone-linkctl speed down 4000 > /tmp/stall.log 2>&1 & S=$!
sleep .05; kill -STOP $D; sleep 3; kill -CONT $D
step "32 credits: $(cat /sys/kernel/debug/bluetooth/l2cap_le_max_credits)" sh -c "wait $S 2>/dev/null; sleep 5; grep -q 4000000 /tmp/stall.log && ! grep lost /tmp/daemon.log"
cat /tmp/daemon.log | grep -v speed:
fi

# Both transports
echo "==== classic"
kill $(pidof phone-linkd) $(pidof java) $(pidof l2peer) $(pidof btvirt) 2>/dev/null; sleep 2
(sleep 1000 | btvirt -l2) >/tmp/btvirt.log 2>&1 &
sleep 4
step "two controllers of both kinds" l2peer setup-dual
step "LE pairing gives a classic key" l2peer ctkd
step "nobody has to be listened to" l2peer pagescan0
l2peer store8
start() {
    phone-linkd -w /dev/null -f quiet=3000 "$@" 2>/tmp/daemon2.log &
    sleep 1
    l2peer bridge /tmp/l2 >/dev/null &
    sleep 1
    java -cp "/classes:/classes/*" FakePhone --socket /tmp/l2 --dns 127.0.0.1 --limit 100000000 --fast /tmp/fast --channel ${CHANNEL:-0} > /tmp/phone.log 2>&1 &
    sleep 4
}
finish() { kill $(pidof phone-linkd) $(pidof java) $(pidof l2peer) 2>/dev/null; sleep 2; }
l2peer forget-classic-phone
l2peer rfcomm /tmp/fast > /tmp/rfcomm.log 2>&1 &
l2peer listen 20 > /tmp/heard.log & H=$!
start
step "a phone that has lost the key: LE goes on" sh -c '! phone-linkctl speed down 10 classic && phone-linkctl speed down 100 le'
wait $H; R=$?
step "remembered" sh -c 'phone-linkctl status | grep -x "Fast: not possible"'
step "and nobody pairs" sh -c "cat /tmp/heard.log; exit $R"
kill $(pidof java) $(pidof l2peer); sleep 2
l2peer bridge /tmp/l2 >/dev/null &
sleep 1
java -cp "/classes:/classes/*" FakePhone --socket /tmp/l2 --dns 127.0.0.1 --limit 100000000 --fast /tmp/fast > /tmp/phone.log 2>&1 &
sleep 4
step "in the next session as well" sh -c 'phone-linkctl status | grep -x "Sessions: 2" && phone-linkctl status | grep -x "Fast: not possible"'
cat /tmp/daemon2.log /tmp/rfcomm.log
finish
step "paired again" l2peer unpair ctkd
l2peer store8
l2peer rfcomm /tmp/fast > /tmp/rfcomm.log 2>&1 &
start
step "possible" sh -c 'phone-linkctl status | grep -x "Fast: idle"'
step "what bluetoothd asks for is taken back" sh -c 'l2peer accept-pages; sleep 1; l2peer pagescan0'
step "link" sh -c 'phone-linkctl status | grep "^Link: .*MTU 2048"'
step "classic down" phone-linkctl speed down 4000 classic
step "classic up" phone-linkctl speed up 4000 classic
cat /tmp/daemon2.log /tmp/rfcomm.log
step "LE down" phone-linkctl speed down 1000 le
step "back to LE when quiet" sh -c 'phone-linkctl speed down 500 classic; phone-linkctl status | grep -x "Fast: on"; sleep 6; phone-linkctl status | grep -x "Fast: idle"'
step "by itself" sh -c 'phone-linkctl speed down 8000 & sleep 4; phone-linkctl status | grep -E "^(Fast|FastBytes)"; wait'
phone-linkctl status; cat /tmp/daemon2.log /tmp/phone.log
finish
# The phone tells its channel, and is busy in one way or another
l2peer store8
l2peer rfcomm-only /tmp/fast > /tmp/rfcomm.log 2>&1 &
CHANNEL=7
start
step "no question to SDP" sh -c 'phone-linkctl speed down 500 classic'
sleep 6
l2peer answer0
(sleep 9; l2peer answer1) &
step "pages not answered for 9 s" sh -c 'phone-linkctl speed down 500 classic'
cat /tmp/daemon2.log | grep -v speed:
sleep 6
l2peer answer0
step "LE as ever while it is called" sh -c 'phone-linkctl speed down 500 classic & sleep 1; phone-linkctl status | grep -x "Fast: connecting" && phone-linkctl ping 20 50; R=$?; wait; exit $R'
l2peer answer1
finish
l2peer rfcomm /tmp/fast > /tmp/rfcomm.log 2>&1 &
CHANNEL=9
start
step "wrong channel: asked after all" sh -c 'phone-linkctl speed down 500 classic'
finish
CHANNEL=
for key in "" 4; do
    l2peer store$key
    start
    step "no key, or one that nobody compared ($key)" sh -c 'phone-linkctl status | grep -x "Fast: not possible" && ! phone-linkctl speed down 10 classic'
    finish
done
echo "result $fail"
poweroff -f
