if(COMMAND armino_component_register)
    set(srcs)
    if(CONFIG_BK_OF_KV_STORAGE_ENABLE)
        list(APPEND srcs "src/bk_kv_storage.c")
    endif()
    armino_component_register(
        SRCS "${srcs}"
        INCLUDE_DIRS "include"
        REQUIRES bk_port
    )
else()
    add_library(bk_kv_storage STATIC src/bk_kv_storage.c)
    target_include_directories(bk_kv_storage PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(bk_kv_storage PUBLIC bk_port)
endif()
