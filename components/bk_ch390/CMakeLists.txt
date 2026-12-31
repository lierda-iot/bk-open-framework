# SPDX-License-Identifier: Apache-2.0
if(COMMAND armino_component_register)
    set(srcs)
    set(incs)

    if(CONFIG_BK_OF_CH390_ENABLE)
        list(APPEND srcs
            "src/ch390.c"
            "src/ch390_bus.c"
        )
        list(APPEND incs
            "include"
            "src"
        )
    endif()

    armino_component_register(SRCS "${srcs}"
        INCLUDE_DIRS "${incs}"
        REQUIRES bk_port
        PRIV_REQUIRES bk_common lwip_intf_v2_1 driver)
else()
    add_library(bk_ch390 STATIC src/ch390_bus.c)
    target_include_directories(bk_ch390 PUBLIC include src)
    target_link_libraries(bk_ch390 PUBLIC bk_port)
endif()
