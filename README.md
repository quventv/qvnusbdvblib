<p><img src="docs/assets/header.svg" alt="Monochrome television test card of qvnusbdvb" width="100%"></p>

# qvnusbdvb

[![CI](https://img.shields.io/github/actions/workflow/status/quventv/qvnusbdvblib/ci.yml?label=CI&logo=github)](https://github.com/quventv/qvnusbdvblib/actions/workflows/ci.yml)
[![Release](https://img.shields.io/github/v/release/quventv/qvnusbdvblib?label=release)](https://github.com/quventv/qvnusbdvblib/releases)
[![Licence](https://img.shields.io/github/license/quventv/qvnusbdvblib?label=licence)](LICENSE)
![C23](https://img.shields.io/badge/C-23-A8B9CC?logo=c&logoColor=black)
![C++23](https://img.shields.io/badge/C%2B%2B-23-00599C?logo=cplusplus&logoColor=white)
![CMake 3.31+](https://img.shields.io/badge/CMake-3.31%2B-064F8C?logo=cmake&logoColor=white)
![libusb 1.0.30+](https://img.shields.io/badge/libusb-1.0.30%2B-555555)
![macOS](https://img.shields.io/badge/platform-macOS-000000?logo=apple&logoColor=white)
![Experimental](https://img.shields.io/badge/status-experimental-orange)
![Last commit](https://img.shields.io/github/last-commit/quventv/qvnusbdvblib)

The Linux drivers of USB DVB tuners, running on macOS as one program over libusb, without a kernel extension. It serves one tuner on a local Unix socket, where a client tunes it with JSON lines and reads the MPEG transport stream. [qvntuner](https://github.com/quventv/qvntunerlib) is such a client.

- [Get started](#get-started)
- [Use it](#use-it)
- [Commands](#commands)
- [Hardware](#hardware)

## Get started

You need macOS 14 or later, the Xcode command line tools and [Homebrew](https://brew.sh).

```sh
brew install cmake ninja pkgconf libusb
git clone https://github.com/quventv/qvnusbdvblib
cd qvnusbdvblib
cmake -S . -B build -G Ninja
cmake --build build
```

The configuration downloads Linux 7.3.8, webcamd and nlohmann/json at pinned versions.

Put the firmware of your demodulator in a folder, here `firmware`; the repository ships none. The WinTV-soloHD needs `dvb-demod-si2168-{a20,a30,b40,d60}-01.fw`, found in [LibreELEC/dvb-firmware](https://github.com/LibreELEC/dvb-firmware), which states no licence.

Plug in the tuner and check that a driver claims it:

```sh
./build/qvnusbdvb probe
```

```text
2040:8268 is claimed by em28xx
USB devices seen: 9, claimed: 1
```

## Use it

Serve the tuner:

```sh
./build/qvnusbdvb serve --socket /tmp/qvn.sock --firmware ./firmware
```

```text
serving Silicon Labs Si2168 on /tmp/qvn.sock
```

### From Python

This client asks what the tuner is and tunes a DVB-T carrier. Change the frequency to one received where you are.

```python
import json
import socket

control = socket.socket(socket.AF_UNIX)
control.connect("/tmp/qvn.sock")
lines = control.makefile("rw")

def send(message):
    lines.write(json.dumps(message) + "\n")
    lines.flush()
    print(lines.readline(), end="")

send({"protocol": 3, "role": "control"})
send({"id": 1, "command": "info"})
send({"id": 2, "command": "tune", "delivery_system": "DVBT",
      "frequency_hz": 474000000, "bandwidth_hz": 8000000})
print(lines.readline(), end="")  # the lock arrives as an event
```

Each reply is one line; the second is wrapped here:

```json
{"ok":true,"protocol":3,"server":"qvnusbdvb"}
{"capabilities":{"driver":"em28xx","fec_auto":true,
   "frequency_hz":{"max":870000000,"min":48000000},"multiple_plp":true,
   "symbol_rate":{"max":7200000,"min":1000000},
   "usb":{"bus":2,"port_path":[1,3],"product":"8268","serial":null,"vendor":"2040"}},
 "delivery_systems":["DVBT","DVBT2","DVBC"],"id":1,
 "name":"Silicon Labs Si2168","ok":true,"state":"idle"}
{"id":2,"ok":true}
{"event":"state","state":"locked"}
```

A second connection with `"role":"stream"` carries the transport stream. The [bridge protocol](docs/bridge-protocol.md) describes every request, reply and event.

### With qvntuner

[qvntuner](https://github.com/quventv/qvntunerlib) scans the channels, serves them over HTTP and builds the guide:

```sh
qvntuner --backend usbhost --device /tmp/qvn.sock --data ./tuner-data
```

```text
[info] server.native: The native interface listens on port 5005.
[info] server.hdhomerun: The HDHomeRun frontend listens on port 5004.
```

## Commands

| Command | Does |
|---|---|
| `probe [--json] [--firmware <folder>]` | Lists the attached devices a driver claims |
| `devices` | Lists the supported USB identifiers |
| `serve --socket <path> [--device <bus>:<address>] [--firmware <folder>] [--child <pid>]` | Serves the first claimed device, or `--device`, until `SIGINT` or `SIGTERM` |
| `watch --json [--child <pid>]` | Reports claimed devices as they arrive and leave |
| `--version` | Prints the version |

Each command takes `--log trace|debug|info|warn|error` (`warn` by default). `--child <pid>` ends the program when that process ends or, for `serve`, when the device is gone.

```sh
./build/qvnusbdvb probe --json
```

```json
{"devices":[{"address":5,"bus":2,"driver":"em28xx","port_path":[1,3],
             "product":"8268","serial":null,"vendor":"2040"}],"seen":9}
```

```sh
./build/qvnusbdvb watch --json
```

```json
{"address":5,"bus":2,"driver":"em28xx","event":"arrived",
 "port_path":[1,3],"product":"8268","serial":null,"vendor":"2040"}
{"event":"ready"}
{"address":5,"bus":2,"driver":"em28xx","event":"left",
 "port_path":[1,3],"product":"8268","serial":null,"vendor":"2040"}
```

`--device` takes `bus` and `address` from these lines. `address` changes at each replug, `port_path` does not.

| Exit status | Meaning |
|---|---|
| 0 | Ended on request, or `probe` claimed a device |
| 2 | Invalid command line, or USB or socket failure |
| 4 | No supported device, or none at `--device` |
| 5 | The device cannot be used |

## Hardware

The program holds every DVB USB driver of Linux 7.3.8 except `cx231xx`, with their demodulators and tuners. The tests check that one device of each family is claimed.

Only the Hauppauge WinTV-soloHD (`2040:8268`) has been used with an antenna, on Apple silicon:

| Verified | Not tried |
|---|---|
| Lock and stream on DVB-T | DVB-T2 and DVB-C on air |
| Unplugging and plugging back | Any other device |
| Scan of 205 services through qvntuner | Two tuners at once, captures longer than a few minutes, an Intel Mac with a tuner |

## Build options and packaging

| Option | Effect |
|---|---|
| `QVN_STATIC_LIBUSB` | Link libusb into the program |
| `QVN_DRIVER_DEBUG` | Driver debug messages at `--log debug` |
| `QVN_SANITIZE` | `address,undefined` or `thread` (the latter leaves out the drivers) |

Run the tests with `ctest --test-dir build --output-on-failure`. On Linux only the portable part builds.

```sh
bash cmake/build-macos.sh <revision> <empty folder>
```

Run from a clean checkout of the revision, this builds one program for the machine's architecture, with libusb linked in, plus the licences and the corresponding source, in `<empty folder>/driver`. Signing is left to whoever packages it.

## Licence

GPL-2.0-only, since the drivers come from the Linux kernel ([LICENSE](LICENSE)). The parts from webcamd keep their notice in [LICENSES](LICENSES). Changes are listed in the [CHANGELOG](CHANGELOG.md). Quven Technologies S.R.L., info@quven.tv.
