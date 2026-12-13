<p align="center"><img src="docs/assets/header.svg" alt="Monochrome television test card of qvnusbdvb" width="100%"></p>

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

qvnusbdvb runs the Linux drivers of USB DVB tuners as a program on macOS, over libusb, with no kernel extension. It binds the first tuner a driver claims and serves it on a local Unix socket: a client tunes it with JSON lines and reads the MPEG transport stream from a second connection. [qvntuner](https://github.com/quventv/qvntunerlib) is that client. The repository is `qvnusbdvblib` and the program it builds is `qvnusbdvb`.

Linux has these drivers in its kernel, so the program is for macOS. The transport, the firmware folder and the socket server do not depend on the system and build and run under test on Linux; the drivers build on macOS only.

## Status

| Area | State |
|---|---|
| Drivers | The DVB USB drivers of Linux 7.3.8 are built into the program, except `cx231xx`. Every family compiles, links and claims its identifiers; the tests check one device of each. |
| Hardware | One device has been tried: the Hauppauge WinTV-soloHD (`2040:8268`, Si2168-D60 and Si2157) on Apple silicon, which probes, loads its firmware, locks DVB-T and delivers the stream. [qvntuner](https://github.com/quventv/qvntunerlib) found 205 services on 10 multiplexes through it. Version 0.3.2 locked, streamed for five minutes and came back after the stick was unplugged and plugged in again. |
| Not tried on air | DVB-T2 and DVB-C reception, any other tuner, a capture of more than a few minutes. DVB-C and DVB-T2 are covered by the tests on a simulated device. |
| Removal | Pulling the stick out, idle or during reception, is reported as a removal. A run started with `--child` then ends with status 0. |
| Platforms | macOS 14 and later is the target of the distribution build. The measurements are from an Apple silicon Mac. An Intel build is made under Rosetta and its portable tests pass there; no tuner has been tried with it. |

The measurements, the board and what macOS needed are in [docs/macos-feasibility.md](docs/macos-feasibility.md).

## Requirements

- CMake 3.31 or later, Ninja, pkg-config and Python 3.
- libusb 1.0.30 or later, found through pkg-config.
- A compiler for C++23 and for C23; the imported Linux code builds as C11. The build was measured with Apple clang 21.0.0, and the configuration stops with a C compiler that is not Clang.

On macOS, `brew install cmake ninja pkgconf libusb` provides them. Configuration downloads Linux 7.3.8, webcamd at a pinned commit and nlohmann/json 3.12.0 into the build folder; nothing else is fetched.

## Build and test

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

| Option | Default | Effect |
|---|---|---|
| `QVN_SANITIZE` | empty | `address,undefined` or `thread` for every target. The thread sanitizer leaves the drivers out, since the kernel shim has its own locking. |
| `QVN_STATIC_LIBUSB` | `OFF` | Links libusb into the program, so that it travels as one file. |
| `QVN_DRIVER_DEBUG` | `OFF` | Compiles in the debug messages of the drivers, written at `--log debug`. |

Off macOS the configuration stops after the portable part and says so. [docs/tests.md](docs/tests.md) lists what each suite proves and where it runs.

## Commands

```text
qvnusbdvb probe   [--json] [--firmware <existing folder>] [--log trace|debug|info|warn|error]
qvnusbdvb devices [--log <level>]
qvnusbdvb serve   --socket <path> [--device <bus>:<address>] [--firmware <existing folder>] [--child <parent pid>] [--log <level>]
qvnusbdvb watch   --json [--child <parent pid>] [--log <level>]
qvnusbdvb --version
```

| Command | What it does |
|---|---|
| `probe` | Lists the attached USB devices a hosted driver claims, then how many devices it saw and claimed. With `--json` it writes one line of JSON that also gives where each device is plugged in. |
| `devices` | Lists, with nothing attached, every identifier the hosted drivers list and the driver of each. |
| `--version` | Writes `qvnusbdvb <version>`, the version of the project, and ends with 0; it opens no device. |
| `serve` | Binds the first claimed device, or the one `--device` names, and serves its tuner on the socket until `SIGINT` or `SIGTERM`. It follows a device that loads its firmware and appears again, at the same bus and ports when `--device` named it. |
| `watch` | Writes one line of JSON for each claimed device that is attached, then `{"event":"ready"}`, then one for each claimed device that arrives or leaves, until `SIGINT` or `SIGTERM` or, with `--child`, until that process ends. |

`--log` defaults to `warn`; one warning or error is written at most five times a minute, and the next time it comes it says how many times it was held back. `--firmware` names the folder the drivers read firmware from and must exist. With `--child`, `serve` also ends once the process with that identifier ends or the device is gone and its client has been told, so that no driver outlives its supervisor holding the device; it also ends, writing an error, when that process cannot be watched.

`serve` writes one line to standard output, `serving <tuner> on <path>`, once clients can connect. A program that starts it reads that line and the exit status, and nothing else.

| Exit status | Meaning |
|---|---|
| 0 | Ended on request, or `probe` claimed at least one device. |
| 2 | The command line was refused, or USB or the socket failed. |
| 4 | No device a driver claims is attached, or none at the bus and address `--device` names. |
| 5 | A claimed device cannot be used. |

```sh
build/qvnusbdvb devices
build/qvnusbdvb probe
build/qvnusbdvb probe --json
build/qvnusbdvb serve --socket /tmp/qvnusbdvb.sock --firmware <folder>
build/qvnusbdvb serve --socket /tmp/qvnusbdvb.sock --device 2:5
build/qvnusbdvb watch --json
```

### Naming a device and watching for it

`probe --json` writes one line and nothing else on standard output, and ends with the status of the text form, 0 or 4:

```json
{"seen":9,"devices":[{"vendor":"2040","product":"8268","bus":2,"address":5,"port_path":[1,3],"serial":null,"driver":"em28xx"}]}
```

`vendor` and `product` are four lowercase hexadecimal digits. `bus` and `address` are what `serve --device <bus>:<address>` takes. `address` changes each time the device is plugged in or loads its firmware; `port_path`, the ports from the root hub to the device, does not, so a program tells a device that came back from another by it. `serial` is the serial number string of the device, or `null` where it has none or where another process holds it open: the program opens each claimed device for an instant to read it. The text of `probe` is not part of the contract; the line of `--json` is.

`serve --device` binds the claimed device at that bus and address and refuses with status 4 when there is none. A device that loads its firmware and appears again is followed only where it sat, at the same bus and ports, and never replaced by another attached device.

`watch --json` writes one line for each claimed device attached, each of `probe --json`'s members of a device with `"event":"arrived"` added, then `{"event":"ready"}` once the list is told, then a line for each claimed device that arrives (`"event":"arrived"`) or leaves (`"event":"left"`). A `left` line repeats what its `arrived` line said, serial included, since a device that has gone cannot be read. A program that starts it reads the lines and the exit status, 0 when it ended as asked and 2 when the system cannot report devices coming and going. `watch` tells a program that a removed tuner is back without running `probe` every few seconds; `serve` does not notice that itself, so the program starts it again.

## The socket

One process serves one tuner, to one control connection and one stream connection at a time. Each connection opens with a JSON line that names the protocol (2 or 3) and the role, `control` or `stream`; protocol 1 is refused. The control connection takes `info`, `status`, `tune` and `stop` and reports state changes as events. The stream connection carries the transport stream and nothing else. The socket file is created with mode `0600`. The whole contract is in [docs/bridge-protocol.md](docs/bridge-protocol.md).

## Firmware

The repository contains no firmware and the program downloads none. It reads firmware from the folder `--firmware` names and nowhere else, so a driver that needs a file the folder lacks fails to start the demodulator. The Si2168 of the tried stick asks for `dvb-demod-si2168-{a20,a30,b40,d60}-01.fw`. The Linux firmware package does not ship these files; [LibreELEC/dvb-firmware](https://github.com/LibreELEC/dvb-firmware) collects them and states no licence.

## Hosted drivers

`cmake/generate-drivers.py` reads the Kconfig files and Makefiles of the pinned Linux tree at configuration time and selects every DVB USB driver with the demodulators and tuners it uses: the `dvb-usb` and `dvb-usb-v2` families, `em28xx`, `au0828`, `as102`, `b2c2`, `siano` and the `ttusb` devices. `cx231xx` is left out, as are remote controls, analog video, audio capture and software defined radio. The Linux sources are used unchanged; a userspace kernel shim from webcamd provides threads, timers, device files and the I2C core, and `compat` and one patch of webcamd cover what Darwin lacks. [docs/macos-feasibility.md](docs/macos-feasibility.md) lists each change.

## Distribution build

```sh
bash cmake/build-macos.sh <revision> <empty folder>
```

builds one file in `<folder>/driver` for the architecture of the machine, with libusb 1.0.30 built from its release and linked in, for macOS 14 or the system `MACOSX_DEPLOYMENT_TARGET` names. It runs the tests, strips the program, refuses one built for another architecture or one that names a library outside the system, and writes beside it the licence, the notice of webcamd, the licence of libusb and `qvnusbdvb-source.tar.gz`, which holds this repository at the revision, the upstream sources compiled with it and the libusb release. Signing is left to the program that packages it.

## Layout

```text
src/kernel       glue between the Linux drivers and the program
src/usb          USB access through libusb
src/bridge       the socket server
src/firmware     the firmware folder
src/main.cpp     the commands
include          the interface between the glue and the program
compat           headers that build the Linux sources outside the kernel
patches          the patch of webcamd
cmake            driver selection, pinned sources, the distribution build
tests            the suites, the simulated device and the architecture checks
docs             the protocol, the feasibility study and the tests
```

## Licence

GPL-2.0-only, because the drivers come from the Linux kernel; see [LICENSE](LICENSE). The parts taken from webcamd keep their own notice in [LICENSES](LICENSES). Quven Technologies S.R.L., info@quven.tv.
