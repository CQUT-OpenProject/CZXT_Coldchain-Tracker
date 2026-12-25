cmake_minimum_required(VERSION 3.24)
project(tracker_host C)
include(FetchContent)
FetchContent_Declare(littlefs
    URL https://codeload.github.com/littlefs-project/littlefs/tar.gz/refs/tags/v2.11.3
    URL_HASH SHA256=15521be8aaed133c453e7337714e029a9f62480ab41f59c4ba5d18297a076207)
FetchContent_MakeAvailable(littlefs)
set(ram_driver ${littlefs_SOURCE_DIR}/bd/lfs_rambd.c)
if(SDK_LFS)
    # SDK 只带 RAM 驱动头文件，块设备实现使用固定版本上游测试驱动。
    set(littlefs_SOURCE_DIR ${SDK_LFS})
endif()
add_library(ramfs STATIC
    ${littlefs_SOURCE_DIR}/lfs.c
    ${littlefs_SOURCE_DIR}/lfs_util.c
    ${ram_driver})
target_include_directories(ramfs PUBLIC ${littlefs_SOURCE_DIR})
set(src ../../firmware/src)
set(inc ${src}/core ${src}/board ${src}/storage ${src}/net)

enable_testing()
function(add_host_test target test_name)
    add_executable(${target} ${ARGN})
    target_include_directories(${target} PRIVATE ${inc})
    target_link_libraries(${target} PRIVATE ramfs)
    target_compile_features(${target} PRIVATE c_std_11)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    add_test(NAME ${test_name} COMMAND ${target})
endfunction()

add_host_test(tracker_test acquisition main.c ${src}/core/tracker.c ${src}/core/inputs.c ${src}/core/records.c)
add_host_test(flash_probe_test flash_probe flash_probe_test.c
    ${src}/storage/flash_probe.c ${src}/storage/bench_store.c ${src}/storage/journal_codec.c ${src}/core/records.c)
target_include_directories(flash_probe_test PRIVATE sdk)
add_host_test(wifi_frame_test wifi_frame wifi_frame_test.c ${src}/net/wifi_frame.c)
add_host_test(cloud_test cloud_packet cloud_test.c ${src}/net/cloud_packet.c ${src}/core/records.c)
