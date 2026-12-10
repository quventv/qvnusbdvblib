<p align="center"><img src="docs/assets/header.svg" alt="Monochrome television test card of qvnusbdvb" width="100%"></p>

# qvnusbdvb

[![CI](https://img.shields.io/github/actions/workflow/status/quventv/qvnusbdvblib/ci.yml?label=CI&logo=github)](https://github.com/quventv/qvnusbdvblib/actions/workflows/ci.yml)
[![Licence](https://img.shields.io/github/license/quventv/qvnusbdvblib?label=licence)](LICENSE)
![C23](https://img.shields.io/badge/C-23-A8B9CC?logo=c&logoColor=black)
![C++26](https://img.shields.io/badge/C%2B%2B-26%20%7C%2023-00599C?logo=cplusplus&logoColor=white)
![CMake 3.31+](https://img.shields.io/badge/CMake-3.31%2B-064F8C?logo=cmake&logoColor=white)
![libusb 1.0.30+](https://img.shields.io/badge/libusb-1.0.30%2B-555555)
![macOS](https://img.shields.io/badge/platform-macOS-000000?logo=apple&logoColor=white)
![Experimental](https://img.shields.io/badge/status-experimental-orange)
![Last commit](https://img.shields.io/github/last-commit/quventv/qvnusbdvblib)

qvnusbdvb runs the Linux drivers of USB TV tuners as an ordinary program over libusb, for computers whose system has no driver for them. macOS comes first. The repository is `qvnusbdvblib` and the program it builds is `qvnusbdvb`. The transport stream reaches [qvntuner](https://github.com/quventv/qvntunerlib) through a local socket.

> [!IMPORTANT]
> Early work. The program hosts the DVB USB drivers of Linux 7.3.8, but only one stick has been tried on hardware: the Hauppauge WinTV-soloHD (`2040:8268`), which probes, tunes and delivers a DVB-T stream on Apple silicon ([measurements](docs/macos-feasibility.md#on-the-hardware)). Pulling that stick out, idle and during reception, is reported as a removal and ends a run started with `--child`. DVB-T2 reception has not been tried.

## Building

CMake 3.31 or later, Ninja, pkg-config, Python 3 and libusb 1.0.30 or later are required. On macOS, `brew install cmake ninja pkgconf libusb` provides them.

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

The configuration step downloads Linux, webcamd and nlohmann/json at fixed versions into the build folder. The C files of the project build as C23 and the imported Linux code stays C11; `-DQVN_OWN_C_STANDARD=` with no value builds the project's own files as C11 too. `-DQVN_SANITIZE=address,undefined` or `thread` builds with sanitizers; the thread sanitizer leaves the drivers out.

## Usage

```sh
build/qvnusbdvb devices
build/qvnusbdvb probe
build/qvnusbdvb serve --socket /tmp/qvnusbdvb.sock --firmware <folder>
```

`devices` lists, with nothing attached, the USB identifiers the hosted drivers list and the driver of each; `probe` lists the attached devices a driver claims.

`bash cmake/build-macos.sh <revision> <empty folder>` builds the program as one file with libusb inside,
beside its licence and corresponding source, for a package that distributes it.

The repository contains no tuner firmware.

## Hosted drivers

`cmake/generate-drivers.py` reads the Kconfig files and Makefiles of the pinned Linux tree at configuration time and selects every DVB USB driver with the demodulators and tuners it uses: the `dvb-usb` and `dvb-usb-v2` families, `em28xx`, `au0828`, `as102`, `b2c2`, `siano` and the `ttusb` devices. `cx231xx` is left out, as are remote controls, analog video, audio capture and software defined radio. `qvnusbdvb probe` lists the attached devices a driver claims; one tuner is served per run.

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
compat            headers that build the Linux sources outside the kernel
tests             driver, transport, firmware and server tests
```

## Licence

GPL-2.0-only, because the drivers come from the Linux kernel; see `LICENSE`. The parts taken from webcamd keep their own notice in `LICENSES`.

Quven Technologies S.R.L., info@quven.tv
