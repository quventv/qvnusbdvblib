# Hosting the WinTV-soloHD driver on macOS

The Linux 7.3.8 driver of the Hauppauge WinTV-soloHD (`2040:8268`) runs in one macOS program, built
with AppleClang from unchanged Linux sources and the userspace kernel shim of webcamd. On a simulated
device it probes from the USB descriptors, tunes, locks and delivers the transport stream to a client
of a local socket. It has never touched the hardware.

Measured on 7 December 2026 on an Apple silicon Mac with macOS 27.2.1, Apple clang 21.0.0,
CMake 4.5.1, libusb 1.0.30.

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build
build/qvnusbdvb probe
build/qvnusbdvb serve --socket /tmp/qvnusbdvb.sock --firmware <folder>
```

The configuration step downloads Linux, webcamd and nlohmann/json 3.12.0 at fixed versions into the
build folder. `-DQVN_SANITIZE=address,undefined` or `thread` builds with sanitizers; the thread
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
a Si2168-B40 that loads `dvb-demod-si2168-b40-01.fw` and a Si2157-A30. Another unit may carry other
revisions.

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
| [Linux](https://github.com/gregkh/linux) | `v7.3.8` | GPL-2.0 | `si2157`, `si2168`, `em28xx` (cards, core, DVB, I2C), `dvb-core`, unchanged |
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
| 5 firmware | the firmware folder | names with folders, empty, oversized and absent files, the log level |
| 16 server | the socket protocol with a scripted tuner | malformed and oversized messages, second clients, slow and vanishing clients, socket files, a wait that fails |
| 8 chip probe | `si2168` and `si2157` on a scripted I2C bus | silent, failing, unknown and absent chips |
| 16 bridge | `em28xx` register, I2C and URB code | streaming, stall, removal, blocking calls under a lock, firmware sound, damaged, missing, truncated, answers of both chips damaged over 40 seeds |
| 10 device | probe to socket on a simulated soloHD | refused descriptors, lock, DVB-T and T2, pipe selection, stop, no signal, no firmware, removal and rebinding, isochronous |
| 3 command line | `probe` and `serve` | refused arguments, no device attached |

The simulation shows that the host code behaves. It says nothing about the real device: the descriptors
are filled in around what the public log reports, the chips answer only what the drivers ask, and how a
real demodulator reacts to damaged firmware is not known.

## What only hardware can show

- `LibusbTransport` has only refused an absent device: opening, claiming, bulk streaming at multiplex
  rate and removal are untried.
- The probe of a real EM28178, its EEPROM and GPIO sequences, and the LNA control.
- Firmware loading into the real chips, lock on a real multiplex, and how long it takes.
- Whether the macOS USB stack keeps up with a DVB-T2 multiplex with five buffers of 48 KB.

## What to read from Linux with the stick

Plug it into a Linux machine and keep the whole output of each command.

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
