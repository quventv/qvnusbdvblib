# Changelog

All notable changes to qvnusbdvb are documented in this file. Versions follow Semantic Versioning. The bridge protocol keeps its own version number.

## [Unreleased]

## [0.3.3] - 2026-12-15

### Fixed
- Refuse a control request whose setup names another length than its buffer: the transport sized its buffer from the request and gave libusb the setup as it stood, so a longer setup could let the device write past the buffer. No caller of the program sent such a pair.
- Refuse an isochronous request whose packets together outsize its buffer, and a URB whose length no `int` can hold, which a driver passes as a negative one: libusb takes the packet lengths as they stand, so a longer set could read or write beyond the buffer. The kernel call answers `EMSGSIZE` for such a length, as Linux does.
- Close only the device files a tuner reached when it fails to open: the close called `linux_close` on each of the three, so a tuner whose frontend did not open passed null handles to the file layer.

## [0.3.2] - 2026-12-12

### Changed
- Leave out three checks of the undefined behaviour sanitizer only in the imported files that use `container_of`, a list macro or `rb_entry`, in place of every imported file, so that a sanitized run still checks the rest of the drivers.
- Write a debug line when a device sits behind more ports than USB allows, and name it by its address alone, as before.
- Follow the devices that arrive and leave through a source the watch is given, so that the order of its lines, the end of its list and its end after a failure are proved without a device attached.
- Name the statuses the program ends with and the waits of its loops in one place, and end a served process and a watch by the same code, so that both stop alike.
- Read every number of a tune request through one function that states the range it accepts, and name the limits of the socket and of the read loop, with no change to what a client is told.
- Let the time a connection may stay silent before it loses its place be an option of the server, five seconds unless it is set.
- Let the clock that counts the window of a repeated warning be given to the log, so that the end of a window is proved without waiting for it.
- Write the flag of overflow on every read of the tuner, so that a caller that did not clear it no longer reads a stale value.
- Let the server read the time of its limits from a clock of its options, and the watch of a supervisor the call it waits with, so that a limit is proved by moving the clock and a failed wait by a call that fails.

### Fixed
- Keep the alternate setting an interface was given as the one in use, so that a driver that looks up an endpoint finds those of that setting, where it saw the first setting of the interface.
- Refuse a URB that names more isochronous packets than it was made for, or a negative count of them, where a submission after the first wrote past the packets kept for it.
- Write a line in the log for each step at which the tuner could not be opened, for a device no interface of which its driver accepts and for a firmware that could not be asked for, which failed without one.
- End `watch --json` with a refusal and a line in the log when a line of its answer cannot be written, in place of ending the process without a word.
- Stop the tuner when a tune asked while it is tuned is refused, so that the carrier of before is not left running while the server reports a failure.
- Answer that the device is gone, and no longer that the read failed, when a read of the stream finds it removed.
- End a supervised process with an error in the log when the wait for its supervisor fails, in place of spinning.
- Answer a failure to the drivers, in place of ending the process, when the memory for a transfer cannot be had.
- Give the wait for devices its seconds and microseconds apart, so that a wait of a second or more is not refused.
- Keep at most 1024 new lines in each window of the limit on repeated warnings, and count the ones past it, so that warnings that each differ no longer grow the memory without bound.

## [0.3.1] - 2026-12-12

### Changed
- Write a warning when a device states a serial number that cannot be read, in the information of the bridge and in the listing, which left no trace before and showed the serial number only as null. The warning names the error of libusb and never the serial number.
- Say in the document of the bridge how a program makes the identity of a device from the `capabilities.usb` of `info`: the vendor, the product and the serial number together, since a serial number is unique only within a model, and the bus with the ports where there is none.

## [0.3.0] - 2026-12-11

### Added
- Serve the device named by `serve --device <bus>:<address>` instead of the first one a driver claims, and follow a device that loads its firmware and appears again only at the same bus and ports, so that two attached tuners are served by two processes.
- Write `probe --json`: one line with the number of devices seen and, for each claimed one, its identifiers, bus, address, the ports that lead to it, its serial number and its driver. The text of `probe` stays as it was and is no contract.
- Write `watch --json`: one line of JSON for each claimed device attached, a line `{"event":"ready"}`, then one for each claimed device that arrives or leaves, from the hotplug notices of libusb, so that a program learns that a removed tuner is back without running `probe` again and again.
- Tell in the `capabilities.usb` of the reply to `info` of protocol 3 the bus, the ports from the root hub and the serial number of the device served, so that a program that reads the tuner tells two units of one model apart and knows the one that came back on another port; each is `null` where not known, and a client that reads only the identifiers is not affected.
- Tell in the reply to `status` of protocol 3, as `carrier`, whether the demodulator sees a carrier, for a program that points an antenna before there is a lock. A client of protocol 2 reads no new field.

### Changed
- Compile the sources of the imported drivers, of the shim and of the two files of the glue that use `container_of` with three checks of the undefined behaviour sanitizer off, so that a sanitized run with a tuner plugged in no longer writes the thirty lines that the Linux idioms of those sources trip. The build for distribution is unchanged.

## [0.2.4] - 2026-12-11

### Fixed
- Refuse a control URB whose setup states another length than its buffer with `-EBADR`, as Linux does, instead of handing the transport a data stage of another size than the buffer it reads or fills.
- Keep the interval exponent of an interrupt URB on a high-speed device between 1 and 16, as Linux does, so that a descriptor stating 0 or more than 16 no longer gives an undefined interval.
- Write no refusal when a completion cancels a transfer, which only asks for the cancellation and waits for nothing.
- Write an error when the supervising process of `--child` cannot be watched, and say so when it has already ended, instead of one information line for both before the run ends.
- Write one warning or error at most five times a minute; the next time it comes after the minute, it says how many times it was held back.
- Keep the logs of the driver and its firmware folder until the process ends, so that a message from a thread of a hosted driver during the exit no longer reaches a log already freed.
- Refuse a pipe on every cable tune, where a pipe given for a cable row with pipes was dropped without a word.

## [0.2.3] - 2026-12-11

### Fixed
- Refuse a firmware folder under a folder the user cannot search with the usage and status 2, as every other refused argument is, instead of ending with an uncaught error and status 134.
- Name the socket and each firmware file in the log and in the reasons of a refusal by the name of the file alone, never by the folders that hold it, which can name the account of a person. The line with which serve declares itself ready, `serving <tuner> on <socket>`, keeps the path it was given, as part of its protocol with the program that starts it.
- Say why a firmware file could not be examined, and tell a connection refused because it could not be made non-blocking from one refused because too many were waiting.
- Stop the configuration with a sentence when the C compiler is not Clang, which the imported kernel code needs, instead of failing on hundreds of errors.
- Require the status and the message of serve on a machine with no tuner, where its check passed on the message alone, and keep the output of serve from passing for the marker of a skipped check.

### Changed
- Find the variable Bricolage Grotesque font of the release banner by its file name, whose brackets the search read as a pattern.
- Count on the tests page the 116 cases of the suites, with the new cases of the firmware, the server and the command line.

## [0.2.2] - 2026-12-10

### Added
- Write the version of the program with `qvnusbdvb --version`, which ends with status 0 and opens no device, so that a package can show which driver it holds. The number is the one of the project and is written in one place.

## [0.2.1] - 2026-12-10

### Changed
- Build the C++ of the project as C++23 on every compiler, where it was built as C++26 when the compiler offered it.
- Build the C files of the project as C23 always, and remove the option QVN_OWN_C_STANDARD that returned them to C11; the imported Linux and webcamd code stays C11.
- Write the README again from the sources: the status, the requirements, the options, the commands with their exit statuses, the socket, the firmware and the distribution build.
- Add a page that lists the suites of tests, what each checks and which cases do not run on macOS.

## [0.2.0] - 2026-12-10

### Added
- Tune DVB-C carriers by frequency and symbol rate, leaving the modulation and the error correction to the demodulator.
- Report the capabilities of the tuner in the reply to `info`: USB identifiers, driver, frequency and symbol rate limits, pipe selection and automatic error correction.
- Report the quality of reception in `status`, from the blocks counted since the previous call.
- List the devices the hosted drivers could claim with `qvnusbdvb devices`, without a device attached.
- Build the C files of the project as C23, with `-DQVN_OWN_C_STANDARD=` to return to C11; the imported Linux code stays C11.

### Changed
- Speak bridge protocol 3, which adds the above and removes nothing; protocol 2 clients are served as before and read none of the new fields.
- Run the tests of the macOS distribution build on every core of the builder.
- Check with tests that no comment passes ten words, no function forty-five lines, no switch hides a case behind a default and no packet size is written as a bare number.

## [0.1.3] - 2026-12-09

### Fixed
- Build the macOS distribution for the architecture of the builder and refuse a libusb or program built for another one.

## [0.1.2] - 2026-12-09

### Fixed
- Build the macOS distribution on a machine with no tuner attached.

## [0.1.1] - 2026-12-08

### Changed
- Document that pulling out the WinTV-soloHD, idle and during reception, was reported as a removal on hardware.
- Document that a removal ends the program only when it is run with `--child`.

## [0.1.0] - 2026-12-08

### Added
- Run the Linux 7.3.8 drivers of DVB USB tuners on macOS without a kernel extension; `cx231xx` is not included.
- Serve one tuner on a local socket with bridge protocol 2, which reports its name and delivery systems, tunes DVB-T and DVB-T2, reads signal strength and noise ratio and delivers the transport stream.
- List with `probe` the attached tuners a driver claims.
- Detect the removal of a tuner, also while it is idle, and start one that loads its firmware and appears again.
- Build a distribution for macOS 14 and later with libusb linked into the program, beside its licence notices and corresponding source.

### Notes
- Reception has been tried on hardware with the Hauppauge WinTV-soloHD in DVB-T. Other tuners, DVB-T2 on air and the removal of a tuner have not been tried on hardware.
