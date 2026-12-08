# SPDX-License-Identifier: GPL-2.0-only
# `serve` on a machine with no tuner. A machine with one plugged in serves it until stopped, so the case
# says it was skipped rather than run it.
execute_process(COMMAND "${PROGRAM}" probe OUTPUT_VARIABLE found ERROR_VARIABLE found TIMEOUT 20)
if(found MATCHES "is claimed by")
    message("skipped: a tuner is plugged in")
    return()
endif()
execute_process(COMMAND "${PROGRAM}" serve --socket /tmp/qvnusbdvb-none.sock OUTPUT_VARIABLE said ERROR_VARIABLE said TIMEOUT 20)
message("${said}")
