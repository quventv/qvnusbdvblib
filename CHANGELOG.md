# Changelog

Versions follow Semantic Versioning. The bridge protocol has its own version.

## [Unreleased]

## [0.3.5] - 2026-12-17

### Fixed
- `serve` logs a missing tuner at `warn`. An unplugged stick was reported as an error.
- The errors that the kernel side of the library writes are logged at `warn` and its debug lines at `debug`. Both came out at `info`, which the default level hides.
- A refused command line now says why at `warn`, without quoting a path.
- `serve` reads how its work ended only after it has stopped, so a failed shutdown no longer exits with status 0.

## [0.3.4] - 2026-12-17

### Fixed
- A firmware file missing from the firmware folder is named at `info`, and so is a device that did not start while the program waits for it to appear again.
- A URB refused because its length is above `INT_MAX` is now logged as an error.

### Added
- At `--log info` or finer the driver logs what it bound and what a session carried when it ends, whether the client sends `stop` or closes its connection. A tuner that enters the failed state is an error. A refused tune, a failed read, a tuner that is gone, a slow stream client and a client that stops reading are warnings.

## [0.3.3] - 2026-12-15

### Fixed
- Control and isochronous requests larger than their buffer are refused, which prevents out of bounds transfers.
- A tuner that fails to open closes only what it opened.

## [0.3.2] - 2026-12-12

### Fixed
- Endpoints of the selected alternate setting are used.
- A write past the end of a resubmitted isochronous transfer.
- A refused `tune` stops the tuner; a removed device is reported as removed while streaming.
- Memory and wait errors in the server.

### Changed
- Repeated warnings are limited to 1,024 distinct lines per window.

## [0.3.1] - 2026-12-12

### Changed
- A warning when a serial number cannot be read.

## [0.3.0] - 2026-12-11

### Added
- `serve --device`, `probe --json`, `watch --json`.
- Bus, ports and serial number in `info`, `carrier` in `status`.

## [0.2.4] - 2026-12-11

### Fixed
- Malformed control and interrupt transfers are handled as Linux does.
- Repeated warnings are limited.
- A tune with a pipe on cable is refused.

## [0.2.3] - 2026-12-11

### Fixed
- An unreadable firmware folder ends with status 2.
- Log lines name files without their folders.
- The configuration refuses a compiler that is not Clang.

## [0.2.2] - 2026-12-10

### Added
- `--version`.

## [0.2.1] - 2026-12-10

### Changed
- Built as C++23 and C23.

## [0.2.0] - 2026-12-10

### Added
- DVB-C, tuner capabilities and reception quality (bridge protocol 3, version 2 still served).
- `qvnusbdvb devices`.

## [0.1.3] and [0.1.2] - 2026-12-09

### Fixed
- macOS distribution builds handle the builder's architecture and machines without a tuner.

## [0.1.1] - 2026-12-08

- Documentation of removal behaviour.

## [0.1.0] - 2026-12-08

- First version, with the Linux 7.3.8 DVB USB drivers on macOS 14 or later and one tuner served over bridge protocol 2.
