# BearPi SDK 目录：application/samples/custom
set(src "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(PUBLIC_HEADER ${PUBLIC_HEADER}
    "${src}/core"
    "${src}/board"
    "${src}/storage"
    "${src}/net"
)
set(SOURCES ${SOURCES}
    "${src}/main.c"
    "${src}/core/inputs.c"
    "${src}/core/tracker.c"
    "${src}/core/records.c"
    "${src}/core/windows.c"
    "${src}/board/board_inputs.c"
    "${src}/storage/flash_probe.c"
)

if("$ENV{COLDCHAIN_WIFI}" STREQUAL "1")
    list(APPEND SOURCES "${src}/net/wifi_task.c"
                        "${src}/net/wifi_frame.c")
endif()

if("$ENV{COLDCHAIN_MQTT}" STREQUAL "1")
    list(APPEND SOURCES "${src}/net/cloud_task.c"
                        "${src}/net/cloud_packet.c")
endif()

# 仅链接固定版本的核心源码；SDK 适配层在挂载失败时可能执行格式化。
set(lfs "${CMAKE_CURRENT_SOURCE_DIR}/../../../open_source/littlefs/v2.5.0")
set(PUBLIC_HEADER ${PUBLIC_HEADER} "${lfs}" PARENT_SCOPE)
set(SOURCES ${SOURCES}
    "${src}/storage/log.c"
    "${src}/storage/bench_store.c" "${src}/storage/journal_codec.c"
    "${lfs}/lfs.c" "${lfs}/lfs_util.c"
    PARENT_SCOPE)
