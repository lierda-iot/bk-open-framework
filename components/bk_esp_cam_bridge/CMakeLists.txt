if(COMMAND armino_component_register)
    set(srcs)
    if(CONFIG_BK_OF_ESP_CAM_BRIDGE_ENABLE)
        list(APPEND srcs "src/bk_esp_cam_bridge_core.c")
        if(CONFIG_BK_CAMERA)
            list(APPEND srcs "src/bk_esp_cam_bridge_armino.c")
        endif()
    endif()

    set(reqs bk_port bk_esp_compat espressif__esp_sccb_intf espressif__esp_cam_sensor bk_camera)
    if(EXISTS "$ENV{ARMINO_PATH}/ap/components/avdk_driver" OR EXISTS "$ENV{ARMINO_AP_DIR}/components/avdk_driver")
        list(APPEND reqs avdk_driver)
    endif()

    armino_component_register(
        SRCS "${srcs}"
        INCLUDE_DIRS "include"
        PRIV_INCLUDE_DIRS "src"
        REQUIRES ${reqs}
        PRIV_REQUIRES avdk_utils bk_peripheral
    )

    if(CONFIG_BK_OF_ESP_CAM_BRIDGE_ENABLE AND DEFINED COMPONENT_LIB AND TARGET "${COMPONENT_LIB}")
        target_compile_definitions("${COMPONENT_LIB}" PRIVATE BK_OF_TARGET_ARMINO=1)
        # Only core.c includes ESP-IDF overlay headers ("driver/gpio.h"); use -iquote so
        # double-quoted ESP-IDF headers resolve before Armino's -I paths while armino.c stays native.
        set_source_files_properties(
            "${CMAKE_CURRENT_SOURCE_DIR}/src/bk_esp_cam_bridge_core.c"
            PROPERTIES COMPILE_OPTIONS
            "-iquote;${CMAKE_CURRENT_SOURCE_DIR}/../bk_esp_compat/include_esp_idf"
        )
    endif()
else()
    add_library(bk_esp_cam_bridge STATIC src/bk_esp_cam_bridge_core.c)
    target_include_directories(bk_esp_cam_bridge
        PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/include"
        PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
    )
    target_include_directories(bk_esp_cam_bridge BEFORE PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/../bk_esp_compat/include_esp_idf"
        "${CMAKE_CURRENT_SOURCE_DIR}/../bk_esp_compat/include_esp_idf_host"
    )
    target_link_libraries(bk_esp_cam_bridge PUBLIC
        bk_port bk_esp_compat espressif__esp_sccb_intf espressif__esp_cam_sensor
    )
endif()
