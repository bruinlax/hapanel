idf_component_register(
    SRCS "main.c" "tailnet.c" "status.c" "store.c" "display.c" "ui.c" "net.c" "console.c" "update.c" "web.c"
         "oauth.c" "ha_msg.c" "http_util.c" "ha_auth.c" "ha_ws.c" "assist.c" "audio.c" "wake.c" "player.c" "wav.c"
         "settings.c" "wifilist.c" "discover.c" "openai.c" "ai_msg.c" "vad.c" "ha_mqtt.c" "mqtt_link.c" "mqtt_via_ha.c" "panel_mqtt.c" "dash_model.c" "dash.c" "dash_ui.c" "lv_mem_psram.c" "clock.c" "statusbar.c" "ha_ws_table.c" "json_depth.c" "timesub.c" "web_auth.c"
         "agent.c" "agent_req.c" "agent_ui.c" "home_ui.c" "timezone.c" "app.c" "dashboard_app.c" "ha_app.c" "agent_keys.c" "sounds.c" "privacy.c" "voice_ui.c"
         "fonts/mdi_28.c" "fonts/mdi_36.c" "fonts/mdi_96.c" "fonts/clock_mid.c" "srmodels.S"
    INCLUDE_DIRS "."
    REQUIRES esp_wifi esp_netif esp_event esp_eth nvs_flash lwip app_update esp_partition esp_http_client
             esp_http_server esp_timer esp_lcd esp_driver_i2c esp_driver_i2s esp_driver_gpio esp_driver_ledc
             esp_driver_usb_serial_jtag esp_hw_support mbedtls efuse bootloader_support
             espressif__esp_codec_dev espressif__esp-sr espressif__cjson espressif__esp_websocket_client
             espressif__esp_hosted espressif__esp_lvgl_port espressif__esp_lcd_jd9165 espressif__esp_lcd_touch_gt911
             espressif__ip101 espressif__esp_new_jpeg espressif__mqtt esp_app_format)

# The update signing key: tools/build.sh passes the public key as 130 hex digits (an uncompressed P-256 point).
# Without one, the image refuses all updates (it can still go back to the other slot).
set(HAPANEL_UPDATE_PUBKEY "" CACHE STRING "update signing public key, 130 hex digits")
set(keyh "${CMAKE_BINARY_DIR}/generated/update_key.h")
if(HAPANEL_UPDATE_PUBKEY MATCHES "^04[0-9a-fA-F]+$")
    string(LENGTH "${HAPANEL_UPDATE_PUBKEY}" keylen)
    if(NOT keylen EQUAL 130)
        message(FATAL_ERROR "HAPANEL_UPDATE_PUBKEY must be 130 hex digits")
    endif()
    string(REGEX REPLACE "([0-9a-fA-F][0-9a-fA-F])" "0x\\1," bytes "${HAPANEL_UPDATE_PUBKEY}")
    file(WRITE "${keyh}.tmp" "#pragma once\n#define UPDATE_PUBKEY {${bytes}}\n")
else()
    file(WRITE "${keyh}.tmp" "#pragma once\n/* built without an update key: updates are refused */\n")
endif()
file(COPY_FILE "${keyh}.tmp" "${keyh}" ONLY_IF_DIFFERENT)
target_include_directories(${COMPONENT_LIB} PRIVATE "${CMAKE_BINARY_DIR}/generated")

# HAPANEL_TEST_NOCONFIRM=ON builds a rollback probe: an image that never confirms itself, to prove the way back.
option(HAPANEL_TEST_NOCONFIRM "build a rollback probe" OFF)
if(HAPANEL_TEST_NOCONFIRM)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE HAPANEL_TEST_NOCONFIRM=1)
endif()

# Pack the ESP-SR models chosen in sdkconfig with esp-sr's own tool and link them in (srmodels.S).
idf_component_get_property(esr_dir espressif__esp-sr COMPONENT_DIR)
set(srbin ${CMAKE_BINARY_DIR}/srmodels/srmodels.bin)
add_custom_command(OUTPUT ${srbin}
    COMMAND python ${esr_dir}/model/movemodel.py -d1 ${SDKCONFIG} -d2 ${esr_dir} -d3 ${CMAKE_BINARY_DIR}
    DEPENDS ${SDKCONFIG} VERBATIM)
add_custom_target(srmodels_bin DEPENDS ${srbin})
add_dependencies(${COMPONENT_LIB} srmodels_bin)
set_source_files_properties(srmodels.S PROPERTIES COMPILE_DEFINITIONS "SRMODELS_BIN=\"${srbin}\"" OBJECT_DEPENDS ${srbin})
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-format-truncation)

# The MCP server for Claude (mcp/), handed out by the setup page (web.c).
set(mcpzip ${CMAKE_BINARY_DIR}/generated/hapanel_mcp.zip)
file(GLOB mcpsrc CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/../mcp/hapanel_mcp/*.py)
add_custom_command(OUTPUT ${mcpzip}
    COMMAND python ${CMAKE_CURRENT_LIST_DIR}/../tools/pack_mcp.py ${CMAKE_CURRENT_LIST_DIR}/../mcp/hapanel_mcp ${mcpzip}
    DEPENDS ${mcpsrc} ${CMAKE_CURRENT_LIST_DIR}/../tools/pack_mcp.py VERBATIM)
add_custom_target(hapanel_mcp_zip DEPENDS ${mcpzip})
target_add_binary_data(${COMPONENT_LIB} ${mcpzip} BINARY DEPENDS hapanel_mcp_zip)

# LVGL's allocator lives in this component (lv_mem_psram.c) but only LVGL calls it: make the linker keep it.
foreach(sym lv_mem_init lv_mem_deinit lv_malloc_core lv_realloc_core lv_free_core lv_mem_add_pool lv_mem_remove_pool
            lv_mem_monitor_core lv_mem_test_core)
    target_link_libraries(${COMPONENT_LIB} INTERFACE "-u ${sym}")
endforeach()
