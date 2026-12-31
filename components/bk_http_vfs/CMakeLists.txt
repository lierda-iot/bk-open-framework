if(COMMAND armino_component_register)
    set(srcs)
    if(CONFIG_BK_OF_HTTP_VFS_ENABLE AND CONFIG_VFS AND CONFIG_PSA_MBEDTLS)
        list(APPEND srcs
            "src/bk_http_tiny.c"
            "src/bk_http_vfs.c"
        )
    endif()
    armino_component_register(
        SRCS "${srcs}"
        INCLUDE_DIRS "include"
        REQUIRES bk_port
        PRIV_REQUIRES bk_vfs lwip_intf_v2_1 psa_mbedtls
    )
    if(CONFIG_BK_OF_HTTP_VFS_ENABLE AND CONFIG_VFS AND CONFIG_PSA_MBEDTLS)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE BK_OF_BUILDING_TARGET_ARMINO=1)
    endif()
else()
    add_library(bk_http_vfs STATIC
        src/bk_http_vfs.c
    )
    target_include_directories(bk_http_vfs PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(bk_http_vfs PUBLIC bk_port)
endif()
