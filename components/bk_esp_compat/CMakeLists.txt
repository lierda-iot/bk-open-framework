if(COMMAND armino_component_register)
    set(srcs)
    if(CONFIG_BK_OF_ESP_COMPAT_ENABLE)
        list(APPEND srcs
            "src/bk_esp_compat.c"
            "src/bk_esp_freertos.c"
            "src/bk_esp_gpio.c"
            "src/bk_esp_i2c.c"
            "src/bk_esp_uart.c"
            "src/bk_esp_ledc.c"
        )
    endif()
    armino_component_register(
        SRCS "${srcs}"
        INCLUDE_DIRS "include"
        REQUIRES bk_port bk_core_event bk_kv_storage bk_button bk_led_effect
        PRIV_REQUIRES driver
    )
    if(CONFIG_BK_OF_ESP_COMPAT_ENABLE AND DEFINED COMPONENT_LIB AND TARGET "${COMPONENT_LIB}")
        target_compile_definitions("${COMPONENT_LIB}" PRIVATE BK_OF_TARGET_ARMINO=1)
    endif()
else()
    add_library(bk_esp_compat STATIC
        src/bk_esp_compat.c
        src/bk_esp_freertos.c
        src/bk_esp_gpio.c
        src/bk_esp_i2c.c
        src/bk_esp_uart.c
        src/bk_esp_ledc.c
    )
    target_include_directories(bk_esp_compat PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_include_directories(bk_esp_compat PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include_esp_idf")
    if(NOT APPLE)
        target_compile_definitions(bk_esp_compat PUBLIC _GNU_SOURCE)
    endif()
    target_link_libraries(bk_esp_compat PUBLIC
        bk_port bk_core_event bk_kv_storage bk_button bk_led_effect pthread
    )
endif()
