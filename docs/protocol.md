# Protocol

One LE L2CAP channel (connection-oriented, credit based). The watch listens, the
phone connects. The watch's GATT service `00004071-0000-0000-0000-00A57E401D05`
tells the PSM in the characteristic `00004001-…`: two bytes, little endian, 0
when nothing listens; read and notify, over an authenticated bond.

The watch requires `BT_SECURITY_HIGH` of the channel: encrypted with the key of
a bond whose users have compared numbers or typed a passkey. Who has that is
also who reads and writes the other services of the watch, so there is no second
key on top.

All numbers are big endian from here on.

## Records

| bytes | |
|---|---|
| 2 | length of what follows the header, 1 to 2044; bit 15 set: a control record |
| 2 | sequence number, from 0, modulo 65536 |
| n | frames |

A record is sent as one packet (SDU). A gap in the numbers ends the session:
Linux 4.19 returns credits when a packet arrives, not when it is read, and drops
what does not fit the socket.

## Frames

| bytes | |
|---|---|
| 1 | type |
| 2 | stream, or the id of a query; 0 elsewhere |
| 2 | length |
| n | |

| type | | contents |
|---|---|---|
| 1 | HELLO | version (1), window (4), streams (2), features (1); first frame of both sides; the features may be missing, more bytes are for later versions |
| 2 | OPEN | kind (1); TCP and UDP: port (2), address length 4 or 16 (1), address; SOURCE and SINK: bytes (4) |
| 3 | OPEN_OK | |
| 4 | OPEN_FAIL | code (1) |
| 5 | DATA | 1 to 1024 bytes |
| 6 | WINDOW | bytes that may be sent in addition (4) |
| 7 | FIN | no more data in this direction |
| 8 | RESET | code (1); the stream is gone |
| 9 | DGRAM | up to 1472 bytes |
| 10 | DNS | query, watch to phone |
| 11 | DNS_REPLY | answer to the query of this id |
| 12 | POLICY | flags (1): 1 online, 2 metered; KiB that are left (4); phone to watch |
| 13 | PING | 8 bytes |
| 14 | PONG | the same |
| 15 | CLOSE | code (1) |
| 128 | PAD | anything, skipped |
| 129… | | skipped if unknown; other unknown types end the session |

Kinds: 1 TCP, 2 UDP, 3 SOURCE (who accepts sends that many bytes), 4 SINK (who
accepts takes everything and then sends FIN). Streams of the watch have odd ids,
those of the phone even ones and the kinds 3 and 4 only.

Codes: 1 refused, 2 unreachable, 3 timeout, 4 denied, 5 quota, 6 limit,
7 aborted, 8 link lost.

## Rules

- A direction of a stream may have as many bytes under way as the receiver's
  HELLO said, plus its WINDOW frames. They are sent when half of the window can be
  granted. The window may grow and shrink in between. Datagrams and queries have no window and may be dropped.
- A stream is over with both FINs or one RESET. Frames for a stream that is gone
  are ignored; frames with impossible contents end the session.
- Nothing is sent without a reason: no keepalives, POLICY only together with
  other traffic.
- When the LE channel breaks, all streams are over; there is no resumption.

## The fast path

A second connection over classic Bluetooth that the watch asks for when a
transfer is large (feature 1). The LE channel stays. The sequence numbers are
those of the session, so the two paths make one ordered stream of records:

- A side sends all its records on the fast path from READY on. The other side
  keeps what comes ahead of records that are still on their way over LE.
- What was sent on the fast path is kept until it is confirmed, 64 KiB at most.
- A side that gets nothing confirmed for 3 s, or sends all the time and less than
  25 kB/s for 5 s, closes the fast path.
- When the fast path is gone, for whatever reason, both sides send RESUME over LE
  and nothing with a number. With the other's RESUME, what is not confirmed goes
  out again, over LE. What had come already is recognized by its number.

Control records have no number; in its place is the number that their sender
expects next, which confirms everything before it. They contain a type (1), then
the number of the attempt (1) except for ACK, and:

| type | | contents |
|---|---|---|
| 1 | ACK | on the fast path, after every 8 to 16 KiB that were passed on, and half a second after the last at the latest (feature 2) |
| 2 | REQUEST | watch to phone |
| 3 | OFFER | token (16), RFCOMM channel (1, 0 or missing: not known); the phone waits for a connection, for 20 s |
| 4 | REFUSE | reason (1): 1 switched off, 2 power saving |
| 5 | HELLO | token (16); the watch, first record of the fast path |
| 6 | READY | the phone, first record of the fast path |
| 7 | CANCEL | watch to phone, before HELLO |
| 8 | RESUME | over LE |

The phone's RFCOMM service is `00004002-0000-0000-0000-00A57E401D05`. The watch
connects to the channel of the offer and asks SDP only without one, or if it is
refused there. The service asks for no security, so that a phone never begins to pair because of a
stranger. The watch connects with `BT_SECURITY_HIGH`, and only if it has a classic
key from the authenticated pairing. To the phone, it is the watch that knows the
token, which went over the encrypted LE channel. Other connections are closed and
do not disturb the session.
