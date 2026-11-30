#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# First process of the virtual machine: two virtual controllers, the daemon as
# it is installed, the phone's side of the radio in l2peer.
export PATH=/jre/bin:/usr/sbin:/usr/bin:/sbin:/bin
mount -t proc proc /proc; mount -t sysfs sys /sys; mount -t devtmpfs dev /dev; mount -t tmpfs run /run; mount -t tmpfs tmp /tmp
mkdir -p /var/lib /run/dbus; ip link set lo up 2>/dev/null
depmod -a 2>/dev/null
for m in cryptomgr sha256_generic hmac seqiv ctr jitterentropy_rng drbg aes_generic af_alg algif_skcipher algif_hash crc16 ecdh_generic cmac ecb aes_x86_64 bluetooth hci_vhci tun; do modprobe $m 2>/dev/null; done
echo "kernel $(uname -r)"
(sleep 1000 | btvirt -l2 -L) >/tmp/btvirt.log 2>&1 &
sleep 4; ls /sys/class/bluetooth; cat /tmp/btvirt.log
fail=0
step() { name=$1; shift; echo "== $name"; if "$@"; then echo "ok   $name"; else echo "FAIL $name"; fail=1; fi; }
cat > /tmp/bus.conf <<X
<busconfig><type>system</type><listen>unix:path=/tmp/bus</listen><auth>EXTERNAL</auth>
<policy context="default"><allow user="*"/><allow own="*"/><allow send_type="method_call"/><allow send_type="signal"/><allow send_requested_reply="true" send_type="method_return"/><allow send_requested_reply="true" send_type="error"/><allow receive_type="method_call"/><allow receive_type="method_return"/><allow receive_type="error"/><allow receive_type="signal"/></policy></busconfig>
X
dbus-daemon --config-file /tmp/bus.conf --nofork --nopidfile &
sleep 1; export DBUS_SYSTEM_BUS_ADDRESS=unix:path=/tmp/bus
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
java -cp /classes FakePhone --socket /tmp/l2 --dns 127.0.0.1 --limit 100000000 > /tmp/phone.log 2>&1 &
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
phone-linkctl speed down 8000 > /tmp/cut.log 2>&1 & 
sleep .1; l2peer disconnect; sleep 2
step "cut" sh -c 'phone-linkctl status | grep -q "State: disconnected" && grep -q stopped /tmp/cut.log'
kill %?bridge 2>/dev/null
step "again" l2peer open3
cat /tmp/daemon.log; tail -3 /tmp/phone.log
echo "result $fail"
poweroff -f
