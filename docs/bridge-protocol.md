# Bridge protocol, version 3

The contract between `qvnusbdvb serve` and its client. The server speaks versions 2 and 3 and answers each client as its version did. Version 3 adds DVB-C, `capabilities`, `quality_percent` and `carrier`.

## Socket

A Unix domain stream socket, named by `--socket` (up to 103 bytes, in an existing folder), created with mode `0600`. A stale socket is replaced, any other file at the path is refused, and `<path>.lock` keeps a second server out. `serving <tuner> on <path>` is printed once it listens. The command line and the exit statuses are in the [README](../README.md#commands).

## Connections

One server, one tuner, one control and one stream connection at a time. Control messages are UTF-8 JSON objects, one per line, at most 4096 bytes. Every connection opens with:

```json
{"protocol":3,"role":"control"}
```

`role` is `control` or `stream`. The reply is `{"ok":true,"protocol":3,"server":"qvnusbdvb"}`, or `{"ok":false,"error":"<code>","protocol":3}` followed by a close:

| Code | Meaning |
|---|---|
| `message.malformed` | Not a JSON object |
| `protocol.unsupported` | Missing or not 2 or 3 |
| `role.unknown` | Unknown role |
| `control.busy` | Already served. Carries `name` and `delivery_systems` |
| `stream.busy` | Already served |
| `stream.no_control` | Open the control connection first |
| `message.too_large` | Line over 4096 bytes (no `protocol` member) |

A connection that has not opened within 5 seconds is closed, and at most four wait for their opening.

## Requests

Requests are answered in order. `id` (a non-negative integer) is echoed. Replies have `ok`, refusals also `error`. Events have `event` and no `ok`.

| Request | Reply |
|---|---|
| `{"command":"info"}` | `name`, `delivery_systems` (`DVBT`, `DVBT2`, `DVBC`), `state`, `capabilities` |
| `{"command":"status"}` | `state`, `stream_bytes`, `discarded_bytes`, `overflows`, and while tuned `strength_mdbm`, `cnr_mdb`, `quality_percent`, `carrier` |
| `{"command":"tune",...}` | |
| `{"command":"stop"}` | |

| Status field | Meaning |
|---|---|
| `strength_mdbm`, `cnr_mdb` | Strength in thousandths of dBm, carrier to noise in thousandths of dB; absent when unknown |
| `quality_percent` | Blocks without error since the previous `status`, 0 to 100 |
| `carrier` | The demodulator sees a carrier, locked or not |
| `stream_bytes`, `discarded_bytes`, `overflows` | Counted since the control connection opened |

`capabilities`:

```json
{"usb":{"vendor":"2040","product":"8268","bus":2,"port_path":[1,3],"serial":null},"driver":"em28xx",
 "frequency_hz":{"min":48000000,"max":870000000},"symbol_rate":{"min":1000000,"max":7200000},
 "multiple_plp":true,"fec_auto":true}
```

Unknown members are `null`. Identify a device by vendor, product and serial number, or by `bus` and `port_path` when it has no serial. The serial number travels only on this socket.

## tune

```json
{"id":7,"command":"tune","delivery_system":"DVBT2","frequency_hz":498000000,"bandwidth_hz":8000000,"plp":0}
{"id":8,"command":"tune","delivery_system":"DVBC","frequency_hz":114000000,"symbol_rate":6900000}
```

| Field | Values |
|---|---|
| `delivery_system` | One of `delivery_systems` |
| `frequency_hz` | 42000000 to 1002000000 |
| `bandwidth_hz` | DVB-T and T2: 1712000, 5000000, 6000000, 7000000, 8000000 or 10000000 |
| `symbol_rate` | DVB-C: 100000 to 12000000 |
| `plp` | Optional, DVB-T2: 0 to 255 |

DVB-T and DVB-T2 need `delivery_system`, `frequency_hz` and `bandwidth_hz`; DVB-C needs `delivery_system`, `frequency_hz` and `symbol_rate`. A field of another system and an unknown field are refused. Success only means the request was accepted, and reception is reported by events. A new `tune` retunes and keeps no `plp`.

| Error | Meaning |
|---|---|
| `request.invalid` | `field` names it; the running tune is unchanged |
| `tune.failed` | The driver refused; state `failed` |
| `device.removed` | The tuner is gone |
| `command.unknown` | Not one of the four commands |
| `message.malformed`, `message.too_large` | As above |

## States and events

| `state` | Meaning |
|---|---|
| `idle` | Not tuned |
| `tuning` | No lock yet |
| `locked` | Packets flow |
| `no_signal` | No lock for 10 s; it may still lock |
| `failed` | The demodulator or the stream failed |
| `removed` | The device is gone until `serve` restarts |

Changes are announced as `{"event":"state","state":"locked"}`, except those a reply already states. A lost lock reports `tuning`, then `no_signal`.

`{"event":"stream.closed","reason":"<r>"}` closes the stream. The reason is `slow_consumer` (over 4 MiB unread, about a second of DVB-T2), `unexpected_data` (the client wrote on it) or `client_left`.

## Stream

After the reply line the connection carries the whole multiplex as 188-byte packets starting with `0x47`, without framing. Bytes after the reply in the same read are stream already, and a read can cut a packet. Read continuously and never write or shut down the sending side. A closed slow connection may be reopened.

`stop` and `tune` drop what the driver holds, not bytes already queued. For a clean channel change close the stream connection, send `tune` and open a new one.

Closing the control connection stops the tuner and closes the stream. More than 64 KiB of unread replies closes it.

PID filtering, several tuners or clients and the return of a removed device are outside this protocol; use `watch --json` to see it return.
