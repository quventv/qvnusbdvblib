# SPDX-License-Identifier: GPL-2.0-only
# `probe` and `serve` on a machine with no tuner. A machine with one plugged in serves it until stopped,
# so the case says it was skipped rather than run it.
execute_process(COMMAND "${PROGRAM}" probe OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE probed TIMEOUT 20)
if(probed EQUAL 0)
    message("skipped: a tuner is plugged in")
    return()
endif()
if(NOT probed EQUAL 4)
    message(FATAL_ERROR "probe exited with ${probed} instead of 4 on a machine with no tuner")
endif()
execute_process(COMMAND "${PROGRAM}" serve --socket /tmp/qvnusbdvb-none.sock OUTPUT_VARIABLE said ERROR_VARIABLE said TIMEOUT 20)
message("${said}")
