if(COMMAND armino_component_register)
    set(srcs)
    if(CONFIG_BK_OF_VIDEO_PUSH_ENABLE)
        list(APPEND srcs
            "src/bk_video_push.c"
        )
    endif()
    armino_component_register(
        SRCS "${srcs}"
        INCLUDE_DIRS "include"
        REQUIRES bk_port
        PRIV_REQUIRES lwip_intf_v2_1
    )
    if(CONFIG_BK_OF_VIDEO_PUSH_ENABLE)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BK_OF_BUILDING_TARGET_ARMINO=1)
    endif()
else()
    add_library(bk_video_push STATIC
        src/bk_video_push.c
    )
    target_include_directories(bk_video_push PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(bk_video_push PUBLIC bk_port)
endif()
