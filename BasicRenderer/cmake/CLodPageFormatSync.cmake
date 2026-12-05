# Fails if the shaders' copy of CLod's page format differs from the module's. Run as:
#   cmake -DCLOD_MODULE_HEADER=<Plugins/ClusterLOD/include/CLod/clodPageFormat.h> -DCLOD_SHADER_HEADER=<shaders/Include/clod/clodPageFormat.h> -P <this file>
# Only the #define lines are compared (whitespace and trailing comments ignored): the comments say different things on purpose.
cmake_minimum_required(VERSION 3.16)
foreach(_var CLOD_MODULE_HEADER CLOD_SHADER_HEADER)
    if(NOT ${_var} OR NOT EXISTS "${${_var}}")
        message(FATAL_ERROR "${_var} is not set or does not exist: '${${_var}}'")
    endif()
endforeach()

function(_clod_defines out file)
    file(STRINGS "${file}" _lines REGEX "^[ \t]*#[ \t]*define[ \t]")
    set(_result "")
    foreach(_line IN LISTS _lines)
        string(REGEX REPLACE "//.*$" "" _line "${_line}")
        string(REGEX REPLACE "[ \t]+" " " _line "${_line}")
        string(STRIP "${_line}" _line)
        list(APPEND _result "${_line}")
    endforeach()
    set(${out} "${_result}" PARENT_SCOPE)
endfunction()

_clod_defines(_module "${CLOD_MODULE_HEADER}")
_clod_defines(_shader "${CLOD_SHADER_HEADER}")
if(NOT _module STREQUAL _shader)
    string(REPLACE ";" "\n  " _m "${_module}")
    string(REPLACE ";" "\n  " _s "${_shader}")
    message(FATAL_ERROR "CLod's page format differs between the module and the shaders' copy; change both together.\n"
        "Module (${CLOD_MODULE_HEADER}):\n  ${_m}\nShaders (${CLOD_SHADER_HEADER}):\n  ${_s}")
endif()
list(LENGTH _module _count)
message(STATUS "CLod page format: the shaders' copy matches the module's (${_count} defines)")
