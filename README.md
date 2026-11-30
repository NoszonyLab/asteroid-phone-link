# phone-link

Internet for an AsteroidOS watch through the phone, over Bluetooth LE and
without tethering: the phone opens the connections itself. The phone's side is
`InternetService` of AsteroidOSSync; this is the watch's.

`phone-linkd` has a network interface, `phone0`, for the user's programs
(uid 1000). Its routes come after all others, so Wi-Fi wins whenever it has a
default route, and they exist while the phone is connected. Nothing is sent
while no program wants anything. TCP, UDP and DNS over IPv4; no ping.

    phone-linkctl                      status
    phone-linkctl mode auto            off | request (only while a program holds it, see Acquire) | auto
    phone-linkctl speed down 256       kilobytes from the phone; up: to it
    phone-linkctl ping 10 200          count, milliseconds between

D-Bus, system bus: `org.asteroidos.PhoneLink` at `/org/asteroidos/PhoneLink`,
interface `org.asteroidos.PhoneLink1` with `State`, `Online`, `Metered`, `Psm`,
`Acquire()` and `Release()`. `asteroid-btsyncd` passes `Psm` on to the phone.

The protocol is in [docs/protocol.md](docs/protocol.md).

## Tests

    make -C watch check                # protocol and packets, with sanitizers
    make -C watch fuzz                 # libFuzzer targets
    tests/run.py DAEMON CTL SYNC       # network namespaces, AsteroidOSSync's proxy as the phone
    tests/vm/run.sh SYNC KERNEL DIR    # the L2CAP side, in a virtual machine with virtual controllers

`DAEMON` is `watch/phone-linkd-test`, `SYNC` a checkout of AsteroidOSSync.
