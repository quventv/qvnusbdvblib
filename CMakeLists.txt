# SPDX-License-Identifier: GPL-2.0-only
cmake_minimum_required(VERSION 3.31)
project(qvnusbdvb LANGUAGES C CXX)

set(QVN_SANITIZE "" CACHE STRING "Sanitizers for every target: address,undefined or thread")

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_EXTENSIONS ON)
# C++26 where the compiler offers it, C++23 otherwise.
if("cxx_std_26" IN_LIST CMAKE_CXX_COMPILE_FEATURES)
    set(CMAKE_CXX_STANDARD 26)
else()
    set(CMAKE_CXX_STANDARD 23)
endif()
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
    src/bridge/server.cpp src/firmware/directory.cpp src/kernel_messages.cpp src/usb/libusb_transport.cpp
    src/usb/port.cpp
    src/usb/transport.cpp src/usb_bus.cpp)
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

set(own_warnings -Wall -Wextra -Wpedantic -Werror)
foreach(target qvnhost qvnsimulation qvnusbdvb_transport_tests qvnusbdvb_firmware_tests qvnusbdvb_server_tests)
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
        control_round_trip short_read silent_control_times_out completions_on_their_own_thread resubmission_keeps_order
        blocking_calls_refused_in_completion kill_waits_for_the_completion kill_stops_a_resubmitting_transfer busy_transfer
        endpoint_stall removal_and_return destruction_with_transfers_under_way released_inside_its_completion
        isochronous_packets many_threads libusb_refuses_an_absent_device)
    qvn_cases(firmware qvnusbdvb_firmware_tests
        reads_a_file refuses_names_with_folders refuses_unusable_files absent_files_and_folders
        the_loader_follows_the_log_level)
    qvn_cases(server qvnusbdvb_server_tests
        openings refused_requests refused_tunes oversized_message tune_lock_and_stream no_signal_then_lock_then_loss
        tuner_that_does_not_start removal reading_that_fails measures_while_tuned ends_with_its_device
        passing_and_lasting_status_faults slow_stream_client
        stream_close_reasons client_that_leaves silent_connections socket_files a_run_that_cannot_wait)
endif()

if(NOT APPLE)
    message(STATUS "The drivers are built on macOS only; Linux has them in its kernel.")
    return()
endif()
# The shim's own locking is not written for the thread sanitizer.
if(QVN_SANITIZE STREQUAL "thread")
    return()
endif()

include(cmake/PinnedSources.cmake)
# Linux v7.3.8; the folder name is the one webcamd's global header includes.
qvn_pinned_source(media_tree https://github.com/gregkh/linux 5c986616994475d0e5f56f22dfddd2fadcd2c07b
    SPARSE drivers/media include)
qvn_pinned_source(webcamd https://github.com/hselasky/webcamd 5e085e420fe9599a8e77e549cd116a50c753f77b
    PATCH "${CMAKE_CURRENT_SOURCE_DIR}/patches/webcamd-linux-7.3-darwin.patch")

set(upstream "${CMAKE_BINARY_DIR}/upstream")
set(media "${upstream}/media_tree/drivers/media")
set(webcamd "${upstream}/webcamd")

set(driver_sources
    ${media}/tuners/si2157.c
    ${media}/dvb-frontends/si2168.c
    ${media}/usb/em28xx/em28xx-cards.c
    ${media}/usb/em28xx/em28xx-core.c
    ${media}/usb/em28xx/em28xx-dvb.c
    ${media}/usb/em28xx/em28xx-i2c.c
    ${media}/dvb-core/dmxdev.c
    ${media}/dvb-core/dvb_demux.c
    ${media}/dvb-core/dvb_frontend.c
    ${media}/dvb-core/dvb_ringbuffer.c
    ${media}/dvb-core/dvbdev.c)

set(shim_sources)
foreach(part defs file func i2c i2c_mux idr mod_param radix section struct task thread timer xarray)
    list(APPEND shim_sources ${webcamd}/kernel/linux_${part}.c)
endforeach()
# The shim still defines class_create with its old arguments.
set_source_files_properties(${shim_sources} PROPERTIES COMPILE_DEFINITIONS QVN_SHIM_SOURCE)

# How a file of the kernel side is compiled.
add_library(qvnkernelside INTERFACE)
target_include_directories(qvnkernelside INTERFACE
    include compat compat/darwin ${upstream} ${webcamd} ${webcamd}/dummy ${webcamd}/headers ${webcamd}/kernel
    ${media}/tuners ${media}/dvb-frontends ${media}/common ${media}/usb/em28xx src/kernel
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
    src/kernel/binding.c src/kernel/dvb.c src/kernel/firmware.c src/kernel/host.c src/kernel/usb_core.c)
target_link_libraries(qvnkernel PRIVATE qvnkernelside)
target_include_directories(qvnkernel INTERFACE include)
add_library(qvnharness OBJECT tests/kernel/harness.c tests/kernel/solohd_chips.c)
target_link_libraries(qvnharness PRIVATE qvnkernelside)
target_include_directories(qvnharness PRIVATE tests/kernel INTERFACE tests/kernel)

add_executable(qvnusbdvb src/main.cpp src/kernel_tuner.cpp)
target_link_libraries(qvnusbdvb PRIVATE qvnkernel qvnhost)
add_executable(qvnusbdvb_tests tests/probe_tests.cpp)
target_include_directories(qvnusbdvb_tests PRIVATE tests)
target_link_libraries(qvnusbdvb_tests PRIVATE qvnharness qvnkernel qvnhost)
add_executable(qvnusbdvb_bridge_tests tests/kernel/bridge_tests.cpp)
target_link_libraries(qvnusbdvb_bridge_tests PRIVATE qvnharness qvnkernel qvnsimulation)
add_executable(qvnusbdvb_device_tests tests/kernel/device_tests.cpp src/kernel_tuner.cpp)
target_link_libraries(qvnusbdvb_device_tests PRIVATE qvnkernel qvnsimulation nlohmann_json::nlohmann_json)
foreach(target qvnusbdvb qvnusbdvb_tests qvnusbdvb_bridge_tests qvnusbdvb_device_tests)
    target_compile_options(${target} PRIVATE ${own_warnings})
endforeach()

if(BUILD_TESTING)
    qvn_cases(probe qvnusbdvb_tests claims_solohd ignores_strangers empty_bus silent_demodulator failing_demodulator
        unknown_demodulator demodulator_alone both_chips a_refusal_is_explained)
    qvn_cases(bridge qvnusbdvb_bridge_tests registers control_faults bulk_stream isochronous_stream silent_stream_stops
        stalled_stream_recovers control_read_under_a_lock_while_streaming removed_while_streaming
        chips_behind_a_removed_device sound_firmware damaged_firmware
        missing_firmware no_firmware_folder truncated_firmware firmware_that_is_a_folder
        hostile_chip_answers)
    qvn_cases(device qvnusbdvb_device_tests binds_from_descriptors refused_devices tunes_locks_and_streams selects_a_pipe
        no_signal
        demodulator_without_firmware removed_while_streaming removed_while_idle_and_released_while_streaming
        isochronous_device through_the_socket)
    add_test(NAME serve_without_a_device
        COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:qvnusbdvb> -P ${CMAKE_SOURCE_DIR}/cmake/ServeWithoutDevice.cmake)
    set_tests_properties(serve_without_a_device PROPERTIES
        PASS_REGULAR_EXPRESSION "no supported tuner is attached" SKIP_REGULAR_EXPRESSION "a tuner is plugged in" TIMEOUT 60)
    add_test(NAME probe_usage COMMAND qvnusbdvb probe --log loud)
    set_tests_properties(probe_usage PROPERTIES WILL_FAIL TRUE TIMEOUT 30)
    add_test(NAME probe_refuses_a_missing_firmware_folder COMMAND qvnusbdvb probe --firmware ${CMAKE_BINARY_DIR}/nowhere)
    set_tests_properties(probe_refuses_a_missing_firmware_folder PROPERTIES WILL_FAIL TRUE TIMEOUT 30)
endif()
