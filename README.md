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

The Linux drivers of USB DVB tuners, running on macOS as one program over libusb, without a kernel extension. It serves one tuner on a local Unix socket: a client tunes it with JSON lines and reads the MPEG transport stream. [qvntuner](https://github.com/quventv/qvntunerlib) is such a client.

## Hardware

The program holds every DVB USB driver of Linux 7.3.8 except `cx231xx`, with their demodulators and tuners. The tests check that one device of each family is claimed.

Only the Hauppauge WinTV-soloHD (`2040:8268`) has been used with an antenna, on Apple silicon:

| Verified | Not tried |
|---|---|
| Lock and stream on DVB-T | DVB-T2 and DVB-C on air |
| Unplugging and plugging back | Any other device |
| Scan of 205 services through qvntuner | Two tuners at once, captures longer than a few minutes, an Intel Mac with a tuner |

## Requirements

macOS 14 or later, CMake 3.31, Ninja, pkg-config, Python 3, libusb 1.0.30 or later and Clang.

```sh
brew install cmake ninja pkgconf libusb
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

The configuration downloads Linux 7.3.8, webcamd and nlohmann/json at pinned versions. On Linux only the portable part builds.

| Option | Effect |
|---|---|
| `QVN_STATIC_LIBUSB` | Link libusb into the program |
| `QVN_DRIVER_DEBUG` | Driver debug messages at `--log debug` |
| `QVN_SANITIZE` | `address,undefined` or `thread` (the latter leaves out the drivers) |

## Firmware

The repository ships no firmware. Point `--firmware` at a folder holding the files of your demodulator. The WinTV-soloHD needs `dvb-demod-si2168-{a20,a30,b40,d60}-01.fw`, found in [LibreELEC/dvb-firmware](https://github.com/LibreELEC/dvb-firmware), which states no licence.

## Commands

```text
qvnusbdvb probe   [--json] [--firmware <folder>] [--log trace|debug|info|warn|error]
qvnusbdvb devices [--log <level>]
qvnusbdvb serve   --socket <path> [--device <bus>:<address>] [--firmware <folder>] [--child <pid>] [--log <level>]
qvnusbdvb watch   --json [--child <pid>] [--log <level>]
qvnusbdvb --version
```

| Command | Does |
|---|---|
| `probe` | Lists the attached devices a driver claims |
| `devices` | Lists the supported USB identifiers |
| `serve` | Serves the first claimed device, or `--device`, until `SIGINT` or `SIGTERM`. Prints `serving <tuner> on <path>` when ready |
| `watch` | Prints a JSON line per claimed device, `{"event":"ready"}`, then each arrival and removal |

| Exit status | Meaning |
|---|---|
| 0 | Ended on request, or `probe` claimed a device |
| 2 | Invalid command line, or USB or socket failure |
| 4 | No supported device, or none at `--device` |
| 5 | The device cannot be used |

`--child <pid>` ends the program when that process ends or, for `serve`, when the device is gone. `--log` defaults to `warn`.

`probe --json` prints one line:

```json
{"seen":9,"devices":[{"vendor":"2040","product":"8268","bus":2,"address":5,"port_path":[1,3],"serial":null,"driver":"em28xx"}]}
```

`--device` takes `bus` and `address`. `address` changes at each replug, `port_path` does not. The lines of `watch` carry the same members and `event`: `arrived` or `left`.

## Socket protocol

The control connection takes `info`, `status`, `tune` and `stop` and reports state changes. A second connection carries the stream. The socket file has mode `0600`. Full contract: [bridge protocol](docs/bridge-protocol.md).

## Packaging

```sh
bash cmake/build-macos.sh <revision> <empty folder>
```

It builds one program for the machine's architecture, with libusb linked in, plus the licences and the corresponding source. Signing is left to whoever packages it.

## Licence

GPL-2.0-only, since the drivers come from the Linux kernel ([LICENSE](LICENSE)). The parts from webcamd keep their notice in [LICENSES](LICENSES). Changes: [CHANGELOG](CHANGELOG.md). Quven Technologies S.R.L., info@quven.tv.
