# qvnusbdvb

qvnusbdvb runs the Linux drivers of USB TV tuners as an ordinary program, over libusb, so that a tuner can work on a computer whose system has no driver for it. macOS comes first. The transport stream reaches [qvntuner](https://github.com/quventv/qvntunerlib) through a local socket.

## State of the project

The work is at an early stage. The driver of one USB stick runs against a simulated device, and it has not been tried on real hardware. The [macOS notes](docs/macos-feasibility.md) record what builds and runs today and what is still missing. A client talks to the program through the [bridge protocol](docs/bridge-protocol.md).

## Building

CMake, Ninja and libusb are needed. On macOS, `brew install ninja pkgconf libusb` provides the last two.

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

The repository contains no tuner firmware.

## Licence

GPL-2.0-only, because the drivers come from the Linux kernel; see `LICENSE`. The parts taken from webcamd keep their own notice in `LICENSES`.

Developed by Quven Technologies S.R.L. Write to info@quven.tv.
