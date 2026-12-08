# Hosting the Linux DVB USB drivers on macOS

Since 8 December 2026 the program is built with every DVB USB driver of the pinned tree (216 media
sources besides the DVB core and the register map), selected by `cmake/generate-drivers.py`. What follows was
established on the WinTV-soloHD, the one device tried on hardware; the others compile, link and claim
their identifiers, which the tests check for one device of each family.

The Linux 7.3.8 driver of the Hauppauge WinTV-soloHD (`2040:8268`) runs in one macOS program, built
with AppleClang from unchanged Linux sources and the userspace kernel shim of webcamd. It probes the
stick, loads its firmware, tunes, locks and delivers the transport stream to a client of a local
socket, on a real stick and on a simulated device.

Measured on 7 and 8 December 2026 on an Apple silicon Mac with macOS 27.2.1, Apple clang 21.0.0,
CMake 4.5.1, libusb 1.0.30.

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
build/qvnusbdvb probe
build/qvnusbdvb serve --socket /tmp/qvnusbdvb.sock --firmware <folder>
```

The configuration step downloads Linux, webcamd and nlohmann/json 3.12.0 at fixed versions into the
build folder. The project builds as C++26 where the compiler has it and as C++23 otherwise.
`-DQVN_DRIVER_DEBUG=ON` compiles in the drivers' debug messages, written at `--log debug`.
`-DQVN_SANITIZE=address,undefined` or `thread` builds with sanitizers; the thread
sanitizer leaves the drivers out. CI runs the portable part on Linux under both, and the whole project
on macOS under the first.

## The board

Line numbers refer to `drivers/media/usb/em28xx` at Linux `v7.3.8`
(`5c986616994475d0e5f56f22dfddd2fadcd2c07b`).

| Fact | Source |
|---|---|
| `2040:8268`, "Hauppauge Retail WinTV-soloHD Bulk", is handled as the board `EM28178_BOARD_PCTV_292E` | `em28xx-cards.c:3065` |
| USB bridge Empia EM28178, demodulator Si2168, tuner Si2157; I2C bus 1 at 400 kHz | `em28xx-cards.c:2517` |
| Si2168 at address `0x64`, parallel transport stream, inverted spectrum | `em28xx-dvb.c:1305` |
| Si2157 at address `0x60` behind the demodulator, IF port 1 | `em28xx-dvb.c:1305` |
| Bulk or isochronous streaming is chosen at probe time from the endpoint descriptors | `em28xx-cards.c:4040`, `:4290` |
| Bulk streaming uses 5 buffers of 94 packets of 512 bytes | `em28xx.h:180`, `:198` |

A [Linux log of January 2019](https://www.mail-archive.com/linux-media@vger.kernel.org/msg142923.html)
shows a stick with this identifier at 480 Mbps, streaming in bulk mode on interface 0, with an EM28178,
a Si2168-B40 that loads `dvb-demod-si2168-b40-01.fw` and a Si2157-A30. The stick measured here carries
a Si2168-D60 instead, which loads `dvb-demod-si2168-d60-01.fw`.

## Firmware

The bridge needs none. `si2168` reads the chip revision and then asks for
`dvb-demod-si2168-{a20,a30,b40,d60}-01.fw`, without which it cannot initialise. `si2157` looks for a
file matching its part and ROM revision, and a Si2157 without one runs from its ROM.

qvnusbdvb reads firmware from the folder the user names (`--firmware`) and nowhere else. It downloads
and carries none. A missing file answers `-ENOENT`, which lets `si2157` try its other name, and a file
that cannot be used answers `-EINVAL`, which does not.

`linux-firmware` ships none of these files. They are collected in
[LibreELEC/dvb-firmware](https://github.com/LibreELEC/dvb-firmware), which states no licence, so this
repository does not carry them and a product cannot assume it may.

## What is reused

| Project | Commit | Licence | Use here |
|---|---|---|---|
| [Linux](https://github.com/gregkh/linux) | `v7.3.8` | GPL-2.0 | every DVB USB driver but `cx231xx`, their demodulators and tuners, `dvb-core` and `regmap`, unchanged |
| [webcamd](https://github.com/hselasky/webcamd) | `5e085e420fe9` (April 2023) | BSD-2-Clause; its I2C core and mux are GPL | threads, completions, work queues, timers, device files, I2C core and mux, module init |
| [dualhd-mac](https://github.com/mattrasband/dualhd-mac) | `3e7862cb19be` | GPL-2.0 | reference only |

webcamd is a FreeBSD daemon. Its USB layer (`linux_usb.c`) is written for FreeBSD's `libusb20` and its
firmware loader for a fixed folder; neither is compiled. dualhd-mac drives the ATSC WinTV-dualHD on
macOS with the Linux register sequences ported to Go, so it covers neither this board nor DVB. Its
author reports that libusb reaches this family of bridges without a kernel extension or root.

## What macOS needed

None of this touches a Linux source file. The changes to webcamd are one patch in [`patches`](../patches);
the rest is in [`compat`](../compat).

- webcamd uses FreeBSD linker sets to find module init functions. They are provided over Mach-O
  sections.
- Darwin condition variables cannot wait on the monotonic clock, so timed waits became relative.
- Darwin already defines `uuid_t`.
- Linux is built without strict aliasing and strict overflow assumptions, and so are the drivers here.
- Linux moved on since 2023: I2C `probe` and `remove` signatures, the mux call, `dev_uevent`, and
  about thirty small helpers.

Faults that compiled cleanly and failed, or would have, at run time:

- Linux 7.3 writes `auto` for a deduced type through a macro in a header the shim empties; in gnu11
  the line declares an `int`.
- webcamd's `cancel_delayed_work_sync` left the delay timer armed, which fired into the freed memory of
  `si2157` when the device was released.
- webcamd's `atomic_drop` keeps one level of the global lock and may run only in its owner. A USB call
  that waited for a completion deadlocked against it.
- The frontend thread of `dvb-core` clears the pointer to itself before it has finished, and webcamd
  joined threads by handle. Releasing a device could free memory under the thread. webcamd's kernel
  threads are rewritten in the patch, and closing the tuner waits for them.
- A new host has to call `idr_init_cache`, as webcamd's daemon does, or ID allocator nodes have zero
  size.
- webcamd's firmware loader answered `-EINVAL` for a missing file; it has been replaced.

## The USB transport

`src/usb/transport.hpp` is the role of an open device, with `LibusbTransport` and the
`SimulatedTransport` of the tests. Completions run one at a time on their own thread; `usb_kill_urb`
returns after the completion; a call that would block a completion is refused; a removed device ends
transfers with `-ESHUTDOWN` and answers `-ENODEV` afterwards. Control, bulk and isochronous URBs are
carried; interrupt URBs are refused, since the DVB path submits none.

## Binding and tuning

The device is described through the transport, built as the kernel's USB core would build it, and handed
to the probe of the driver whose table lists it. `em28xx` initialises its DVB part from a work queue.
Tuning then goes through the frontend, demux and DVR files `dvb-core` registers, as a Linux program
would: `FE_SET_PROPERTY`, `FE_READ_STATUS` and a demux filter on PID `0x2000`.

A demodulator that fails to start is reported apart from an empty channel. `dvb-core` answers "no
signal" in both cases, so the demodulator is also asked directly whether it runs.

## The socket bridge

`qvnusbdvb serve` listens on a Unix domain socket that only its owner can open, with a control
connection for JSON requests and events and a stream connection for the transport packets. The contract
is in [the bridge protocol](bridge-protocol.md).

The process does not watch for a removed device to return, although binding the returned one works.

## What the tests run

| Cases | What they run | Conditions covered |
|---|---|---|
| 16 transport | the common rules on the simulated device | short reads, time limits, stall, kill against resubmission, removal and return |
| 4 bring-up | following a device that loads its firmware and appears again | a second tuner already attached, a bounded wait |
| 5 firmware | the firmware folder | names with folders, empty, oversized and absent files, the log level |
| 21 server | the socket protocol with a scripted tuner | malformed and oversized messages, second clients, slow and vanishing clients, socket files, a wait that fails, signal measures, removal while idle, a tuner without DVB-T2 |
| 11 probe | the device tables, and `si2168` with `si2157` on a scripted I2C bus | one device of each family, identifiers two drivers claim, silent, failing, unknown and absent chips, the driver's message about a refusal |
| 18 bridge | `em28xx` register, I2C and URB code | streaming, stall, removal, blocking calls under a lock, firmware sound, damaged, missing, truncated, answers of both chips damaged over 40 seeds |
| 10 device | probe to socket on a simulated soloHD | refused descriptors, lock, DVB-T and T2, pipe selection, stop, no signal, no firmware, removal and rebinding, isochronous |
| 3 command line | `probe` and `serve` | refused arguments, no device attached (skipped while a tuner is plugged in) |

The simulation shows that the host code behaves. It says nothing about the real device: the descriptors
are filled in around what the public log reports, the chips answer only what the drivers ask, and how a
real demodulator reacts to damaged firmware is not known.

## On the hardware

A WinTV-soloHD plugged into the Mac through a USB 2.0 hub, with a roof antenna in range of Italian
DVB-T multiplexes. The firmware files came from LibreELEC/dvb-firmware and stayed on that Mac.

| What | Result |
|---|---|
| Opening and claiming through libusb | works without a kernel extension or root; 480 Mbps, bulk on interface 0 |
| Probe | EM28178 identified as `PCTV tripleStick (292e)`, Si2168-D60, Si2157, DVB-T and DVB-T2 offered |
| Firmware | the demodulator went from its ROM 6.0.1 to 6.0.13 |
| Lock and stream | UHF multiplexes lock in 0.4 to 2 s and deliver the transport stream; a weak one locks only on some attempts |
| A whole band scan by [qvntuner](https://github.com/quventv/qvntunerlib) over the bridge | 205 services on 10 DVB-T multiplexes between 546 and 690 MHz; 36 frequencies asked in about 7 minutes, an empty one costing a lock wait for each standard |
| Signal measures | -58 to -60 dBm with a carrier to noise ratio of 30 dB on a strong multiplex and 24 dB on another; a channel that does not lock states a strength and no ratio |
| Status read straight after a tune | refused with `-EIO` while the tune is still configuring the demodulator, then answered; reported only if it lasts |
| Stick pulled out while idle, the program run with `--child` | the state becomes `removed` and the program ends with status 0 |
| Stick pulled out during reception, the program run with `--child` | after 18 MB of stream the state becomes `removed`, the stream connection ends and the program ends with status 0 |

Not tried: a DVB-T2 multiplex (none is on air here), a long capture, and a
Mac without the hub.

## What to read from Linux with another unit

A stick that does not behave this way is plugged into a Linux machine, keeping the whole output of
each command.

| Command | What it answers |
|---|---|
| `lsusb -v -d 2040:8268` | interfaces, alternate settings, endpoint addresses, types and packet sizes, `bcdDevice`, strings |
| `sudo dmesg` after plugging in | the lines `New device ... @ ... Mbps`, `DVB interface ... found:`, `chip ID is`, `EEPROM ID`, `Identified as`, `dvb set to ... mode` |
| the same, `si2168` lines | the revision (`Si2168-...`), the firmware file requested, `firmware version` |
| the same, `si2157` lines | the revision, a downloaded file or `Using ROM firmware`, `firmware version` |
| `ls /lib/firmware/dvb*` | which firmware files that system has |
| `dvbv5-scan` on a local channel list | whether it locks, in which delivery system, and the time it takes |

## Build notes

CI runs the portable part on Linux at every push. The macOS job, which builds the drivers, is started by
hand from the Actions page (`gh workflow run CI`).

On macOS the Linux checkout reports a few netfilter headers as modified, because their names differ
only in case. None of them is compiled.
