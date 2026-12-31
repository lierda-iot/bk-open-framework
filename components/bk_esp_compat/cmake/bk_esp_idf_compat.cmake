# SPDX-License-Identifier: Apache-2.0
# BK Open Framework: ESP-IDF v5 Component CMake Bridge
# Bridges unmodified components from https://components.espressif.com/ into:
#   1) Armino SMP Phase 1 early requirement expansion (CMAKE_BUILD_EARLY_EXPANSION)
#   2) Armino SMP Phase 2 target component registration (armino_component_register)
#   3) Host posix_sim CMake builds (STATIC / INTERFACE libraries)

get_filename_component(_BK_ESP_COMPAT_CMAKE_DIR "${CMAKE_CURRENT_LIST_FILE}" DIRECTORY)
get_filename_component(_BK_ESP_COMPAT_ROOT_DIR "${_BK_ESP_COMPAT_CMAKE_DIR}" DIRECTORY)

# Expose built-in package_manager.cmake (espressif/cmake_utilities compat)
list(FIND CMAKE_MODULE_PATH "${_BK_ESP_COMPAT_CMAKE_DIR}" _bk_esp_mod_idx)
if(_bk_esp_mod_idx EQUAL -1)
    list(PREPEND CMAKE_MODULE_PATH "${_BK_ESP_COMPAT_CMAKE_DIR}")
endif()

# Provide ESP-IDF standard helper `add_prefix(<out_var> <prefix> <items...>)`
if(NOT COMMAND add_prefix)
    function(add_prefix var prefix)
        set(_out)
        foreach(_item IN LISTS ARGN)
            list(APPEND _out "${prefix}${_item}")
        endforeach()
        set(${var} "${_out}" PARENT_SCOPE)
    endfunction()
endif()

# Provide minimal ESP-IDF build/component property stubs (e.g. optional mdns checks in esp-modbus)
if(NOT COMMAND idf_build_get_property)
    function(idf_build_get_property var prop)
        set(${var} "" PARENT_SCOPE)
    endfunction()
endif()

if(NOT COMMAND idf_component_get_property)
    function(idf_component_get_property var comp prop)
        if(prop STREQUAL "COMPONENT_LIB")
            set(${var} "${comp}" PARENT_SCOPE)
        else()
            set(${var} "" PARENT_SCOPE)
        endif()
    endfunction()
endif()

# Provide ESP-IDF v5.3 version variables expected by component CMakeLists.txt
if(NOT DEFINED IDF_VERSION_MAJOR)
    set(IDF_VERSION_MAJOR 5)
endif()
if(NOT DEFINED IDF_VERSION_MINOR)
    set(IDF_VERSION_MINOR 3)
endif()
if(NOT DEFINED IDF_VERSION_PATCH)
    set(IDF_VERSION_PATCH 0)
endif()
if(NOT DEFINED IDF_TARGET)
    if(DEFINED ARMINO_SOC AND NOT "${ARMINO_SOC}" STREQUAL "")
        set(IDF_TARGET "${ARMINO_SOC}")
    elseif(DEFINED CONFIG_SOC_STR AND NOT "${CONFIG_SOC_STR}" STREQUAL "")
        set(IDF_TARGET "${CONFIG_SOC_STR}")
    else()
        set(IDF_TARGET "armino")
    endif()
endif()

# Default Host-build CMake feature flags for unmodified espressif/esp_sccb_intf & esp_cam_sensor.
# On Armino target builds these CONFIG_* variables are populated by Kconfig.
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT COMMAND armino_component_register)
    if(NOT DEFINED CONFIG_SOC_I2C_SUPPORTED)
        set(CONFIG_SOC_I2C_SUPPORTED ON)
    endif()
    if(NOT DEFINED CONFIG_CAMERA_SENSOR_MOTOR_DETECT_METHOD_STATIC_STORE)
        set(CONFIG_CAMERA_SENSOR_MOTOR_DETECT_METHOD_STATIC_STORE ON)
    endif()
    if(NOT DEFINED CONFIG_CAMERA_XCLK_USE_LEDC)
        set(CONFIG_CAMERA_XCLK_USE_LEDC ON)
    endif()
    if(NOT DEFINED CONFIG_CAMERA_OV2640)
        set(CONFIG_CAMERA_OV2640 ON)
    endif()
    if(NOT DEFINED CONFIG_CAMERA_GC0308)
        set(CONFIG_CAMERA_GC0308 ON)
    endif()
    if(NOT DEFINED CONFIG_CAMERA_GC2053)
        set(CONFIG_CAMERA_GC2053 ON)
    endif()
endif()

# Parse top-level dependency short names from a component's idf_component.yml
function(_bk_esp_parse_yml_deps yml_path out_var)
    set(_deps)
    if(EXISTS "${yml_path}")
        file(STRINGS "${yml_path}" _lines)
        set(_in_deps FALSE)
        foreach(_line IN LISTS _lines)
            if(_line MATCHES "^dependencies:[ \t]*$")
                set(_in_deps TRUE)
            elseif(_in_deps)
                if(_line MATCHES "^[a-zA-Z0-9_-]+:")
                    set(_in_deps FALSE)
                elseif(_line MATCHES "^  ([a-zA-Z0-9_.-]+/)?([a-zA-Z0-9_.-]+):[ \t]*")
                    set(_raw_name "${CMAKE_MATCH_2}")
                    if(NOT _raw_name STREQUAL "idf" AND NOT _raw_name STREQUAL "version" AND NOT _raw_name STREQUAL "rules" AND NOT _raw_name STREQUAL "public" AND NOT _raw_name STREQUAL "override_path" AND NOT _raw_name STREQUAL "path")
                        list(APPEND _deps "${_raw_name}")
                    endif()
                endif()
            endif()
        endforeach()
    endif()
    list(REMOVE_DUPLICATES _deps)
    set(${out_var} "${_deps}" PARENT_SCOPE)
endfunction()

# Map ESP-IDF component dependency names to bk_esp_compat or sibling managed components
function(_bk_esp_map_requirements comp_dir raw_reqs out_var)
    _bk_esp_parse_yml_deps("${comp_dir}/idf_component.yml" _yml_deps)
    set(_all_reqs ${raw_reqs} ${_yml_deps})
    get_filename_component(_parent_dir "${comp_dir}" DIRECTORY)

    set(_mapped bk_esp_compat)
    foreach(_req IN LISTS _all_reqs)
        if(_req MATCHES "^(esp_timer|esp_event|nvs_flash|esp_common|log|heap|freertos|driver|esp_driver_gpio|esp_driver_i2c|esp_driver_uart|esp_driver_cam|esp_driver_ledc|esp_driver_spi|esp_driver_parlio|esp_adc|esp_pm|soc|esp_hw_support|esp_system|esp_netif|vfs|lwip|mdns|i2c_bus|led_indicator|cmake_utilities)$")
            list(APPEND _mapped bk_esp_compat)
        elseif(CMAKE_BUILD_EARLY_EXPANSION OR COMMAND armino_component_register)
            if(IS_DIRECTORY "${_parent_dir}/espressif__${_req}")
                list(APPEND _mapped "espressif__${_req}")
            elseif(IS_DIRECTORY "${_parent_dir}/${_req}")
                list(APPEND _mapped "${_req}")
            else()
                # Check any <ns>__<name> sibling directory in ap/components/
                file(GLOB _ns_matches "${_parent_dir}/*__${_req}")
                if(_ns_matches)
                    list(GET _ns_matches 0 _first_match)
                    get_filename_component(_match_name "${_first_match}" NAME)
                    list(APPEND _mapped "${_match_name}")
                endif()
            endif()
        else()
            if(TARGET "espressif__${_req}")
                list(APPEND _mapped "espressif__${_req}")
            elseif(TARGET "${_req}")
                list(APPEND _mapped "${_req}")
            endif()
        endif()
    endforeach()
    list(REMOVE_DUPLICATES _mapped)
    set(${out_var} "${_mapped}" PARENT_SCOPE)
endfunction()

# Extract default integer/bool values from a component's Kconfig for Host builds.
# Symbols explicitly defined in include_esp_idf_host/sdkconfig.h take precedence.
function(_bk_esp_parse_kconfig_defaults kconfig_path out_defs_var)
    set(_defs)
    set(_host_sdkconfig_text "")
    if(EXISTS "${_BK_ESP_COMPAT_ROOT_DIR}/include_esp_idf_host/sdkconfig.h")
        file(READ "${_BK_ESP_COMPAT_ROOT_DIR}/include_esp_idf_host/sdkconfig.h" _host_sdkconfig_text)
    endif()
    if(EXISTS "${kconfig_path}")
        file(STRINGS "${kconfig_path}" _lines)
        set(_cur_sym "")
        set(_cur_type "")
        foreach(_line IN LISTS _lines)
            if(_line MATCHES "^[ \t]*config[ \t]+([A-Z0-9_]+)")
                set(_cur_sym "${CMAKE_MATCH_1}")
                set(_cur_type "")
            elseif(_cur_sym AND _line MATCHES "^[ \t]*(int|hex|bool)([ \t]|$)")
                set(_cur_type "${CMAKE_MATCH_1}")
            elseif(_cur_sym AND _line MATCHES "^[ \t]*default[ \t]+([^ \t#]+)")
                set(_val "${CMAKE_MATCH_1}")
                string(FIND "${_host_sdkconfig_text}" "CONFIG_${_cur_sym}" _overridden_pos)
                if(_overridden_pos EQUAL -1)
                    if(_cur_type STREQUAL "int" AND _val MATCHES "^-?[0-9]+$")
                        list(APPEND _defs "CONFIG_${_cur_sym}=${_val}")
                    elseif(_cur_type STREQUAL "hex" AND _val MATCHES "^0x[0-9a-fA-F]+$")
                        list(APPEND _defs "CONFIG_${_cur_sym}=${_val}")
                    elseif(_cur_type STREQUAL "bool" AND _val STREQUAL "y")
                        list(APPEND _defs "CONFIG_${_cur_sym}=1")
                    endif()
                endif()
                set(_cur_sym "")
                set(_cur_type "")
            endif()
        endforeach()
    endif()
    set(${out_defs_var} "${_defs}" PARENT_SCOPE)
endfunction()

if(NOT COMMAND idf_component_register)
    if(CMAKE_BUILD_EARLY_EXPANSION)
        # Armino SMP Phase 1 (script mode): MUST be a macro so armino_component_register's
        # internal return() exits the component's CMakeLists.txt before target_* / cu_pkg_* calls.
        macro(idf_component_register)
            cmake_parse_arguments(
                IDF_COMP
                "WHOLE_ARCHIVE"
                ""
                "SRCS;SRC_DIRS;EXCLUDE_SRCS;INCLUDE_DIRS;PRIV_INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES;LDFRAGMENTS;EMBED_FILES;EMBED_TXTFILES"
                ${ARGN}
            )
            set(_bk_esp_early_dir "${COMPONENT_DIR}")
            if(NOT _bk_esp_early_dir)
                set(_bk_esp_early_dir "${CMAKE_CURRENT_LIST_DIR}")
            endif()
            _bk_esp_map_requirements("${_bk_esp_early_dir}" "${IDF_COMP_REQUIRES};${IDF_COMP_PRIV_REQUIRES}" _bk_esp_mapped_reqs)
            armino_component_register(REQUIRES ${_bk_esp_mapped_reqs})
        endmacro()
    else()
        function(idf_component_register)
            cmake_parse_arguments(
                IDF_COMP
                "WHOLE_ARCHIVE"
                ""
                "SRCS;SRC_DIRS;INCLUDE_DIRS;PRIV_INCLUDE_DIRS;REQUIRES;PRIV_REQUIRES;EXCLUDE_SRCS;LDFRAGMENTS;EMBED_FILES;EMBED_TXTFILES"
                ${ARGN}
            )

            set(_resolved_srcs ${IDF_COMP_SRCS})
            foreach(_sdir IN LISTS IDF_COMP_SRC_DIRS)
                file(GLOB _dir_c_srcs RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/${_sdir}/*.c"
                    "${CMAKE_CURRENT_SOURCE_DIR}/${_sdir}/*.cpp"
                )
                list(APPEND _resolved_srcs ${_dir_c_srcs})
            endforeach()
            if(IDF_COMP_EXCLUDE_SRCS AND _resolved_srcs)
                list(REMOVE_ITEM _resolved_srcs ${IDF_COMP_EXCLUDE_SRCS})
            endif()

            _bk_esp_map_requirements("${CMAKE_CURRENT_SOURCE_DIR}" "${IDF_COMP_REQUIRES};${IDF_COMP_PRIV_REQUIRES}" _mapped_reqs)

            get_filename_component(_comp_dir_name "${CMAKE_CURRENT_SOURCE_DIR}" NAME)
            set(_short_name "${_comp_dir_name}")
            string(FIND "${_short_name}" "__" _ns_pos)
            if(_ns_pos GREATER -1)
                math(EXPR _ns_pos "${_ns_pos} + 2")
                string(SUBSTRING "${_short_name}" ${_ns_pos} -1 _short_name)
            endif()

            if(COMMAND armino_component_register)
                # Note: ESP-IDF LDFRAGMENTS (linker.lf) are intentionally omitted on Armino SMP
                # because Armino does not use ESP-IDF ldgen section placement schemes.
                armino_component_register(
                    SRCS ${_resolved_srcs}
                    INCLUDE_DIRS ${IDF_COMP_INCLUDE_DIRS}
                    PRIV_INCLUDE_DIRS ${IDF_COMP_PRIV_INCLUDE_DIRS}
                    REQUIRES ${_mapped_reqs}
                    EMBED_FILES ${IDF_COMP_EMBED_FILES}
                    EMBED_TXTFILES ${IDF_COMP_EMBED_TXTFILES}
                )
                if(DEFINED COMPONENT_LIB AND TARGET "${COMPONENT_LIB}")
                    get_target_property(_armino_tgt_type "${COMPONENT_LIB}" TYPE)
                    if(_armino_tgt_type STREQUAL "INTERFACE_LIBRARY")
                        target_include_directories("${COMPONENT_LIB}" BEFORE INTERFACE
                            "${_BK_ESP_COMPAT_ROOT_DIR}/include_esp_idf"
                        )
                    else()
                        # Prepend isolated ESP-IDF headers (driver/gpio.h, driver/rtc_io.h) ONLY
                        # for this ESP component so Armino native components remain unaffected.
                        target_include_directories("${COMPONENT_LIB}" BEFORE PRIVATE
                            "${_BK_ESP_COMPAT_ROOT_DIR}/include_esp_idf"
                        )
                        target_compile_options("${COMPONENT_LIB}" PRIVATE
                            -Wno-error
                            -Wno-unused-parameter
                            -Wno-sign-compare
                            -Wno-missing-field-initializers
                            -Wno-int-to-pointer-cast
                            -Wno-pointer-to-int-cast
                        )
                    endif()
                endif()
                set(COMPONENT_LIB "${COMPONENT_LIB}" PARENT_SCOPE)
            else()
                if(_resolved_srcs)
                    add_library(${_comp_dir_name} STATIC ${_resolved_srcs})
                    foreach(_inc IN LISTS IDF_COMP_INCLUDE_DIRS)
                        if(IS_ABSOLUTE "${_inc}")
                            target_include_directories(${_comp_dir_name} PUBLIC "${_inc}")
                        else()
                            target_include_directories(${_comp_dir_name} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/${_inc}")
                        endif()
                    endforeach()
                    foreach(_pinc IN LISTS IDF_COMP_PRIV_INCLUDE_DIRS)
                        if(IS_ABSOLUTE "${_pinc}")
                            target_include_directories(${_comp_dir_name} PRIVATE "${_pinc}")
                        else()
                            target_include_directories(${_comp_dir_name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/${_pinc}")
                        endif()
                    endforeach()
                    # Inject isolated ESP-IDF overlay headers + Host default sdkconfig.h
                    target_include_directories(${_comp_dir_name} BEFORE PUBLIC
                        "${_BK_ESP_COMPAT_ROOT_DIR}/include_esp_idf"
                        "${_BK_ESP_COMPAT_ROOT_DIR}/include_esp_idf_host"
                    )
                    target_link_libraries(${_comp_dir_name} PUBLIC ${_mapped_reqs})

                    # Apply default Kconfig values as PUBLIC so consumer headers see identical struct layouts
                    _bk_esp_parse_kconfig_defaults("${CMAKE_CURRENT_SOURCE_DIR}/Kconfig" _kc_defs)
                    if(_kc_defs)
                        target_compile_definitions(${_comp_dir_name} PUBLIC ${_kc_defs})
                    endif()

                    # Third-party upstream ESP components are not required to be -Werror clean on host compilers
                    target_compile_options(${_comp_dir_name} PRIVATE
                        -Wno-error
                        -Wno-unused-parameter
                        -Wno-sign-compare
                        -Wno-missing-field-initializers
                        -Wno-int-to-pointer-cast
                        -Wno-pointer-to-int-cast
                    )
                else()
                    add_library(${_comp_dir_name} INTERFACE)
                    foreach(_inc IN LISTS IDF_COMP_INCLUDE_DIRS)
                        if(IS_ABSOLUTE "${_inc}")
                            target_include_directories(${_comp_dir_name} INTERFACE "${_inc}")
                        else()
                            target_include_directories(${_comp_dir_name} INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/${_inc}")
                        endif()
                    endforeach()
                    target_include_directories(${_comp_dir_name} BEFORE INTERFACE
                        "${_BK_ESP_COMPAT_ROOT_DIR}/include_esp_idf"
                        "${_BK_ESP_COMPAT_ROOT_DIR}/include_esp_idf_host"
                    )
                    target_link_libraries(${_comp_dir_name} INTERFACE ${_mapped_reqs})
                endif()

                # Register short-name alias (e.g. esp_io_expander -> espressif__esp_io_expander)
                if(NOT _short_name STREQUAL _comp_dir_name AND NOT TARGET "${_short_name}")
                    add_library(${_short_name} ALIAS ${_comp_dir_name})
                endif()

                set(COMPONENT_LIB "${_comp_dir_name}" PARENT_SCOPE)
            endif()
        endfunction()
    endif()
endif()

# Auto-discover and add managed_components/<ns>__<name> directories in dependency order (Host CMake)
function(bk_esp_add_managed_components managed_root)
    if(NOT IS_DIRECTORY "${managed_root}")
        return()
    endif()

    file(GLOB _children RELATIVE "${managed_root}" "${managed_root}/*")
    set(_pending)
    foreach(_c IN LISTS _children)
        if(IS_DIRECTORY "${managed_root}/${_c}" AND EXISTS "${managed_root}/${_c}/CMakeLists.txt")
            list(APPEND _pending "${_c}")
        endif()
    endforeach()

    # Multi-pass topological registration based on idf_component.yml dependencies
    set(_max_passes 12)
    set(_pass 0)
    while(_pending AND _pass LESS _max_passes)
        math(EXPR _pass "${_pass} + 1")
        set(_next_pending)
        set(_progress FALSE)
        foreach(_c IN LISTS _pending)
            _bk_esp_parse_yml_deps("${managed_root}/${_c}/idf_component.yml" _c_deps)
            set(_ready TRUE)
            foreach(_dep IN LISTS _c_deps)
                foreach(_p IN LISTS _pending)
                    if(_p STREQUAL _dep OR _p MATCHES "__${_dep}$")
                        set(_ready FALSE)
                    endif()
                endforeach()
            endforeach()
            if(_ready)
                add_subdirectory("${managed_root}/${_c}" "${CMAKE_CURRENT_BINARY_DIR}/managed_components/${_c}")
                if(TARGET "${_c}")
                    get_target_property(_mc_type "${_c}" TYPE)
                    if(NOT _mc_type STREQUAL "INTERFACE_LIBRARY")
                        # Override any post-register -Werror added by upstream component CMakeLists.txt
                        # (e.g. espressif/esp-modbus on 64-bit host compilers).
                        target_compile_options("${_c}" PRIVATE
                            -Wno-error
                            -Wno-incompatible-pointer-types
                        )
                    endif()
                endif()
                set(_progress TRUE)
            else()
                list(APPEND _next_pending "${_c}")
            endif()
        endforeach()
        if(NOT _progress)
            foreach(_c IN LISTS _next_pending)
                add_subdirectory("${managed_root}/${_c}" "${CMAKE_CURRENT_BINARY_DIR}/managed_components/${_c}")
            endforeach()
            break()
        endif()
        set(_pending ${_next_pending})
    endwhile()
endfunction()
