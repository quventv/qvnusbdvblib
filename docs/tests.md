# Tests

`ctest --test-dir build` runs 164 cases on macOS: 108 of the portable part and 56 of the part that hosts the drivers. Each case is a test of its own, named `<suite>.<case>`, with a timeout of 60 seconds, 30 for six tests of the command line, 120 for `listing_commands_answer` and 90 for the architecture checks.

| Suite | Program | Cases | What it checks | Needs the drivers |
|---|---|---|---|---|
| `transport` | `qvnusbdvb_transport_tests` | 21 | Control and isochronous transfers on the simulated transport, one case against libusb and three of the log's limit on repeated warnings, measured by a clock the case moves: completions on their own thread, resubmission, cancellation, stalls, removal and return, the alternate setting of each interface, destruction with transfers under way. | no |
| `bring_up` | `qvnusbdvb_bring_up_tests` | 4 | Waiting for a device that loads its firmware and appears again, and refusing a second tuner that was already attached. | no |
| `listing` | `qvnusbdvb_listing_tests` | 24 | Naming a device by bus and address, the place of a device that appears again, the lines of `probe --json` and `watch --json`, a serial that is not text and a device that is not attached; the watch over a simulated source of changes: stopped at once, the end of the list before the changes that follow, a source that fails, a stop asked among the changes and a line that cannot be written; and the departures of devices that arrived, a departure that cannot be told included, and the seconds and microseconds of a wait. | no |
| `firmware` | `qvnusbdvb_firmware_tests` | 6 | Reading from the firmware folder only: names that leave it, unusable files, absent files, and a log that names a file and never its folder. | no |
| `server` | `qvnusbdvb_server_tests` | 40 | The socket server and bridge protocols 2 and 3: openings, refused requests and tunes, states and events, removal, the slow stream client, socket files and their names in the log, capabilities, DVB-C tunes, the quality of reception and the carrier, the counts of overflows and of discarded bytes, a refused retune, requests written together or in pieces and a control client that does not read. | no |
| `architecture` | `Census.cmake`, `SilentHandlers.cmake` | 13 | Six rules over the sources, each also run over samples that must break it, and the list of handlers that catch everything. Each list only shrinks. | no |
| `probe` | `qvnusbdvb_tests` | 11 | Which devices the hosted drivers claim: the WinTV-soloHD, one device of every family, strangers, an empty bus, a silent or unknown demodulator. | yes |
| `bridge` | `qvnusbdvb_bridge_tests` | 20 | The glue between the Linux drivers and the transport: registers, control URBs whose setup states another length, the interval of interrupt URBs, faults, bulk and isochronous streams, removal, firmware that is missing, truncated or damaged, hostile answers of a chip. | yes |
| `device` | `qvnusbdvb_device_tests` | 11 | The tuner of a hosted driver on a simulated device: binding from descriptors, tuning, locking and streaming, pipe selection, removal and the exchange through the socket. | yes |
| `parent` | `qvnusbdvb_parent_tests` | 5 | The watch of `--child` over a supervising process: its end, a supervisor already gone, a watch that cannot be set, a wait that is interrupted and then fails, and a watch asked to stop. | yes |
| CLI | `qvnusbdvb` | 9 | `listing_commands_answer` (`probe --json`, `serve --device` and `watch --json`), `serve_without_a_device` and its contract `serve_without_a_device_contract`, `devices_lists_what_the_drivers_support`, `version_is_the_one_of_the_project`, `probe_usage`, `probe_refuses_a_missing_firmware_folder`, `command_lines_it_cannot_serve_are_refused` and `probe_refuses_a_firmware_path_it_cannot_search`; each refusal is told apart from any other failure by its status and the usage it writes. | yes |

The portable suites need only libusb and the simulated transport, so they build on any system. The drivers build on macOS only, as the Linux kernel carries them elsewhere.

## Not run on macOS

| What | Why |
|---|---|
| The 56 cases that need the drivers (`probe`, `bridge`, `device`, `parent` and the nine CLI tests), under `QVN_SANITIZE=thread` | The thread sanitizer leaves the drivers out because the kernel shim has its own locking. A thread-sanitizer run on macOS covers the 108 portable cases. |
| `serve_without_a_device` | It skips itself when `probe` finds a tuner, since a machine with a tuner would serve until stopped. |
| The 56 cases that need the drivers, on an Intel Mac | The distribution build for x86_64 is made under Rosetta, and only the 67 portable cases have been run on it for version 0.2.1. |
| Any case with a real tuner | No suite opens one. The hardware measurements were taken by hand and are in [macos-feasibility.md](macos-feasibility.md#on-the-hardware). |
| The macOS job of the CI | It runs only when started by hand, under the address and undefined sanitizers. The hosted job of every push is the Linux one, which runs the 108 portable cases under the thread sanitizer and under the address and undefined sanitizers, five times each until one fails. |