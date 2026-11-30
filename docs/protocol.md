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
| 2 | length of what follows the header, 1 to 2044 |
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
| 1 | HELLO | version (1), window (4), streams (2); first frame of both sides, more bytes are for later versions |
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
| 128… | | skipped if unknown; other unknown types end the session |

Kinds: 1 TCP, 2 UDP, 3 SOURCE (who accepts sends that many bytes), 4 SINK (who
accepts takes everything and then sends FIN). Streams of the watch have odd ids,
those of the phone even ones and the kinds 3 and 4 only.

Codes: 1 refused, 2 unreachable, 3 timeout, 4 denied, 5 quota, 6 limit,
7 aborted, 8 link lost.

## Rules

- A direction of a stream may have as many bytes under way as the receiver's
  HELLO said, plus its WINDOW frames. They are sent when half of the window has
  been passed on. Datagrams and queries have no window and may be dropped.
- A stream is over with both FINs or one RESET. Frames for a stream that is gone
  are ignored; frames with impossible contents end the session.
- Nothing is sent without a reason: no keepalives, POLICY only together with
  other traffic.
- When the channel breaks, all streams are over; there is no resumption.
