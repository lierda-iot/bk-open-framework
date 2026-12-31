if(COMMAND armino_component_register)
    set(srcs)
    if(CONFIG_BK_OF_ESP_NOW_ENABLE)
        list(APPEND srcs
            "src/bk_esp_now_frame.c"
            "src/bk_esp_now.c"
            "src/bk_esp_now_armino.c"
        )
    endif()
    armino_component_register(
        SRCS "${srcs}"
        INCLUDE_DIRS "include"
        REQUIRES bk_port
        PRIV_REQUIRES bk_wifi
    )
else()
    add_library(bk_esp_now STATIC
        src/bk_esp_now_frame.c
        src/bk_esp_now.c
    )
    target_include_directories(bk_esp_now PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(bk_esp_now PUBLIC bk_port)
endif()
