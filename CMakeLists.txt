# SPDX-License-Identifier: GPL-2.0-only
cmake_minimum_required(VERSION 3.31)
project(qvnusbdvb VERSION 0.3.5 LANGUAGES C CXX)

set(QVN_SANITIZE "" CACHE STRING "Sanitizers for every target: address,undefined or thread")

# The imported Linux and webcamd code is C11, which is theirs; every C file this project wrote is C23, named below.
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
# C++23 on every compiler; a compiler that lacks it stops the configuration.
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(QVN_SANITIZE)
    add_compile_options(-fsanitize=${QVN_SANITIZE} -fno-omit-frame-pointer -g)
    add_link_options(-fsanitize=${QVN_SANITIZE})
endif()

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(libusb REQUIRED IMPORTED_TARGET libusb-1.0>=1.0.30)
option(QVN_STATIC_LIBUSB "Link libusb into the program, so that it travels as one file" OFF)
if(QVN_STATIC_LIBUSB)
    find_library(libusb_archive libusb-1.0.a HINTS ${libusb_LIBRARY_DIRS} REQUIRED NO_DEFAULT_PATH)
    add_library(qvnusb INTERFACE)
    target_include_directories(qvnusb SYSTEM INTERFACE ${libusb_INCLUDE_DIRS})
    # What pkg-config names for a static link, less the library itself.
    set(libusb_system ${libusb_STATIC_LDFLAGS})
    list(FILTER libusb_system EXCLUDE REGEX "^(-L.*|-lusb-1\\.0)$")
    target_link_libraries(qvnusb INTERFACE ${libusb_archive} ${libusb_system})
else()
    add_library(qvnusb ALIAS PkgConfig::libusb)
endif()

include(FetchContent)
FetchContent_Declare(nlohmann_json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    SYSTEM)
FetchContent_MakeAvailable(nlohmann_json)

# The transport, the firmware folder and the socket bridge are portable.
add_library(qvnhost STATIC
    src/bridge/server.cpp src/command_line.cpp src/refusal_line.cpp src/supervised_run.cpp src/firmware/directory.cpp src/kernel_messages.cpp src/usb/libusb_transport.cpp
    src/usb/port.cpp
    src/usb/transport.cpp src/usb_bus.cpp src/usb_listing.cpp)
target_include_directories(qvnhost PUBLIC include src)
target_link_libraries(qvnhost PUBLIC qvnusb Threads::Threads PRIVATE nlohmann_json::nlohmann_json)

add_library(qvnsimulation STATIC tests/support/simulated_transport.cpp)
target_include_directories(qvnsimulation PUBLIC tests)
target_link_libraries(qvnsimulation PUBLIC qvnhost)

add_executable(qvnusbdvb_transport_tests tests/transport_tests.cpp)
target_link_libraries(qvnusbdvb_transport_tests PRIVATE qvnsimulation)
add_executable(qvnusbdvb_firmware_tests tests/firmware_tests.cpp)
target_link_libraries(qvnusbdvb_firmware_tests PRIVATE qvnsimulation)
add_executable(qvnusbdvb_server_tests tests/server_tests.cpp)
target_link_libraries(qvnusbdvb_server_tests PRIVATE qvnsimulation nlohmann_json::nlohmann_json)

add_executable(qvnusbdvb_bring_up_tests tests/bring_up_tests.cpp)
target_link_libraries(qvnusbdvb_bring_up_tests PRIVATE qvnsimulation)
add_executable(qvnusbdvb_listing_tests tests/listing_tests.cpp)
target_link_libraries(qvnusbdvb_listing_tests PRIVATE qvnsimulation nlohmann_json::nlohmann_json)
add_executable(qvnusbdvb_command_line_tests tests/command_line_tests.cpp)
target_link_libraries(qvnusbdvb_command_line_tests PRIVATE qvnsimulation)
add_executable(qvnusbdvb_supervised_run_tests tests/supervised_run_tests.cpp)
target_link_libraries(qvnusbdvb_supervised_run_tests PRIVATE qvnsimulation)
add_executable(qvnusbdvb_refusal_line_tests tests/refusal_line_tests.cpp)
target_link_libraries(qvnusbdvb_refusal_line_tests PRIVATE qvnsimulation)

set(own_warnings -Wall -Wextra -Wpedantic -Werror)
foreach(target qvnhost qvnsimulation qvnusbdvb_transport_tests qvnusbdvb_firmware_tests qvnusbdvb_server_tests
        qvnusbdvb_bring_up_tests qvnusbdvb_listing_tests qvnusbdvb_command_line_tests qvnusbdvb_supervised_run_tests qvnusbdvb_refusal_line_tests)
    target_compile_options(${target} PRIVATE ${own_warnings})
endforeach()

include(CTest)

# Registers each case of a test program as <suite>.<case>.
function(qvn_cases suite program)
    foreach(case IN LISTS ARGN)
        add_test(NAME ${suite}.${case} COMMAND ${program} ${case})
        set_tests_properties(${suite}.${case} PROPERTIES TIMEOUT 60)
    endforeach()
endfunction()

if(BUILD_TESTING)
    qvn_cases(transport qvnusbdvb_transport_tests
        control_round_trip short_read silent_control_times_out control_whose_setup_names_another_length_is_refused completions_on_their_own_thread resubmission_keeps_order
        blocking_calls_refused_in_completion kill_from_a_completion_writes_no_refusal identical_warnings_are_written_five_times_a_window a_held_count_outlives_the_forgetting_of_ended_windows lines_past_the_limit_of_a_window_are_counted_and_not_kept kill_waits_for_the_completion kill_stops_a_resubmitting_transfer busy_transfer an_alternate_setting_reaches_the_device
        endpoint_stall removal_and_return destruction_with_transfers_under_way released_inside_its_completion
        isochronous_packets isochronous_packets_past_the_buffer_are_refused many_threads libusb_refuses_an_absent_device)
    qvn_cases(bring_up qvnusbdvb_bring_up_tests
        a_device_that_starts_is_not_waited_for a_device_that_comes_back_is_started
        a_second_tuner_already_attached_is_not_taken_for_a_comeback a_device_that_comes_back_unusable_ends_the_wait)
    qvn_cases(listing qvnusbdvb_listing_tests
        a_selector_names_a_bus_and_an_address a_selector_refuses_what_is_not_a_place a_selector_picks_the_claimed_device_at_its_place
        a_place_is_the_bus_and_the_ports
        only_the_chosen_place_is_followed the_listing_is_one_line_of_json a_change_is_one_line_of_json
        a_serial_that_is_not_text_cannot_spoil_a_line a_device_that_is_not_attached_has_no_serial
        a_watch_that_is_stopped_at_once_tells_the_attached_devices_and_ends the_end_of_the_list_comes_before_the_changes_that_follow
        a_source_that_fails_ends_the_watch_with_its_reason a_source_that_fails_later_keeps_what_it_gave_before
        a_stop_asked_among_the_changes_does_not_lose_the_rest_of_them a_line_that_cannot_be_written_ends_the_watch_where_it_is
        a_device_attached_before_the_watch_is_told_as_it_left_with_its_serial a_device_that_leaves_is_told_as_it_arrived
        a_device_nobody_claims_is_never_told a_device_that_leaves_without_arriving_is_not_told
        a_device_that_arrives_again_replaces_the_one_remembered two_devices_on_one_bus_are_remembered_apart
        a_line_that_cannot_be_told_does_not_lose_the_device a_departure_that_cannot_be_told_is_told_again
        a_wait_is_split_into_seconds_and_microseconds)
    qvn_cases(command_line qvnusbdvb_command_line_tests
        a_command_line_without_a_command_is_refused an_unknown_command_is_refused_with_its_name every_command_is_chosen_by_its_name
        options_are_taken_in_any_order a_log_level_is_one_of_the_five_and_nothing_else a_firmware_value_must_be_a_folder a_socket_is_not_empty
        a_device_is_a_bus_and_an_address a_child_is_a_positive_whole_number an_option_with_nothing_after_it_is_refused
        an_option_of_another_command_is_not_accepted an_unknown_option_takes_its_value_and_is_refused json_is_a_flag_for_the_commands_that_write_it
        what_a_command_cannot_do_without_is_required a_value_that_looks_like_an_option_is_a_value an_option_given_again_takes_the_last_value
        the_first_refusal_ends_the_reading the_lines_of_use_are_made_of_the_commands every_refusal_has_a_name_of_its_own
        the_system_check_tells_a_folder_from_the_rest)
    qvn_cases(supervised_run qvnusbdvb_supervised_run_tests
        work_that_ends_well_by_itself_ends_the_process_with_ok work_that_fails_by_itself_ends_the_process_with_failed
        a_signal_stops_the_work_and_the_status_is_what_it_answers a_failure_while_the_work_stops_is_the_status_of_the_process
        the_start_is_announced_after_the_supervision_runs a_supervisor_that_ends_ends_the_process_and_the_work_is_stopped
        the_process_signals_wake_on_the_end_the_run_causes)
    qvn_cases(refusal_line qvnusbdvb_refusal_line_tests
        the_line_names_the_code_and_the_option a_refused_value_is_quoted_unless_it_is_a_path
        the_word_after_an_option_that_is_not_accepted_is_never_quoted an_unknown_command_is_quoted every_refusal_is_worded_with_its_code)
    qvn_cases(firmware qvnusbdvb_firmware_tests
        reads_a_file refuses_names_that_leave_the_folder refuses_unusable_files absent_files_and_folders
        the_loader_follows_the_log_level the_log_names_a_file_and_never_its_folder)
    qvn_cases(server qvnusbdvb_server_tests
        openings refused_requests refused_tunes oversized_message tune_lock_and_stream no_signal_then_lock_then_loss
        tuner_that_does_not_start removal reading_that_fails measures_while_tuned ends_with_its_device
        removed_while_nothing_is_tuned only_what_the_tuner_receives
        a_supervised_server_ends_with_an_idle_device
        passing_and_lasting_status_faults slow_stream_client
        a_tune_the_tuner_refuses_is_a_warning a_client_that_leaves_while_tuned_is_told_with_what_it_carried a_tune_of_a_removed_tuner_is_a_warning an_invalid_tune_is_information_without_the_client_text
        a_read_that_fails_is_an_error a_read_that_finds_the_tuner_gone_is_a_warning_alone a_slow_stream_client_is_a_warning
        a_stop_tells_what_the_session_carried
        stream_close_reasons client_that_leaves silent_connections socket_files a_socket_is_named_without_its_folder a_run_that_cannot_wait
        versions_of_the_protocol capabilities_of_the_tuner capabilities_tell_where_the_device_is capabilities_a_driver_does_not_give cable_carriers
        cable_is_for_version_three_and_a_cable_tuner quality_of_reception quality_is_not_told_to_version_two
        carrier_of_the_demodulator carrier_is_not_told_to_version_two delivery_table_and_peer_protocol
        overflows_of_the_driver_are_counted bytes_nobody_receives_are_counted_apart a_read_that_is_early_changes_nothing_and_a_removed_one_ends
        a_tune_that_finds_the_device_gone_says_so a_refused_retune_stops_the_tuner requests_written_together_or_apart_are_each_answered
        a_control_client_that_does_not_read_is_dropped)
    add_subdirectory(tests/architecture)
endif()

if(NOT APPLE)
    message(STATUS "The drivers are built on macOS only; Linux has them in its kernel.")
    return()
endif()
if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "The imported kernel code builds with Clang; the C compiler is ${CMAKE_C_COMPILER_ID}. Set CC=clang.")
endif()
# The shim's own locking is not written for the thread sanitizer.
if(QVN_SANITIZE STREQUAL "thread")
    return()
endif()

include(cmake/PinnedSources.cmake)
# Linux v7.3.8; the folder name is the one webcamd's global header includes.
qvn_pinned_source(media_tree https://github.com/gregkh/linux 5c986616994475d0e5f56f22dfddd2fadcd2c07b
    SPARSE drivers/media drivers/base/regmap include lib/math)
qvn_pinned_source(webcamd https://github.com/hselasky/webcamd 5e085e420fe9599a8e77e549cd116a50c753f77b
    PATCH "${CMAKE_CURRENT_SOURCE_DIR}/patches/webcamd-linux-7.3-darwin.patch")

set(upstream "${CMAKE_BINARY_DIR}/upstream")
set(media "${upstream}/media_tree/drivers/media")
set(webcamd "${upstream}/webcamd")

# Which Linux sources make up the DVB USB drivers is read from Linux's own Kconfig and Makefiles.
find_package(Python3 REQUIRED COMPONENTS Interpreter)
set(generated "${CMAKE_BINARY_DIR}/generated")
execute_process(COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate-drivers.py" "${media}" "${generated}"
    COMMAND_ERROR_IS_FATAL ANY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS cmake/generate-drivers.py)
include(${generated}/Drivers.cmake)
set(driver_sources)
foreach(source ${driver_media_sources})
    list(APPEND driver_sources ${media}/${source})
endforeach()
foreach(core dmxdev dvb_ca_en50221 dvb_demux dvb_frontend dvb_ringbuffer dvbdev)
    list(APPEND driver_sources ${media}/dvb-core/${core}.c)
endforeach()
set(linux "${upstream}/media_tree")
list(APPEND driver_sources ${linux}/lib/math/int_log.c ${linux}/lib/rbtree.c)
foreach(part regmap regmap-i2c regcache)
    list(APPEND driver_sources ${linux}/drivers/base/regmap/${part}.c)
endforeach()
set(driver_folders)
foreach(folder tuners dvb-frontends common common/b2c2 common/siano usb/dvb-usb usb/dvb-usb-v2 usb/em28xx
        usb/au0828 usb/as102 usb/b2c2 usb/siano usb/ttusb-budget usb/ttusb-dec dvb-frontends/cxd2880
        dvb-frontends/drx39xyj)
    list(APPEND driver_folders ${media}/${folder})
endforeach()

set(shim_sources)
foreach(part defs file func i2c i2c_mux idr mod_param radix section struct task thread timer xarray)
    list(APPEND shim_sources ${webcamd}/kernel/linux_${part}.c)
endforeach()
# The shim still defines class_create with its old arguments.
set_source_files_properties(${shim_sources} PROPERTIES COMPILE_DEFINITIONS QVN_SHIM_SOURCE)
# Only the files that use container_of go without these checks.
set(kernel_idiom_checks)
if(QVN_SANITIZE MATCHES "undefined")
    set(kernel_idiom_checks -fno-sanitize=null,alignment,object-size)
    set(kernel_idiom_sources)
    foreach(source ${driver_sources} ${shim_sources})
        file(STRINGS ${source} uses LIMIT_COUNT 1 REGEX "container_of|list_(for_each|entry|first_entry|last_entry|next_entry|prev_entry)|hlist_|rb_entry")
        if(uses)
            list(APPEND kernel_idiom_sources ${source})
        endif()
    endforeach()
    set_source_files_properties(${kernel_idiom_sources} PROPERTIES COMPILE_OPTIONS "${kernel_idiom_checks}")
    list(LENGTH kernel_idiom_sources idiom_count)
    list(LENGTH driver_sources driver_count)
    list(LENGTH shim_sources shim_count)
    math(EXPR imported_count "${driver_count} + ${shim_count}")
    message(STATUS "The undefined behaviour sanitizer skips three checks in ${idiom_count} of ${imported_count} imported files, which use container_of.")
endif()

# How a file of the kernel side is compiled.
add_library(qvnkernelside INTERFACE)
target_include_directories(qvnkernelside INTERFACE
    ${generated} include compat compat/darwin ${upstream} ${webcamd} ${webcamd}/dummy ${webcamd}/headers ${webcamd}/kernel
    ${driver_folders} src/kernel
    ${upstream}/media_tree/include/media ${upstream}/media_tree/include ${upstream}/media_tree/include/uapi)
target_compile_definitions(qvnkernelside INTERFACE _GNU_SOURCE LINUX __KERNEL__)
# Linux is written for a compiler that assumes neither strict aliasing nor undefined signed overflow.
# Imported code is not linted, but what C accepts silently and breaks at run time stays an error.
target_compile_options(qvnkernelside INTERFACE
    -fno-strict-aliasing -fno-strict-overflow
    -Wno-everything -Werror=implicit-int -Werror=implicit-function-declaration -Werror=int-conversion
    -Werror=incompatible-function-pointer-types
    "SHELL:-include linux/qvn_prelude.h" "SHELL:-include webcamd_global.h" "SHELL:-include linux/qvn_compat.h")

# Object libraries, so that the module init entries of every driver reach the executable.
option(QVN_DRIVER_DEBUG "Print the debug messages of the hosted drivers at the debug log level" OFF)
if(QVN_DRIVER_DEBUG)
    target_compile_definitions(qvnkernelside INTERFACE QVN_DRIVER_DEBUG)
endif()

add_library(qvnkernel OBJECT ${driver_sources} ${shim_sources}
    src/kernel/binding.c src/kernel/dvb.c src/kernel/firmware.c src/kernel/host.c src/kernel/regmap_caches.c
    src/kernel/remote.c src/kernel/usb_core.c)
set_property(SOURCE src/kernel/regmap_caches.c APPEND PROPERTY INCLUDE_DIRECTORIES ${linux}/drivers/base/regmap)
target_link_libraries(qvnkernel PRIVATE qvnkernelside)
target_include_directories(qvnkernel INTERFACE include)
add_library(qvnharness OBJECT tests/kernel/harness.c tests/kernel/solohd_chips.c)
set_source_files_properties(
    src/kernel/binding.c src/kernel/dvb.c src/kernel/firmware.c src/kernel/host.c src/kernel/regmap_caches.c
    src/kernel/remote.c src/kernel/usb_core.c tests/kernel/harness.c tests/kernel/solohd_chips.c
    PROPERTIES COMPILE_OPTIONS "-std=gnu23")
# The two files of the glue that use container_of.
set_property(SOURCE src/kernel/firmware.c src/kernel/usb_core.c APPEND PROPERTY COMPILE_OPTIONS ${kernel_idiom_checks})
target_link_libraries(qvnharness PRIVATE qvnkernelside)
target_include_directories(qvnharness PRIVATE tests/kernel INTERFACE tests/kernel)

add_executable(qvnusbdvb src/main.cpp src/commands.cpp src/attached_devices.cpp src/probe_command.cpp src/devices_command.cpp src/serve_command.cpp
    src/watch_command.cpp src/kernel_tuner.cpp src/parent_watch.cpp)
target_compile_definitions(qvnusbdvb PRIVATE QVN_VERSION="${PROJECT_VERSION}")
target_link_libraries(qvnusbdvb PRIVATE qvnkernel qvnhost)
add_executable(qvnusbdvb_tests tests/probe_tests.cpp)
target_include_directories(qvnusbdvb_tests PRIVATE tests)
target_link_libraries(qvnusbdvb_tests PRIVATE qvnharness qvnkernel qvnhost)
add_executable(qvnusbdvb_bridge_tests tests/kernel/bridge_tests.cpp)
target_link_libraries(qvnusbdvb_bridge_tests PRIVATE qvnharness qvnkernel qvnsimulation)
add_executable(qvnusbdvb_device_tests tests/kernel/device_tests.cpp src/kernel_tuner.cpp)
target_link_libraries(qvnusbdvb_device_tests PRIVATE qvnkernel qvnsimulation nlohmann_json::nlohmann_json)
add_executable(qvnusbdvb_parent_tests tests/parent_watch_tests.cpp src/parent_watch.cpp)
target_include_directories(qvnusbdvb_parent_tests PRIVATE src tests)
foreach(target qvnusbdvb qvnusbdvb_tests qvnusbdvb_bridge_tests qvnusbdvb_device_tests qvnusbdvb_parent_tests)
    target_compile_options(${target} PRIVATE ${own_warnings})
endforeach()

if(BUILD_TESTING)
    qvn_cases(probe qvnusbdvb_tests claims_solohd claims_every_family two_drivers_claim_one_identifier ignores_strangers empty_bus silent_demodulator failing_demodulator
        unknown_demodulator demodulator_alone both_chips a_refusal_is_explained our_refusals_warn)
    qvn_cases(bridge qvnusbdvb_bridge_tests registers control_urb_whose_setup_states_another_length interrupt_interval_of_a_high_speed_device control_faults bulk_stream isochronous_stream bulk_stream_loses_nothing isochronous_stream_loses_nothing silent_stream_stops
        interface_index_below_zero negative_packet_count_is_refused a_length_the_buffer_cannot_hold_is_refused resubmission_with_more_packets_is_refused endpoint_of_the_selected_setting_is_found
        stalled_stream_recovers control_read_under_a_lock_while_streaming removed_while_streaming
        chips_behind_a_removed_device sound_firmware damaged_firmware
        missing_firmware no_firmware_folder truncated_firmware firmware_that_is_a_folder
        hostile_chip_answers synchronous_bulk hostile_string_descriptors)
    qvn_cases(device qvnusbdvb_device_tests binds_from_descriptors refused_devices tunes_locks_and_streams selects_a_pipe
        no_signal says_what_it_is
        demodulator_without_firmware removed_while_streaming removed_while_idle_and_released_while_streaming
        isochronous_device through_the_socket)
    qvn_cases(parent qvnusbdvb_parent_tests a_supervisor_that_ends_ends_this_process a_supervisor_already_ended_is_named_so
        a_watch_that_cannot_be_set_is_an_error a_wait_that_fails_ends_this_process a_stopped_watch_ends_nothing)
    add_test(NAME serve_without_a_device
        COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:qvnusbdvb> -P ${CMAKE_SOURCE_DIR}/cmake/ServeWithoutDevice.cmake)
    set_tests_properties(serve_without_a_device PROPERTIES
        SKIP_REGULAR_EXPRESSION "^skipped: a tuner is plugged in" TIMEOUT 60)
    get_test_property(serve_without_a_device PASS_REGULAR_EXPRESSION serve_pass_pattern)
    add_test(NAME serve_without_a_device_contract
        COMMAND ${CMAKE_COMMAND} "-DPASS_PATTERN=${serve_pass_pattern}" -DSCRIPT=${CMAKE_SOURCE_DIR}/cmake/ServeWithoutDevice.cmake
            -DWORK=${CMAKE_BINARY_DIR}/serve_contract -P ${CMAKE_SOURCE_DIR}/cmake/ServeWithoutDeviceContract.cmake)
    set_tests_properties(serve_without_a_device_contract PROPERTIES TIMEOUT 30)
    add_test(NAME listing_commands_answer
        COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:qvnusbdvb> -DWORK=${CMAKE_BINARY_DIR}/listing_commands -P ${CMAKE_SOURCE_DIR}/cmake/ListingCommands.cmake)
    set_tests_properties(listing_commands_answer PROPERTIES PASS_REGULAR_EXPRESSION "the listing commands answer" TIMEOUT 120)
    add_test(NAME devices_lists_what_the_drivers_support COMMAND qvnusbdvb devices)
    set_tests_properties(devices_lists_what_the_drivers_support PROPERTIES PASS_REGULAR_EXPRESSION "Devices listed: [0-9]+" TIMEOUT 60)
    string(REPLACE "." "\\." version_pattern "${PROJECT_VERSION}")
    add_test(NAME version_is_the_one_of_the_project COMMAND qvnusbdvb --version)
    set_tests_properties(version_is_the_one_of_the_project PROPERTIES PASS_REGULAR_EXPRESSION "^qvnusbdvb ${version_pattern}\n" TIMEOUT 30)
    add_test(NAME probe_usage
        COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:qvnusbdvb> "-DLINE=probe --log loud" -P ${CMAKE_SOURCE_DIR}/cmake/RefuseCommandLine.cmake)
    add_test(NAME probe_refuses_a_missing_firmware_folder
        COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:qvnusbdvb> "-DLINE=probe --firmware nowhere-to-be-found" -P ${CMAKE_SOURCE_DIR}/cmake/RefuseCommandLine.cmake)
    add_test(NAME command_lines_it_cannot_serve_are_refused
        COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:qvnusbdvb> -P ${CMAKE_SOURCE_DIR}/cmake/RefuseCommandLine.cmake)
    set_tests_properties(probe_usage probe_refuses_a_missing_firmware_folder command_lines_it_cannot_serve_are_refused PROPERTIES TIMEOUT 30)
    add_test(NAME probe_refuses_a_firmware_path_it_cannot_search
        COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:qvnusbdvb> -DWORK=${CMAKE_BINARY_DIR}/closed_firmware -P ${CMAKE_SOURCE_DIR}/cmake/RefuseUnreadableFirmware.cmake)
    set_tests_properties(probe_refuses_a_firmware_path_it_cannot_search PROPERTIES TIMEOUT 30)
endif()
