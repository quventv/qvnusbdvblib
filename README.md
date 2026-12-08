# qvnusbdvb

[![CI](https://github.com/quventv/qvnusbdvb/actions/workflows/ci.yml/badge.svg)](https://github.com/quventv/qvnusbdvb/actions/workflows/ci.yml)
[![Licence: GPL-2.0-only](https://img.shields.io/badge/licence-GPL--2.0--only-blue)](LICENSE)

qvnusbdvb runs the Linux drivers of USB TV tuners as an ordinary program over libusb, for computers whose system has no driver for them. macOS comes first. The transport stream reaches [qvntuner](https://github.com/quventv/qvntunerlib) through a local socket.

> [!IMPORTANT]
> Early work. The driver of one stick, the Hauppauge WinTV-soloHD (`2040:8268`), probes, tunes and delivers a stream against a simulated device. It has not been tried on hardware.

## Building

CMake, Ninja and libusb are required. On macOS, `brew install ninja pkgconf libusb` provides the last two.

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

The configuration step downloads Linux, webcamd and nlohmann/json at fixed versions into the build folder. `-DQVN_SANITIZE=address,undefined` or `thread` builds with sanitizers; the thread sanitizer leaves the drivers out.

## Usage

```sh
build/qvnusbdvb probe
build/qvnusbdvb serve --socket /tmp/qvnusbdvb.sock --firmware <folder>
```

The repository contains no tuner firmware.

## Documentation

| Document | Content |
|---|---|
| [docs/macos-feasibility.md](docs/macos-feasibility.md) | What builds and runs today, and what is missing |
| [docs/bridge-protocol.md](docs/bridge-protocol.md) | Protocol a client speaks on the socket |

## Source layout

```text
src/kernel        glue between the Linux driver and the program
src/usb           USB access through libusb
src/bridge        local socket server
src/firmware      firmware loading
compat            userspace kernel shim
tests             driver, transport, firmware and server tests
```

## Licence

GPL-2.0-only, because the drivers come from the Linux kernel; see `LICENSE`. The parts taken from webcamd keep their own notice in `LICENSES`.

Quven Technologies S.R.L., info@quven.tv
