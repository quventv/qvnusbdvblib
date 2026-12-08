# Bridge protocol, version 2

The contract between `qvnusbdvb serve` and the program that reads the tuner. The process takes every
decision; the client asks and reads.

Version 2 added `plp`. The server speaks this version alone and refuses version 1.

## Transport

A Unix domain stream socket. There is no default path: whoever starts the process names it.

```
qvnusbdvb serve --socket <path> [--firmware <folder>] [--log trace|debug|info|warn|error]
```

| Point | Behaviour |
|---|---|
| Path | at most 103 bytes on macOS; its folder must exist |
| Access | the socket file is created with mode `0600` |
| Readiness | `serving <tuner> on <path>` is written to standard output once the socket listens |
| Leftover socket | replaced when nobody listens on it; any other file at the path is refused |
| Lock | `<path>.lock`, held while a server lives and left behind; a second server on the same path is refused |
| End | `SIGINT` or `SIGTERM`; the socket file is removed |
| Exit status | 0 ended on request, 2 command line, USB or socket failure, 4 no supported tuner, 5 tuner unusable |
| `--child <pid>` | the driver of a supervising program: it ends, with status 0, once that process ends or once the device is gone and its client has been told |

One process serves one tuner. There is a server for macOS only: the protocol has no Windows transport, and
on Linux the kernel drivers are used directly.

## Connections

A client opens two connections to the same path: first `control`, then `stream`. One of each is served at
a time.

Control messages are UTF-8 JSON objects, one per line, ended by `\n`, at most 4096 bytes with the
newline. The first line of every connection is the opening:

```
{"protocol":2,"role":"control"}
{"protocol":2,"role":"stream"}
```

Accepted:

```
{"ok":true,"protocol":2,"server":"qvnusbdvb"}
```

Refused, after which the server closes the connection. `protocol` states the version the server speaks:

```
{"ok":false,"error":"protocol.unsupported","protocol":2}
```

| Opening error | Meaning |
|---|---|
| `message.malformed` | the line is not a JSON object |
| `protocol.unsupported` | `protocol` is missing or is not 2 |
| `role.unknown` | `role` is neither `control` nor `stream` |
| `control.busy` | a control connection is already served; the reply also carries `name` and `delivery_systems` |
| `stream.busy` | a stream connection is already served |
| `stream.no_control` | no control connection is open |
| `message.too_large` | the line passed 4096 bytes (this reply carries no `protocol`) |

A connection that has not sent its opening within five seconds is closed without a reply. At most four
connections may be waiting to send one; further ones are closed at once.

## Requests

Requests go on the control connection and are answered in order. A request may carry `id`, a
non-negative integer, which the reply repeats. Every reply has `ok`; a refused one has `error`. Events
also arrive on this connection, between replies; they have `event` and never `ok`.

| Request | Fields of a successful reply |
|---|---|
| `{"command":"info"}` | `name` (string), `delivery_systems` (those the tuner receives, of `"DVBT"` and `"DVBT2"`), `state` |
| `{"command":"status"}` | `state`, `stream_bytes`, `discarded_bytes`, `overflows`; while tuned also `strength_mdbm` and `cnr_mdb` |
| `{"command":"tune",...}` | none |
| `{"command":"stop"}` | none |

`strength_mdbm` is the signal strength in thousandths of a dBm and `cnr_mdb` the carrier to noise ratio in
thousandths of a dB, both integers. Each is present only while the driver states it in decibels, so a client
treats an absent one as unknown.

The counters belong to the control connection: they start at zero when it opens and are not reset by
`tune`. `stream_bytes` counts what was queued for the stream connection, `discarded_bytes` what arrived
with no stream connection open, `overflows` the times the driver dropped data that was not read in time.

### tune

```
{"id":7,"command":"tune","delivery_system":"DVBT2","frequency_hz":498000000,"bandwidth_hz":8000000,"plp":0}
```

| Field | Values |
|---|---|
| `delivery_system` | one of `delivery_systems` |
| `frequency_hz` | integer, 42000000 to 1002000000 |
| `bandwidth_hz` | integer: 1712000, 5000000, 6000000, 7000000, 8000000 or 10000000 |
| `plp` | optional, DVB-T2 only: integer 0 to 255; absent leaves the choice to the demodulator |

All are required except `plp`. Any other field, apart from `id` and `command`, is refused by name. A successful reply
means the request was accepted, and reception is reported later by events. A `tune` while tuned retunes.
A pipe is never carried over from one `tune` to the next.

| Request error | Meaning |
|---|---|
| `request.invalid` | `field` names the wrong field; a running tune is left as it was |
| `tune.failed` | the driver refused; the state is `failed` and a new `tune` may be tried |
| `device.removed` | the tuner is gone |
| `command.unknown` | `command` is missing or not one of the four |
| `message.malformed` | the line is not a JSON object |
| `message.too_large` | the line passed 4096 bytes; the server closes the connection |

## States and events

| `state` | Meaning |
|---|---|
| `idle` | not tuned |
| `tuning` | tuned, no lock yet |
| `locked` | the demodulator has locked and packets flow |
| `no_signal` | ten seconds without a lock; the server keeps listening and may still report `locked` |
| `failed` | the demodulator did not start within ten seconds, its status failed for two seconds on end, or the stream could not be read; the stream is stopped |
| `removed` | the device is gone; it stays so until the process is started again |

The server announces the changes it makes on its own:

```
{"event":"state","state":"locked"}
```

with `locked`, `tuning` (a lock was lost; `no_signal` follows after ten seconds without a new one),
`no_signal`, `failed` or `removed`. What a reply already tells (`tune`, `stop`) is not announced. Events
read before the reply to a `tune` belong to the tune before it. A removal is announced while the tuner is
idle too; on a system without a removal notice it is found by the next transfer.

```
{"event":"stream.closed","reason":"slow_consumer"}
```

| `reason` | The server closed the stream connection because |
|---|---|
| `slow_consumer` | more than 4 MiB were waiting to be read |
| `unexpected_data` | the client sent bytes after the opening line |
| `client_left` | the client closed or half-closed it |

The event also follows a close the client made itself, and may arrive after later replies.

## The stream

After the reply line the stream connection carries the MPEG transport stream of the whole multiplex and
nothing else: no framing, no lengths, no markers. Packets may arrive before the `locked` event is read.
Packets are 188 bytes starting with `0x47`. A read of the socket can cut one anywhere, so the client
joins the pieces and finds the packet boundaries by `0x47`. The bytes that follow the reply line in the
same read are already stream.

The client must read continuously. At the rates of DVB-T2 the 4 MiB allowance is about one second.
Closing a slow connection does not stop the tuner; the client may open a new stream connection, and the
data in between is lost. The client never writes on this connection after the opening and does not shut
down its sending side.

`stop` and `tune` discard what the driver still held. Bytes already queued for the socket will arrive
all the same. To start a channel with its own packets only, close the stream connection, send `tune`, and
open a new stream connection after the reply.

## Ending

Closing the control connection stops the tuner and closes the stream connection. A control connection
that leaves more than 64 KiB of replies unread is closed.

## Not in version 2

A quality percentage, PID filtering, more than one tuner or client, and noticing that a removed
device has come back.
