cmake_minimum_required(VERSION 3.16)
# The version is passed by tools/build.sh (-D HAPANEL_VERSION=x.y.z); it becomes the app version in the image header.
set(HAPANEL_VERSION "0.0.0-dev" CACHE STRING "hapanel firmware version")
set(PROJECT_VER "${HAPANEL_VERSION}")
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(hapanel)
# The C6 co-processor must never take the P4 down: esp_hosted's error checks log instead of abort (main/hosted_no_abort.h).
idf_component_get_property(hosted_lib espressif__esp_hosted COMPONENT_LIB)
target_compile_options(${hosted_lib} PRIVATE -include "${CMAKE_CURRENT_LIST_DIR}/main/hosted_no_abort.h")
# Two of MicroLink's (Tailscale) task stacks in PSRAM instead of internal RAM (main/ml_stacks.h says which and why).
idf_component_get_property(microlink_lib camm2325__microlink COMPONENT_LIB)
target_compile_options(${microlink_lib} PRIVATE -include "${CMAKE_CURRENT_LIST_DIR}/main/ml_stacks.h")
