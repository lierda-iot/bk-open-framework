set(srcs ap_main.c)
set(priv_req bk_board bk_core_event bk_kv_storage bk_net bk_wifi bk_cli)

# Backend selection: AVDK (bk_network_provisioning) vs bk_idk (ble_boarding).
# The AVDK build expands component requirements before sdkconfig.cmake exists,
# so CONFIG_BK_NETWORK_PROVISIONING is undefined in that pass. Fall back to
# detecting the SDK layout: AVDK ships ap/components/bk_network_provisioning,
# bk_idk does not.
set(_prov_avdk FALSE)
if(CONFIG_BK_NETWORK_PROVISIONING)
    set(_prov_avdk TRUE)
else()
    foreach(_root "${ARMINO_PATH}" "${armino_path}" "$ENV{ARMINO_PATH}")
        if(_root AND EXISTS "${_root}/ap/components/bk_network_provisioning")
            set(_prov_avdk TRUE)
            break()
        endif()
    endforeach()
    if(NOT _prov_avdk AND DEFINED COMPONENT_DIR)
        set(_dir "${COMPONENT_DIR}")
        foreach(_i RANGE 1 6)
            get_filename_component(_dir "${_dir}/.." ABSOLUTE)
            if(EXISTS "${_dir}/ap/components/bk_network_provisioning")
                set(_prov_avdk TRUE)
                break()
            endif()
        endforeach()
    endif()
endif()

if(_prov_avdk)
    list(APPEND srcs prov_port_avdk.c)
    list(APPEND priv_req bk_network_provisioning)
    if(CONFIG_SYS_CPU0)
        list(APPEND priv_req bk_wifi_csi)
    endif()
else()
    list(APPEND srcs prov_port_boarding.c)
    list(APPEND priv_req bt bk_bluetooth easy_flash lwip_intf_v2_1)
endif()

armino_component_register(SRCS "${srcs}"
                          INCLUDE_DIRS "."
                          PRIV_REQUIRES "${priv_req}")
