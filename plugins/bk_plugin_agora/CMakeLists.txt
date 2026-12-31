if(COMMAND armino_component_register)
    set(srcs "src/bk_plugin_agora.c")
    armino_component_register(
        SRCS "${srcs}"
        INCLUDE_DIRS "include"
        REQUIRES bk_port
    )
else()
    add_library(bk_plugin_agora STATIC src/bk_plugin_agora.c)
    target_include_directories(bk_plugin_agora PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(bk_plugin_agora PUBLIC bk_port)
endif()
