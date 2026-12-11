# SPDX-License-Identifier: GPL-2.0-only
# A firmware path under a closed folder is refused.
# As the superuser the folder is searchable: nothing is proved.
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}/closed")
file(CHMOD "${WORK}/closed" PERMISSIONS OWNER_READ)
execute_process(COMMAND "${PROGRAM}" probe --firmware "${WORK}/closed/inside" OUTPUT_QUIET ERROR_QUIET RESULT_VARIABLE refused TIMEOUT 20)
file(CHMOD "${WORK}/closed" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
file(REMOVE_RECURSE "${WORK}")
if(NOT refused EQUAL 2)
    message(FATAL_ERROR "probe exited with ${refused} instead of 2 for a firmware path it cannot search")
endif()
