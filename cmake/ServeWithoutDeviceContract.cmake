# SPDX-License-Identifier: GPL-2.0-only
# Requires both the expected text and exit code.
if(NOT PASS_PATTERN STREQUAL "NOTFOUND")
    message(SEND_ERROR "CTest must not ignore the exit status of the no-device check")
endif()

file(MAKE_DIRECTORY "${WORK}")
set(program "${WORK}/fake-driver.sh")
file(WRITE "${program}" [=[#!/bin/sh
case "$1" in
    probe) exit "$QVN_PROBE_EXIT" ;;
    serve) printf '%s\n' "$QVN_SERVE_TEXT"; exit "$QVN_SERVE_EXIT" ;;
    *) exit 99 ;;
esac
]=])
file(CHMOD "${program}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)

# Runs the script against a fake driver.
function(check_case name probe serve text expected diagnostic)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env "QVN_PROBE_EXIT=${probe}" "QVN_SERVE_EXIT=${serve}" "QVN_SERVE_TEXT=${text}"
        "${CMAKE_COMMAND}" "-DPROGRAM=${program}" -P "${SCRIPT}"
        RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output TIMEOUT 10)
    # CMake wraps long messages: match diagnostics on one line.
    string(REGEX REPLACE "[ \t\r\n]+" " " output "${output}")
    if(NOT status EQUAL expected OR NOT output MATCHES "${diagnostic}")
        message(SEND_ERROR "${name}: expected status ${expected} and '${diagnostic}', got ${status}: ${output}")
    endif()
    # CTest reads the skip marker at the output start.
    if(NOT probe EQUAL 0 AND output MATCHES "^skipped: a tuner is plugged in")
        message(SEND_ERROR "${name}: process output mimics the skip marker")
    endif()
endfunction()

check_case(expected 4 4 "no supported tuner is attached" 0 "no supported tuner is attached")
check_case(wrong_exit 4 7 "no supported tuner is attached" 1 "serve exited with 7 instead of 4")
check_case(wrong_text 4 4 "unexpected response" 1 "expected no-device message")
check_case(wrong_text_said 4 4 "unexpected response" 1 "expected no-device message; serve said: unexpected response")
check_case(wrong_exit_said 4 7 "no supported tuner is attached" 1 "instead of 4 on a machine with no tuner; serve said: no supported tuner is attached")
check_case(spoofed_skip_failure 4 7 "skipped: a tuner is plugged in" 1 "serve exited with 7 instead of 4")
check_case(spoofed_skip_success 4 4 "skipped: a tuner is plugged in; no supported tuner is attached" 0 "no supported tuner is attached")
check_case(probe_failure 7 4 "unused" 1 "probe exited with 7 instead of 4")
check_case(attached 0 7 "unused" 0 "skipped: a tuner is plugged in")
