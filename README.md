# asteroid-phone-link

Internet for an [AsteroidOS](https://asteroidos.org) watch through the phone, over Bluetooth, when there is no
Wi-Fi.

- no tethering and no hotspot: the phone opens the connections itself
- the watch's apps need no change, they just have a network
- Wi-Fi wins whenever it is there
- idle until something is needed, then back to idle
- Bluetooth LE for small things, classic Bluetooth by itself for large ones

The phone's side is the *Share the internet connection* setting of the
[AsteroidOSSync fork](https://github.com/NoszonyLab/AsteroidOSSync/tree/feature/internet).

## Requirements

- AsteroidOS on a watch with a Linux kernel with TUN and LE L2CAP channels.
- The fork of AsteroidOSSync on the phone, paired with the watch, with *Share the internet connection* on.
- For classic Bluetooth: the `bluez5` of `layer/`, and a pairing made with it, see below.

## Install

Build the package as described below and install it on the watch:

```sh
opkg install phone-link_*.ipk asteroid-btsyncd_*.ipk asteroid-settings_*.ipk
systemctl restart phone-link
```

## Use

*Internet* in the settings of the watch, next to the Wi-Fi, shows what it is doing and switches it and the fast
path over classic Bluetooth. Both stay as they are over a restart. The same on the command line:

```sh
phone-linkctl                # status
phone-linkctl mode request   # only while a program asks for it; also: auto (default), off
phone-linkctl speed down 256 # kilobytes from the phone, or up; le or classic behind it for one of them
phone-linkctl ping 10 200    # count, milliseconds between
phone-linkctl fast off       # LE only; also: auto (default)
```

Programs that want the network for a while can also ask for it on D-Bus: `org.asteroidos.PhoneLink` on the
system bus, with `Acquire()` and `Release()`. The user may also call `SetMode` and `SetFast` of
`org.asteroidos.PhoneLink1.Admin`. `State`, `Online`, `Metered`, `Mode`, `Psm`, `Link`, `Fast`, `FastMode` and
`FastReason` announce their changes with `PropertiesChanged`.

## Classic Bluetooth

A transfer of more than about 100 kB, or one that takes longer than 3 seconds, moves to a classic connection
while it runs. When that is quiet for 8 seconds it is closed, and when it breaks, everything goes on over LE.
It is not used while the watch or the phone saves power. It can be switched off on the watch and in AsteroidOSSync.
The limits are options of `phone-linkd`. The watch calls the phone and does not listen for its classic calls, unless
`phone-linkd` runs with `-P`.

The classic key comes from pairing over LE. A watch that was paired before has none (`phone-linkctl` says
*pair again*):

1. On the phone, in the settings of Bluetooth, look at the address of the watch that AsteroidOSSync uses, and
   forget that one. A watch that also runs Wear OS is there a second time, under another address: leave it alone.
2. On the watch: `bluetoothctl remove` with the address of the phone.
3. Pair with AsteroidOSSync as the first time, and compare the numbers.

## How it works

`phone-linkd` has a network interface for the user's programs. A TCP, UDP or DNS request through it opens a
channel over the existing Bluetooth bond to the phone, which connects to the destination itself. Nothing is
sent while no program wants anything. The protocol is in [`docs/protocol.md`](docs/protocol.md).

## Build

Add `layer/` to `bblayers.conf` of an AsteroidOS build and run:

```sh
bitbake phone-link asteroid-btsyncd asteroid-settings
```

The recipe builds the last commit on `main`. The internet service of `asteroid-btsyncd` is a patch, or comes from
[a branch that has it](https://github.com/NoszonyLab/asteroid-btsyncd/tree/feature/internet), with
`PHONE_LINK_BTSYNCD_URI`. The packages are in `tmp/deploy/ipk/`.

```sh
make -C watch check                # tests of the protocol, with sanitizers
tests/kotlinc.sh DIR               # the Kotlin compiler for the next one, for the path
tests/run.py DAEMON CTL SYNC       # in network namespaces, with AsteroidOSSync's proxy as the phone
tests/settings/run.sh SETTINGS QML  # the page in the settings, on round and square screens
tests/settings/daemon/run.sh DAEMON SETTINGS QML  # and with the daemon
tests/vm/run.sh SYNC KERNEL DIR    # for a virtual machine with virtual Bluetooth controllers
```

`DAEMON` is `watch/phone-linkd-test`, `CTL` `watch/phone-linkctl`, `SYNC` a checkout of AsteroidOSSync,
`SETTINGS` one of asteroid-settings, `QML` one of qml-asteroid.

## License

GPL-3.0-or-later, see [`LICENSE.md`](LICENSE.md).
