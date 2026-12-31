# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.20)
project(bk_open_framework C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_options(-Wall -Wextra -Werror)

option(BK_ENABLE_SANITIZERS "Enable AddressSanitizer and UndefinedBehaviorSanitizer on host" ON)
option(BK_OF_ENABLE_GPL_CARPLAY "Opt-in optional GPL-3.0-or-later bk_carplay component and tests" OFF)
if(BK_OF_ENABLE_GPL_CARPLAY AND (CONFIG_BK_OF_NET_DIAG_ENABLE OR CONFIG_BK_OF_NET_MGMT_ENABLE))
    message(FATAL_ERROR "GPL-3.0-or-later bk_carplay cannot be combined with the proprietary prebuilt bk_net_diag / bk_net_mgmt libraries (LicenseRef-Lierda-Binary-1.0). Disable one of them.")
endif()
if(BK_ENABLE_SANITIZERS AND NOT CMAKE_CROSSCOMPILING)
    add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
endif()

enable_testing()

add_subdirectory(components/bk_port)
add_subdirectory(components/bk_core_event)
add_subdirectory(components/bk_kv_storage)
add_subdirectory(components/bk_health)
add_subdirectory(components/bk_board)
add_subdirectory(components/bk_net)
add_subdirectory(components/bk_modem_ecm)
add_subdirectory(components/bk_button)
add_subdirectory(components/bk_ch390)
add_subdirectory(components/bk_led_effect)
add_subdirectory(components/bk_audio_session)
add_subdirectory(components/bk_audio_mixer)
add_subdirectory(components/bk_video_frame_pool)
add_subdirectory(components/bk_cam_gc2083)
add_subdirectory(components/bk_ui_core)
add_subdirectory(components/bk_xiaozhi)
add_subdirectory(components/bk_ota)
add_subdirectory(components/bk_esp_compat)
include(components/bk_esp_compat/cmake/bk_esp_idf_compat.cmake)
bk_esp_add_managed_components("${CMAKE_CURRENT_SOURCE_DIR}/components/bk_esp_compat/managed_components")
if(TARGET espressif__esp_cam_sensor AND TARGET espressif__esp_sccb_intf)
    add_subdirectory(components/bk_esp_cam_bridge)
endif()
add_subdirectory(components/bk_esp_now)
add_subdirectory(components/bk_modem_uart)
add_subdirectory(components/bk_net_diag)
add_subdirectory(components/bk_net_mgmt)
if(BK_OF_ENABLE_GPL_CARPLAY)
    add_subdirectory(components/bk_carplay)
endif()
add_subdirectory(components/bk_video_push)
add_subdirectory(components/bk_http_vfs)

add_subdirectory(product_components/bk_motion)
add_subdirectory(product_components/bk_robot_face)
add_subdirectory(product_components/bk_battery_policy)
add_subdirectory(plugins/bk_plugin_agora)

add_subdirectory(products/bk7259_robot)

add_executable(test_bk_port components/bk_port/tests/test_bk_port.c)
target_link_libraries(test_bk_port PRIVATE bk_port pthread)
add_test(NAME test_bk_port COMMAND test_bk_port)

add_executable(test_event_loop components/bk_core_event/tests/test_event_loop.c)
target_link_libraries(test_event_loop PRIVATE bk_core_event bk_port)
add_test(NAME test_event_loop COMMAND test_event_loop)

add_executable(test_storage_security components/bk_kv_storage/tests/test_storage_security.c)
target_link_libraries(test_storage_security PRIVATE bk_kv_storage bk_port)
add_test(NAME test_storage_security COMMAND test_storage_security)

add_executable(test_board_caps components/bk_board/tests/test_board_caps.c)
target_link_libraries(test_board_caps PRIVATE bk_board bk_health bk_port)
add_test(NAME test_board_caps COMMAND test_board_caps)

add_executable(test_net_fsm components/bk_net/tests/test_net_fsm.c)
target_link_libraries(test_net_fsm PRIVATE bk_net bk_kv_storage bk_core_event bk_port)
add_test(NAME test_net_fsm COMMAND test_net_fsm)

add_executable(test_modem_ecm components/bk_modem_ecm/tests/test_modem_ecm.c)
target_link_libraries(test_modem_ecm PRIVATE bk_modem_ecm bk_net bk_kv_storage bk_core_event bk_port pthread)
add_test(NAME test_modem_ecm COMMAND test_modem_ecm)

add_executable(example_wifi_scan examples/wifi_scan/main.c)
target_link_libraries(example_wifi_scan PRIVATE bk_net bk_board bk_kv_storage bk_core_event bk_port)
add_test(NAME example_wifi_scan COMMAND example_wifi_scan)

add_executable(example_ble_wifi_provision examples/ble_wifi_provision/main.c)
target_link_libraries(example_ble_wifi_provision PRIVATE bk_net bk_board bk_kv_storage bk_core_event bk_port)
add_test(NAME example_ble_wifi_provision COMMAND example_ble_wifi_provision)

add_executable(example_lan_device examples/lan_device/main.c)
target_link_libraries(example_lan_device PRIVATE bk_net bk_board bk_port)
add_test(NAME example_lan_device COMMAND example_lan_device)

add_executable(test_ch390_bus components/bk_ch390/tests/test_ch390_bus.c)
target_link_libraries(test_ch390_bus PRIVATE bk_ch390)
add_test(NAME test_ch390_bus COMMAND test_ch390_bus)

add_executable(example_ch390_eth examples/ch390_eth/main.c)
target_link_libraries(example_ch390_eth PRIVATE bk_ch390 bk_board bk_port)
add_test(NAME example_ch390_eth COMMAND example_ch390_eth)

add_executable(test_peripherals_and_media components/bk_button/tests/test_peripherals_and_media.c)
target_link_libraries(test_peripherals_and_media PRIVATE
    bk_button bk_led_effect bk_audio_mixer bk_audio_session
    bk_video_frame_pool bk_ui_core bk_board bk_port )
add_test(NAME test_peripherals_and_media COMMAND test_peripherals_and_media)

add_executable(example_audio_player examples/audio_player/main.c)
target_link_libraries(example_audio_player PRIVATE bk_audio_mixer bk_audio_session bk_board bk_port)
add_test(NAME example_audio_player COMMAND example_audio_player)

add_executable(example_camera_preview examples/camera_preview/main.c)
target_link_libraries(example_camera_preview PRIVATE bk_video_frame_pool bk_ui_core bk_board bk_port)
add_test(NAME example_camera_preview COMMAND example_camera_preview)

add_executable(example_face_recognition
    examples/face_recognition/main.c
    examples/face_recognition/face_algo.c
    examples/face_recognition/face_ui_osd.c
)
target_include_directories(example_face_recognition PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/examples/face_recognition")
target_link_libraries(example_face_recognition PRIVATE m)
add_test(NAME example_face_recognition COMMAND example_face_recognition)

add_executable(example_peripheral_control examples/peripheral_control/main.c)
target_link_libraries(example_peripheral_control PRIVATE bk_button bk_led_effect bk_board bk_port)
add_test(NAME example_peripheral_control COMMAND example_peripheral_control)

find_library(BK_HOST_OPUS_LIBRARY NAMES opus opus.0)

add_executable(test_xiaozhi_ota components/bk_xiaozhi/tests/test_xiaozhi_ota.c)
target_link_libraries(test_xiaozhi_ota PRIVATE bk_xiaozhi bk_net bk_board bk_port)
add_test(NAME test_xiaozhi_ota COMMAND test_xiaozhi_ota)

add_executable(test_protocol_xiaozhi components/bk_xiaozhi/tests/test_protocol_xiaozhi.c)
target_link_libraries(test_protocol_xiaozhi PRIVATE bk_xiaozhi bk_audio_session bk_net bk_board bk_port)
if(BK_HOST_OPUS_LIBRARY)
    add_test(NAME test_protocol_xiaozhi COMMAND test_protocol_xiaozhi)
else()
    message(STATUS "Skipping test_protocol_xiaozhi runtime test: libopus not found")
endif()

add_executable(example_xiaozhi_robot examples/xiaozhi_robot/main.c)
target_link_libraries(example_xiaozhi_robot PRIVATE
    bk_robot_product bk_xiaozhi bk_motion bk_robot_face bk_battery_policy bk_plugin_agora
    bk_ui_core bk_audio_session bk_net bk_kv_storage bk_core_event bk_board bk_port )
if(BK_HOST_OPUS_LIBRARY)
    add_test(NAME example_xiaozhi_robot COMMAND example_xiaozhi_robot)
else()
    message(STATUS "Skipping example_xiaozhi_robot runtime test: libopus not found")
endif()

add_executable(example_display_lvgl examples/display_lvgl/main.c)
target_link_libraries(example_display_lvgl PRIVATE bk_robot_face bk_ui_core bk_board bk_port)
add_test(NAME example_display_lvgl COMMAND example_display_lvgl)

if(TARGET espressif__qrcode)
    add_executable(example_qrcode_display examples/qrcode_display/main.c)
    target_link_libraries(example_qrcode_display PRIVATE espressif__qrcode bk_esp_compat bk_port)
    add_test(NAME example_qrcode_display COMMAND example_qrcode_display)
endif()

add_executable(example_key_mate
    examples/key_mate/main.c
    examples/key_mate/app/key_mate_audio_sync.c
    examples/key_mate/app/key_mate_config.c
    examples/key_mate/app/key_mate_kbd.c
    examples/key_mate/app/usb_ls_decoder.c
)
target_include_directories(example_key_mate PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/examples/key_mate/app")
add_test(NAME example_key_mate COMMAND example_key_mate)

add_executable(test_ota_fsm components/bk_ota/tests/test_ota_fsm.c)
target_link_libraries(test_ota_fsm PRIVATE bk_ota bk_kv_storage bk_board bk_port)
add_test(NAME test_ota_fsm COMMAND test_ota_fsm)

add_subdirectory(components/bk_esp_compat/tests/mock_espressif_comp)

add_executable(test_esp_compat components/bk_esp_compat/tests/test_esp_compat.c)
target_include_directories(test_esp_compat BEFORE PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_esp_compat/include_esp_idf"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_esp_compat/include_esp_idf_host"
)
target_link_libraries(test_esp_compat PRIVATE mock_espressif_comp bk_esp_compat bk_port)
add_test(NAME test_esp_compat COMMAND test_esp_compat)

if(TARGET espressif__json_generator AND TARGET espressif__jsmn AND
   TARGET espressif__esp_io_expander AND TARGET espressif__esp_io_expander_tca9554 AND
   TARGET espressif__aht20 AND TARGET espressif__button)
    add_executable(test_esp_registry_benchmarks
        components/bk_esp_compat/tests/test_esp_registry_benchmarks.c)
    target_link_libraries(test_esp_registry_benchmarks PRIVATE
        espressif__json_generator
        espressif__jsmn
        espressif__esp_io_expander
        espressif__esp_io_expander_tca9554
        espressif__aht20
        espressif__button
        bk_esp_compat bk_port m
    )
    add_test(NAME test_esp_registry_benchmarks COMMAND test_esp_registry_benchmarks)
endif()

add_executable(test_esp_i2c components/bk_esp_compat/tests/test_esp_i2c.c)
target_link_libraries(test_esp_i2c PRIVATE bk_esp_compat bk_port)

add_executable(test_bk_esp_now_frame components/bk_esp_now/tests/test_bk_esp_now_frame.c)
target_link_libraries(test_bk_esp_now_frame PRIVATE bk_esp_now bk_port)
add_test(NAME test_bk_esp_now_frame COMMAND test_bk_esp_now_frame)

add_executable(test_bk_esp_now components/bk_esp_now/tests/test_bk_esp_now.c)
target_link_libraries(test_bk_esp_now PRIVATE bk_esp_now bk_port)
add_test(NAME test_bk_esp_now COMMAND test_bk_esp_now)

add_executable(example_esp_now_probe examples/esp_now_probe/main.c)
target_link_libraries(example_esp_now_probe PRIVATE bk_esp_now bk_port)
add_test(NAME example_esp_now_probe COMMAND example_esp_now_probe)
add_test(NAME test_esp_i2c COMMAND test_esp_i2c)

if(TARGET espressif__qrcode)
    add_executable(test_esp_qrcode components/bk_esp_compat/tests/test_esp_qrcode.c)
    target_link_libraries(test_esp_qrcode PRIVATE espressif__qrcode bk_esp_compat bk_port)
    add_test(NAME test_esp_qrcode COMMAND test_esp_qrcode)
endif()

if(TARGET espressif__esp_schedule)
    add_executable(test_esp_schedule components/bk_esp_compat/tests/test_esp_schedule.c)
    target_link_libraries(test_esp_schedule PRIVATE espressif__esp_schedule bk_esp_compat bk_kv_storage bk_port m)
    add_test(NAME test_esp_schedule COMMAND test_esp_schedule)
endif()

if(TARGET espressif__esp-modbus)
    add_executable(test_esp_modbus components/bk_esp_compat/tests/test_esp_modbus.c)
    target_link_libraries(test_esp_modbus PRIVATE espressif__esp-modbus bk_esp_compat bk_port pthread)
    add_test(NAME test_esp_modbus COMMAND test_esp_modbus)
endif()

add_executable(test_modem_uart components/bk_modem_uart/tests/test_modem_uart.c)
target_link_libraries(test_modem_uart PRIVATE bk_modem_uart bk_port pthread)
add_test(NAME test_modem_uart COMMAND test_modem_uart)

set(_net_diag_hdr_test "${CMAKE_CURRENT_BINARY_DIR}/test_net_diag_headers.c")
file(WRITE "${_net_diag_hdr_test}"
    "#include \"bk_net_diag.h\"\n"
    "int main(void) {\n"
    "    bk_net_diag_check_cfg_t c = {0};\n"
    "    bk_net_diag_dl_cfg_t d = {0};\n"
    "    bk_net_diag_tcp_probe_cfg_t t = {0};\n"
    "    bk_net_diag_ping_cfg_t p = {0};\n"
    "    return (sizeof(c) > 0 && sizeof(d) > 0 && sizeof(t) > 0 && sizeof(p) > 0) ? 0 : 1;\n"
    "}\n"
)
add_executable(test_net_diag_headers "${_net_diag_hdr_test}")
target_link_libraries(test_net_diag_headers PRIVATE bk_net_diag bk_port)
add_test(NAME test_net_diag_headers COMMAND test_net_diag_headers)

set(_net_mgmt_hdr_test "${CMAKE_CURRENT_BINARY_DIR}/test_net_mgmt_headers.c")
file(WRITE "${_net_mgmt_hdr_test}"
    "#include \"bk_net_mgmt.h\"\n"
    "#include \"lsd_net_mgmt.h\"\n"
    "int main(void) {\n"
    "    bk_net_mgmt_config_t cfg = {0};\n"
    "    bk_net_mgmt_status_t st = {0};\n"
    "    bk_net_mgmt_quality_t q = {0};\n"
    "    lsd_net_if_t lif = LSD_NET_NONE;\n"
    "    return (sizeof(cfg) > 0 && sizeof(st) > 0 && sizeof(q) > 0 && lif == LSD_NET_NONE) ? 0 : 1;\n"
    "}\n"
)
add_executable(test_net_mgmt_headers "${_net_mgmt_hdr_test}")
target_link_libraries(test_net_mgmt_headers PRIVATE bk_net_mgmt bk_net_diag bk_core_event bk_port)
add_test(NAME test_net_mgmt_headers COMMAND test_net_mgmt_headers)

if(BK_OF_ENABLE_GPL_CARPLAY)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_carplay/src/bk_carplay_session.c")
        add_executable(test_bk_carplay components/bk_carplay/tests/test_bk_carplay.c)
        target_link_libraries(test_bk_carplay PRIVATE bk_carplay bk_port)
        add_test(NAME test_bk_carplay COMMAND test_bk_carplay)

        add_executable(example_carplay examples/carplay/main.c)
        target_link_libraries(example_carplay PRIVATE bk_carplay bk_port)
        add_test(NAME example_carplay COMMAND example_carplay)
    else()
        set(_carplay_hdr_test "${CMAKE_CURRENT_BINARY_DIR}/test_bk_carplay_headers.c")
        file(WRITE "${_carplay_hdr_test}"
            "#include \"bk_carplay.h\"\n"
            "#include \"bk_carplay_airplay.h\"\n"
            "#include \"bk_carplay_display.h\"\n"
            "#include \"bk_carplay_iap2.h\"\n"
            "#include \"bk_carplay_lockdown.h\"\n"
            "#include \"bk_carplay_ncm.h\"\n"
            "#include \"bk_carplay_pcm.h\"\n"
            "#include \"bk_carplay_usbmux.h\"\n"
            "#include \"bk_carplay_video_hw.h\"\n"
            "#include \"bk_carplay_video_queue.h\"\n"
            "int main(void) {\n"
            "    bk_cp_config_t cfg = {0};\n"
            "    bk_cp_status_t st = {0};\n"
            "    return (sizeof(cfg) > 0 && sizeof(st) > 0) ? 0 : 1;\n"
            "}\n"
        )
        add_executable(test_bk_carplay_headers "${_carplay_hdr_test}")
        target_link_libraries(test_bk_carplay_headers PRIVATE bk_carplay bk_port)
        add_test(NAME test_bk_carplay_headers COMMAND test_bk_carplay_headers)
    endif()
endif()

add_executable(test_robot_link
    examples/xiaozhi_robot/tests/test_robot_link.c
    examples/xiaozhi_robot/app/robot_link.c)
target_include_directories(test_robot_link PRIVATE examples/xiaozhi_robot/app)
target_link_libraries(test_robot_link PRIVATE bk_port pthread)
add_test(NAME test_robot_link COMMAND test_robot_link)

add_executable(test_video_push components/bk_video_push/tests/test_video_push.c)
target_link_libraries(test_video_push PRIVATE bk_video_push bk_port pthread)
add_test(NAME test_video_push COMMAND test_video_push)

add_executable(example_video_push
    examples/video_push/main.c
)
target_link_libraries(example_video_push PRIVATE bk_video_push bk_http_vfs bk_port pthread)
add_test(NAME example_video_push COMMAND example_video_push)

add_executable(test_http_vfs components/bk_http_vfs/tests/test_http_vfs.c)
target_link_libraries(test_http_vfs PRIVATE bk_http_vfs bk_port pthread)
add_test(NAME test_http_vfs COMMAND test_http_vfs)

add_executable(test_bk_cam_gc2083 components/bk_cam_gc2083/tests/test_bk_cam_gc2083.c)
target_link_libraries(test_bk_cam_gc2083 PRIVATE bk_cam_gc2083 bk_port)
add_test(NAME test_bk_cam_gc2083 COMMAND test_bk_cam_gc2083)

add_executable(test_product_components tests/test_product_components.c)
target_link_libraries(test_product_components PRIVATE bk_motion bk_robot_face bk_battery_policy bk_ui_core bk_board bk_port)
add_test(NAME test_product_components COMMAND test_product_components)

add_executable(test_public_headers_cpp tests/test_public_headers_cpp.cpp)
target_compile_options(test_public_headers_cpp PRIVATE -Wpedantic)
target_link_libraries(test_public_headers_cpp PRIVATE
    bk_port bk_core_event bk_kv_storage bk_health bk_board bk_net
    bk_modem_ecm bk_button bk_led_effect bk_audio_session bk_audio_mixer
    bk_video_frame_pool bk_cam_gc2083 bk_ui_core bk_xiaozhi bk_ota
    bk_esp_now bk_modem_uart bk_net_diag bk_net_mgmt bk_video_push bk_http_vfs
    bk_motion bk_robot_face bk_battery_policy bk_plugin_agora
)
if(TARGET bk_esp_cam_bridge)
    target_link_libraries(test_public_headers_cpp PRIVATE bk_esp_cam_bridge)
    target_compile_definitions(test_public_headers_cpp PRIVATE BK_OF_TEST_HAS_ESP_CAM_BRIDGE=1)
endif()
add_test(NAME test_public_headers_cpp COMMAND test_public_headers_cpp)

if(TARGET bk_esp_cam_bridge)
    add_executable(test_bk_esp_cam_bridge components/bk_esp_cam_bridge/tests/test_bk_esp_cam_bridge.c)
    target_link_libraries(test_bk_esp_cam_bridge PRIVATE bk_esp_cam_bridge bk_esp_compat bk_port)
    add_test(NAME test_bk_esp_cam_bridge COMMAND test_bk_esp_cam_bridge)
endif()

# Compile & verify ALL Armino target code paths (bk_port_armino.c + mbedTLS wss:// + <modules/opus.h> + all components & robot product)
add_executable(test_armino_target_adapter
    tests/test_armino_target_adapter.c
    components/bk_port/armino/bk_port_armino.c
    components/bk_xiaozhi/transport_websocket/src/bk_ws_transport.c
    components/bk_xiaozhi/protocol_xiaozhi/src/bk_protocol_xiaozhi.c
    components/bk_audio_session/src/bk_audio_session.c
    components/bk_audio_mixer/src/bk_audio_mixer.c
    components/bk_video_frame_pool/src/bk_video_frame_pool.c
    components/bk_ui_core/src/bk_ui_core.c
    components/bk_board/src/bk_board.c
    components/bk_health/src/bk_health.c
    components/bk_button/src/bk_button.c
    components/bk_led_effect/src/bk_led_effect.c
    components/bk_net/src/bk_net.c
    components/bk_net/src/bk_provision.c
    components/bk_net/src/bk_lan.c
    components/bk_kv_storage/src/bk_kv_storage.c
    components/bk_core_event/src/bk_core_event.c
    components/bk_ota/src/bk_ota.c
    components/bk_esp_compat/src/bk_esp_compat.c
    components/bk_esp_compat/src/bk_esp_freertos.c
    components/bk_esp_compat/src/bk_esp_gpio.c
    product_components/bk_motion/src/bk_motion.c
    product_components/bk_robot_face/src/bk_robot_face.c
    product_components/bk_battery_policy/src/bk_battery_policy.c
    plugins/bk_plugin_agora/src/bk_plugin_agora.c
    products/bk7259_robot/src/bk_robot_product.c
)
target_compile_definitions(test_armino_target_adapter PRIVATE
    BK_OF_BUILDING_TARGET_ARMINO=1
    CONFIG_SOC_BK7259=1
)
target_include_directories(test_armino_target_adapter PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/tests/armino_sdk_stub/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_port/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_xiaozhi/transport_websocket/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_xiaozhi/protocol_xiaozhi/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_audio_session/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_audio_mixer/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_video_frame_pool/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_ui_core/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_board/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_health/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_button/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_led_effect/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_net/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_kv_storage/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_core_event/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_ota/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/components/bk_esp_compat/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/product_components/bk_motion/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/product_components/bk_robot_face/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/product_components/bk_battery_policy/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/plugins/bk_plugin_agora/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/products/bk7259_robot/include"
)
target_link_libraries(test_armino_target_adapter PRIVATE pthread)
add_test(NAME test_armino_target_adapter COMMAND test_armino_target_adapter)
