idf_component_register(SRCS "src/tailnet.c" "src/parse.c" "src/guard.c" INCLUDE_DIRS "include" LDFRAGMENTS "microlink.lf"
                       PRIV_REQUIRES microlink lwip nvs_flash esp_http_client mbedtls)
# MicroLink's network tasks have their stacks in PSRAM (src/ml_stacks.h says which and why), without changing its files.
if(CONFIG_SPIRAM)
    idf_component_get_property(microlink_lib microlink COMPONENT_LIB)
    target_compile_options(${microlink_lib} PRIVATE -include "${CMAKE_CURRENT_LIST_DIR}/src/ml_stacks.h")
endif()
