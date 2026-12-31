if(COMMAND armino_component_register)
    set(srcs)
    set(priv_incs)
    if(CONFIG_BK_OF_CAM_GC2083_ENABLE AND CONFIG_CSI_CAMERA)
        list(APPEND srcs
            "src/bk_cam_gc2083_core.c"
            "src/bk_cam_gc2083_armino.c"
        )
        if(DEFINED ENV{ARMINO_AP_DIR} AND EXISTS "$ENV{ARMINO_AP_DIR}/components/bk_peripheral/src/csi")
            list(APPEND priv_incs "$ENV{ARMINO_AP_DIR}/components/bk_peripheral/src/csi")
        endif()
    endif()

    set(reqs bk_port bk_camera bk_peripheral)
    if(EXISTS "$ENV{ARMINO_PATH}/ap/components/avdk_driver" OR EXISTS "$ENV{ARMINO_AP_DIR}/components/avdk_driver")
        list(APPEND reqs avdk_driver)
    endif()

    armino_component_register(
        SRCS "${srcs}"
        INCLUDE_DIRS "include"
        PRIV_INCLUDE_DIRS "${priv_incs}"
        REQUIRES ${reqs}
        PRIV_REQUIRES avdk_utils
    )

    if(CONFIG_BK_OF_CAM_GC2083_ENABLE AND CONFIG_CSI_CAMERA AND DEFINED COMPONENT_LIB AND TARGET "${COMPONENT_LIB}")
        target_compile_definitions("${COMPONENT_LIB}" PRIVATE BK_OF_TARGET_ARMINO=1)
        target_link_libraries("${COMPONENT_LIB}" INTERFACE "-u gc2083_detect")
    endif()
else()
    add_library(bk_cam_gc2083 STATIC src/bk_cam_gc2083_core.c)
    target_include_directories(bk_cam_gc2083 PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(bk_cam_gc2083 PUBLIC bk_port)
endif()
