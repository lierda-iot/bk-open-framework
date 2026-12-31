if(COMMAND armino_component_register)
    if(CONFIG_BK_OF_NET_MGMT_ENABLE AND CONFIG_BK_OF_CARPLAY_ENABLE)
        message(FATAL_ERROR "Proprietary prebuilt bk_net_mgmt (LicenseRef-Lierda-Binary-1.0) cannot be linked with GPL-3.0-or-later bk_carplay (CONFIG_BK_OF_CARPLAY_ENABLE=y).")
    endif()
    armino_component_register(
        INCLUDE_DIRS "include"
        REQUIRES bk_port bk_core_event bk_net_diag
        PRIV_REQUIRES lwip_intf_v2_1 bk_wifi bk_netif bk_event
    )
    if(CONFIG_BK_OF_NET_MGMT_ENABLE)
        armino_build_get_property(armino_soc ARMINO_SOC)
        string(REGEX REPLACE "_(ap|cp)$" "" _soc_base "${armino_soc}")
        set(_prebuilt_a "${CMAKE_CURRENT_SOURCE_DIR}/prebuilt/${armino_soc}/libbk_net_mgmt.a")
        if(NOT EXISTS "${_prebuilt_a}")
            set(_prebuilt_a "${CMAKE_CURRENT_SOURCE_DIR}/prebuilt/${_soc_base}/libbk_net_mgmt.a")
        endif()
        if(NOT EXISTS "${_prebuilt_a}")
            message(FATAL_ERROR
                "Missing prebuilt library for bk_net_mgmt (checked prebuilt/${armino_soc}/ and prebuilt/${_soc_base}/). "
                "Run './tools/bk fetch-prebuilt --soc ${_soc_base} --component bk_net_mgmt' first."
            )
        endif()
        add_prebuilt_library(bk_net_mgmt_prebuilt "${_prebuilt_a}"
            REQUIRES bk_port bk_core_event bk_net_diag
            PRIV_REQUIRES lwip_intf_v2_1 bk_wifi bk_netif bk_event
        )
        target_link_libraries(${COMPONENT_LIB} INTERFACE bk_net_mgmt_prebuilt)
    endif()
else()
    add_library(bk_net_mgmt INTERFACE)
    target_include_directories(bk_net_mgmt INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
    target_link_libraries(bk_net_mgmt INTERFACE bk_port bk_core_event bk_net_diag)
endif()
