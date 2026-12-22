cmake_minimum_required(VERSION 3.16)
# The version is passed by tools/build.sh (-D HAPANEL_VERSION=x.y.z); it becomes the app version in the image header.
set(HAPANEL_VERSION "0.0.0-dev" CACHE STRING "hapanel firmware version")
set(PROJECT_VER "${HAPANEL_VERSION}")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(hapanel)
# The C6 co-processor must never take the P4 down: esp_hosted's error checks log instead of abort (main/hosted_no_abort.h).
idf_component_get_property(hosted_lib espressif__esp_hosted COMPONENT_LIB)
target_compile_options(${hosted_lib} PRIVATE -include "${CMAKE_CURRENT_LIST_DIR}/main/hosted_no_abort.h")
# One request to the C6 at a time, and each gets its own reply (main/hosted_rpc.c says why).
target_sources(${hosted_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/main/hosted_rpc.c")
target_link_options(${hosted_lib} INTERFACE "-Wl,--wrap=rpc_send_req" "-Wl,--wrap=rpc_wait_and_parse_sync_resp")
# What the C6 has waiting is read in pieces of 8 KB (main/hosted_sdio.c says why).
target_sources(${hosted_lib} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/main/hosted_sdio.c")
target_link_options(${hosted_lib} INTERFACE "-Wl,--wrap=hosted_sdio_read_block")
