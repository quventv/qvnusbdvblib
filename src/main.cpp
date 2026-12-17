// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// `qvnusbdvb probe` says which attached devices the hosted drivers claim; with `--json` it writes one line of JSON that
/// also gives the bus, the address, the ports and the serial number of each.
/// `qvnusbdvb devices` lists the devices the hosted drivers could claim, from their tables, with nothing attached.
/// `qvnusbdvb serve` binds the first claimed device, following one that loads its firmware and appears again,
/// and serves its tuner on a local socket; with `--child` it
/// ends with the process named and with the device; `--device <bus>:<address>` names the device to bind instead of the first.
/// Once clients can connect it writes one line on standard output that starts with `serving `.
/// `qvnusbdvb watch --json` writes one line of JSON for each claimed device attached, then `{"event":"ready"}`, then one
/// for each claimed device that arrives or leaves, until it is told to end or, with `--child`, until the process named ends.
/// `qvnusbdvb --version` writes the version of the program, from the project, and ends with 0.
/// `--firmware` names the folder the drivers read firmware from; nothing is read from anywhere else.
/// Exit status 0 on success, 2 on a refused command line or a failure of USB or of the socket,
/// 4 when no claimed device is attached, 5 when the claimed device cannot be used. Programs that start this
/// one read the status and the `serving ` line, never the other output.

#include "command_line.hpp"
#include "commands.hpp"
#include "exit_status.hpp"
#include "firmware/directory.hpp"
#include "kernel_messages.hpp"
#include "log.hpp"
#include "refusal_line.hpp"
#include "supervised_run.hpp"

#include <qvnusbdvb/kernel.h>

#include <cstddef>
#include <cstdio>
#include <print>
#include <span>
#include <string>
#include <string_view>

int main(int argc, char* argv[])
{
    if (argc == 2 && std::string_view(argv[1]) == "--version") {
        std::println("qvnusbdvb {}", QVN_VERSION);
        return qvn::exit_status::ok;
    }
    const qvn::Commands commands;
    const qvn::CommandLine line(commands.forms());
    const auto invocation = line.parse(std::span<char* const>(argv, static_cast<std::size_t>(argc)));
    if (!invocation) {
        qvn::Log(qvn::LogLevel::warn).write(qvn::LogLevel::warn, "{}", qvn::RefusalLine().text(invocation.error()));
        for (const std::string& each : line.usage_lines()) {
            std::println(stderr, "{}", each);
        }
        return qvn::exit_status::failed;
    }
    // Blocked before threads start, so the waiting one gets them.
    if (invocation->command->supervised()) {
        qvn::ProcessSignals().block();
    }

    const qvn::Log log(invocation->threshold);
    qvn::set_firmware_log_threshold(invocation->threshold);
    qvn::set_kernel_log_threshold(invocation->threshold);
    qvn_kernel_start(invocation->firmware ? invocation->firmware->c_str() : nullptr);
    return commands.run(log, *invocation);
}
