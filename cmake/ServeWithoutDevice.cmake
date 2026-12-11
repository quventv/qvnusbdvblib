# SPDX-License-Identifier: GPL-2.0-only
# `probe` and `serve` with no tuner attached.
# A machine with a tuner would serve until stopped: skip.
execute_process(COMMAND "${PROGRAM}" probe OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE probed TIMEOUT 20)
if(probed EQUAL 0)
    message("skipped: a tuner is plugged in")
    return()
endif()
if(NOT probed EQUAL 4)
    message(FATAL_ERROR "probe exited with ${probed} instead of 4 on a machine with no tuner")
endif()
execute_process(COMMAND "${PROGRAM}" serve --socket /tmp/qvnusbdvb-none.sock OUTPUT_VARIABLE said ERROR_VARIABLE said RESULT_VARIABLE served TIMEOUT 20)
if(NOT served EQUAL 4)
    message(FATAL_ERROR "serve exited with ${served} instead of 4 on a machine with no tuner; serve said: ${said}")
endif()
if(NOT said MATCHES "no supported tuner is attached")
    message(FATAL_ERROR "serve did not print the expected no-device message; serve said: ${said}")
endif()
# Only this script emits the test's result markers.
message("no supported tuner is attached")
