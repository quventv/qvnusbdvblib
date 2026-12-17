# SPDX-License-Identifier: GPL-2.0-only
# An unservable command line exits 2 with the usage.
# LINE names one; without it the whole list runs.
if(DEFINED LINE)
    set(lines "${LINE}")
else()
    set(lines
        "" "format" "probe --socket here" "devices --json" "devices --firmware" "devices --firmware ." "watch --json --firmware ." "serve" "serve --socket" "serve --socket here --child 0"
        "serve --socket here --child -1" "serve --socket here --child 7x" "watch --json --child abc" "watch --json --socket here" "--version now")
endif()
foreach(line IN LISTS lines)
    separate_arguments(arguments UNIX_COMMAND "${line}")
    execute_process(COMMAND "${PROGRAM}" ${arguments} OUTPUT_QUIET ERROR_VARIABLE said RESULT_VARIABLE status TIMEOUT 10)
    if(NOT status EQUAL 2 OR NOT said MATCHES "usage: qvnusbdvb")
        message(FATAL_ERROR "'${line}' exited with ${status} and said: ${said}")
    endif()
endforeach()
