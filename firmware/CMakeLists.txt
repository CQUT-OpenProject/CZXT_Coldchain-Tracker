# BearPi SDK: application/samples/custom
set(SOURCES ${SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/src/main.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/flash_probe.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/inputs.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/tracker.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/records.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/windows.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/board_inputs.c"
)

if("$ENV{COLDCHAIN_WIFI}" STREQUAL "1")
    list(APPEND SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/wifi_task.c"
                        "${CMAKE_CURRENT_SOURCE_DIR}/src/wifi_frame.c")
endif()

if("$ENV{COLDCHAIN_MQTT}" STREQUAL "1")
    list(APPEND SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/cloud_task.c"
                        "${CMAKE_CURRENT_SOURCE_DIR}/src/cloud_packet.c")
endif()

# Link the pinned core only. The SDK adapter may format on mount failure.
set(lfs "${CMAKE_CURRENT_SOURCE_DIR}/../../../open_source/littlefs/v2.5.0")
set(PUBLIC_HEADER ${PUBLIC_HEADER} "${lfs}" PARENT_SCOPE)
set(SOURCES ${SOURCES}
    "${CMAKE_CURRENT_SOURCE_DIR}/src/log.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/bench_store.c"
    "${lfs}/lfs.c" "${lfs}/lfs_util.c"
    PARENT_SCOPE)
