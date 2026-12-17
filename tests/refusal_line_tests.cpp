// SPDX-License-Identifier: GPL-2.0-only
/// @file
/// The line a refused command line is logged in: its code, its option, and no path.

#include "support/check.hpp"

#include "refusal_line.hpp"

#include <string>

using qvn::RefusalKind;
using qvn::RefusalLine;
using qvn::testing::check;

namespace {

void the_line_names_the_code_and_the_option()
{
    check(RefusalLine().text({RefusalKind::missing_value, "--child", {}}) == "the command line was refused: option.missing_value --child", "a missing value");
    check(RefusalLine().text({RefusalKind::missing_command, {}, {}}) == "the command line was refused: command.missing", "no command");
    check(RefusalLine().text({RefusalKind::missing_required, "--socket", {}}) == "the command line was refused: option.missing_required --socket", "a required option");
}

void a_refused_value_is_quoted_unless_it_is_a_path()
{
    check(RefusalLine().text({RefusalKind::invalid_value, "--log", "loud"}) == "the command line was refused: option.invalid_value --log: loud", "a level");
    check(RefusalLine().text({RefusalKind::invalid_value, "--child", "7x"}) == "the command line was refused: option.invalid_value --child: 7x", "a pid");
    const std::string folder = RefusalLine().text({RefusalKind::invalid_value, "--firmware", "/Users/someone/firmware"});
    check(folder == "the command line was refused: option.invalid_value --firmware", "a firmware folder is not quoted");
    const std::string socket = RefusalLine().text({RefusalKind::invalid_value, "--socket", "/home/someone/tuner.sock"});
    check(socket.find("someone") == std::string::npos, "a socket path is not quoted");
}

void the_word_after_an_option_that_is_not_accepted_is_never_quoted()
{
    check(RefusalLine().text({RefusalKind::unknown_option, "--bogus", "/home/someone/x"}).find("someone") == std::string::npos, "after an unknown option");
    check(RefusalLine().text({RefusalKind::option_not_accepted, "--firmware", "/home/someone/x"}).find("someone") == std::string::npos, "after an option of another command");
}

void an_unknown_command_is_quoted()
{
    check(RefusalLine().text({RefusalKind::unknown_command, {}, "formt"}) == "the command line was refused: command.unknown: formt", "the command");
}

void every_refusal_is_worded_with_its_code()
{
    for (const RefusalKind kind : {RefusalKind::missing_command, RefusalKind::unknown_command, RefusalKind::unknown_option, RefusalKind::option_not_accepted,
                                   RefusalKind::missing_value, RefusalKind::invalid_value, RefusalKind::missing_required}) {
        const std::string line = RefusalLine().text({kind, "--x", "word"});
        check(line.find(qvn::code_of(kind)) != std::string::npos, "the code of the refusal is in its line");
    }
}

}  // namespace

int main(int argc, char* argv[])
{
    return qvn::testing::run_case(argc, argv, {
        {"the_line_names_the_code_and_the_option", the_line_names_the_code_and_the_option},
        {"a_refused_value_is_quoted_unless_it_is_a_path", a_refused_value_is_quoted_unless_it_is_a_path},
        {"the_word_after_an_option_that_is_not_accepted_is_never_quoted", the_word_after_an_option_that_is_not_accepted_is_never_quoted},
        {"an_unknown_command_is_quoted", an_unknown_command_is_quoted},
        {"every_refusal_is_worded_with_its_code", every_refusal_is_worded_with_its_code},
    });
}
