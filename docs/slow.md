# When it is slow

`phone-linkctl speed down 500 le` and `… classic` print what a transfer waited
for, and fail with *NOT AS ASKED* if the phone did not grant a short interval.
While they run, the journal of `phone-link` and the phone's log have a line a
second:

    journalctl -fu phone-link | grep speed:
    adb logcat | grep -E 'InternetService|RfcommPath|AsteroidBleManager'

| what it says | what it is |
|---|---|
| *waits for the controller*, interval 11.25 or 15 ms | the radio: distance, other Bluetooth, Wi-Fi |
| *waits for credits* | the phone takes too little |
| interval above 15 ms, or a latency | the phone's choice, also with its screen off |
| rate close to *credits for … kB/s*, down only | the kernel's credits, see below |
| *no window*, *waited for the phone's window* | the other side does not read fast enough |
| phone: *LE takes nothing for …* | the watch does not return credits, or the radio |
| *classic NOT ACTIVE* | sniff mode; the watch leaves it and refuses it |
| *unconfirmed* stays, *socket full* | nothing gets through, given up after 3 s |
| *not connected in time*, *Host is down* | the phone did not answer the call, see below |

## A phone that looks for another watch

A phone answers no calls over classic Bluetooth while it calls somebody itself.
The companion app of a watch that is switched off, or that has the same hardware
but runs AsteroidOS now, makes it do that every few seconds. `phone-linkd` tries
four times in 45 seconds and stays on LE meanwhile. To see whether it is so:

    adb logcat -b all | grep -iE 'btsock_rfc_connect|page.?timeout|sdp.*fail'

Addresses that are not the watch's, again and again, are such an app. Nothing of
phone-link changes other apps or their devices: force-stop the app, or switch its
device off in it, for a try.

## Credits of the kernel

Linux 4.19 lets an LE channel have 10 packets of 230 bytes under way, and gives
new credits after the sixth. If these reach the phone in the next connection event
only, that is 1.4 kB per interval: 91 kB/s at 15 ms, 46 at 30 ms, 30 at 45 ms, for
what the watch receives. `kernel/` has a patch for 32; nothing in user space can
change it without debugfs. Tell `phone-linkd` with `-f credits=32`.
