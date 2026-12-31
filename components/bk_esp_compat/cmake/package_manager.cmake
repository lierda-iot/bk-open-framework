# SPDX-License-Identifier: Apache-2.0
# Built-in compatibility implementation of espressif/cmake_utilities package_manager.cmake.
# Allows unmodified components.espressif.com components calling:
#   include(package_manager)
#   cu_pkg_define_version(${CMAKE_CURRENT_LIST_DIR})
# to resolve version macros from idf_component.yml seamlessly.

function(cu_pkg_get_version pkg_path ver_major ver_minor ver_patch)
    set(yml_file "${pkg_path}/idf_component.yml")
    set(_maj 0)
    set(_min 0)
    set(_pat 0)
    if(EXISTS "${yml_file}")
        file(READ "${yml_file}" _yml_content)
        if(_yml_content MATCHES "(^|\n)[ \t]*version:[ \t]*\"?([0-9]+)\\.([0-9]+)\\.([0-9]+)\"?")
            set(_maj "${CMAKE_MATCH_2}")
            set(_min "${CMAKE_MATCH_3}")
            set(_pat "${CMAKE_MATCH_4}")
        endif()
    endif()
    set(${ver_major} "${_maj}" PARENT_SCOPE)
    set(${ver_minor} "${_min}" PARENT_SCOPE)
    set(${ver_patch} "${_pat}" PARENT_SCOPE)
endfunction()

macro(cu_pkg_define_version pkg_path)
    cu_pkg_get_version("${pkg_path}" _cu_ver_major _cu_ver_minor _cu_ver_patch)
    get_filename_component(_cu_pkg_name "${pkg_path}" NAME)
    string(FIND "${_cu_pkg_name}" "__" _cu_ns_pos)
    if(_cu_ns_pos GREATER -1)
        math(EXPR _cu_ns_pos "${_cu_ns_pos} + 2")
        string(SUBSTRING "${_cu_pkg_name}" ${_cu_ns_pos} -1 _cu_pkg_name)
    endif()
    string(TOUPPER "${_cu_pkg_name}" _cu_pkg_name)
    string(REPLACE "-" "_" _cu_pkg_name "${_cu_pkg_name}")
    message(STATUS "[bk_esp_compat] ${_cu_pkg_name}: ${_cu_ver_major}.${_cu_ver_minor}.${_cu_ver_patch}")
    if(DEFINED COMPONENT_LIB AND TARGET "${COMPONENT_LIB}")
        get_target_property(_cu_tgt_type "${COMPONENT_LIB}" TYPE)
        if(_cu_tgt_type STREQUAL "INTERFACE_LIBRARY")
            target_compile_definitions("${COMPONENT_LIB}" INTERFACE
                "${_cu_pkg_name}_VER_MAJOR=${_cu_ver_major}"
                "${_cu_pkg_name}_VER_MINOR=${_cu_ver_minor}"
                "${_cu_pkg_name}_VER_PATCH=${_cu_ver_patch}"
            )
        else()
            target_compile_definitions("${COMPONENT_LIB}" PUBLIC
                "${_cu_pkg_name}_VER_MAJOR=${_cu_ver_major}"
                "${_cu_pkg_name}_VER_MINOR=${_cu_ver_minor}"
                "${_cu_pkg_name}_VER_PATCH=${_cu_ver_patch}"
            )
        endif()
    endif()
endmacro()
