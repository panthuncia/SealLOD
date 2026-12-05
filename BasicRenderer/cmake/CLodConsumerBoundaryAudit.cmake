# Checks that BasicRenderer reaches CLod only through CLod's public headers. Run as:
#   cmake -DCLOD_BR_ROOT=<BasicRenderer/BasicRenderer> -P <this file>
#
# CLod's implementation is every file under
#
#   src/VirtualGeometry/
#   src/VirtualShadows/
#   src/Transparency/GraphIntegration/CLodAlphaVariant.*
#
# and its public headers are include/BasicRenderer/Extensions/VirtualGeometry/ (CLodModule.h, CLodRayTracing.h, CLodHost.h, ...).
# Each #include line of BasicRenderer's other C++ files is resolved the way the compiler finds it (beside the including file, then
# include/, src/, generated/, the root and shaders/), and a line that lands in CLod's implementation is an internal include:
#
# - Files under src/ and include/ outside CLod and src/Integrations/CLod/ may have none. This fails on the first.
# - src/Integrations/CLod/ holds BasicRenderer's adapters to CLod's contracts (mesh registry, frame source, scene inputs, bindings).
#   They still use some internals; their count is a ratchet that fails only above CLOD_INTEGRATION_INTERNAL_INCLUDE_CEILING. When
#   a change lowers it, lower the ceiling to match.
# - tests/ is not checked: CLod's own tests move with it.
cmake_minimum_required(VERSION 3.16)
if(NOT CLOD_BR_ROOT)
    message(FATAL_ERROR "CLOD_BR_ROOT is not set")
endif()
if(NOT DEFINED CLOD_INTEGRATION_INTERNAL_INCLUDE_CEILING)
    set(CLOD_INTEGRATION_INTERNAL_INCLUDE_CEILING 6)
endif()
get_filename_component(_root "${CLOD_BR_ROOT}" ABSOLUTE)

set(_internalPrefixes
    "src/VirtualGeometry/"
    "src/VirtualShadows/"
    "src/Transparency/GraphIntegration/CLodAlphaVariant."
)
set(_integrationPrefix "src/Integrations/CLod/")
set(_searchDirs "${_root}/include" "${_root}/src" "${_root}/generated" "${_root}" "${_root}/shaders")

set(_globs)
foreach(_dir src include)
    foreach(_ext h hpp cpp inl)
        list(APPEND _globs "${_root}/${_dir}/*.${_ext}")
    endforeach()
endforeach()
file(GLOB_RECURSE _files ${_globs})

# Sets <out> to the path relative to the BasicRenderer root, or to "" when the file is outside it.
function(_clod_relative out file)
    file(RELATIVE_PATH _rel "${_root}" "${file}")
    string(REPLACE "\\" "/" _rel "${_rel}")
    if(_rel MATCHES "^\\.\\./" OR IS_ABSOLUTE "${_rel}")
        set(${out} "" PARENT_SCOPE)
    else()
        set(${out} "${_rel}" PARENT_SCOPE)
    endif()
endfunction()

# Sets <out> to TRUE when the relative path is in CLod's implementation.
function(_clod_is_internal out rel)
    set(${out} FALSE PARENT_SCOPE)
    foreach(_prefix IN LISTS _internalPrefixes)
        string(FIND "${rel}" "${_prefix}" _at)
        if(_at EQUAL 0)
            set(${out} TRUE PARENT_SCOPE)
            return()
        endif()
    endforeach()
endfunction()

set(_violations "")
set(_integrationCount 0)
set(_integrationHits "")
foreach(_file IN LISTS _files)
    _clod_relative(_fileRel "${_file}")
    _clod_is_internal(_fileInternal "${_fileRel}")
    if(_fileInternal)
        continue()
    endif()
    string(FIND "${_fileRel}" "${_integrationPrefix}" _integrationAt)
    get_filename_component(_dir "${_file}" DIRECTORY)
    file(STRINGS "${_file}" _includes REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]")
    foreach(_line IN LISTS _includes)
        if(NOT _line MATCHES "^[ \t]*#[ \t]*include[ \t]*[<\"]([^>\"]+)[>\"]")
            continue()
        endif()
        set(_name "${CMAKE_MATCH_1}")
        set(_resolved "")
        foreach(_base "${_dir}" ${_searchDirs})
            if(EXISTS "${_base}/${_name}" AND NOT IS_DIRECTORY "${_base}/${_name}")
                get_filename_component(_resolved "${_base}/${_name}" ABSOLUTE)
                break()
            endif()
        endforeach()
        if(_resolved STREQUAL "")
            continue()
        endif()
        _clod_relative(_rel "${_resolved}")
        _clod_is_internal(_internal "${_rel}")
        if(NOT _internal)
            continue()
        endif()
        if(_integrationAt EQUAL 0)
            math(EXPR _integrationCount "${_integrationCount} + 1")
            list(APPEND _integrationHits "${_fileRel} -> ${_rel}")
        else()
            list(APPEND _violations "${_fileRel} -> ${_rel}")
        endif()
    endforeach()
endforeach()

set(_report "CLod consumer boundary: ${_integrationCount} internal include lines in ${_integrationPrefix} (ceiling ${CLOD_INTEGRATION_INTERNAL_INCLUDE_CEILING}):\n")
foreach(_hit IN LISTS _integrationHits)
    string(APPEND _report "  ${_hit}\n")
endforeach()

if(_violations)
    string(REPLACE ";" "\n  " _list "${_violations}")
    message(FATAL_ERROR "${_report}BasicRenderer includes CLod's implementation outside ${_integrationPrefix}; use the public headers in "
        "include/BasicRenderer/Extensions/VirtualGeometry/ (add what is missing there):\n  ${_list}")
endif()
if(_integrationCount GREATER CLOD_INTEGRATION_INTERNAL_INCLUDE_CEILING)
    message(FATAL_ERROR "${_report}The CLod integration includes CLod's implementation more than the ceiling allows: use the public "
        "headers, or add what is missing to them.")
endif()
message(STATUS "${_report}")
