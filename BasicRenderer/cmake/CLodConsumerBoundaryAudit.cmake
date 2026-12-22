# Checks that BasicRenderer reaches CLod only through CLod's public headers. Run as:
#   cmake -DCLOD_BR_ROOT=<BasicRenderer/BasicRenderer> -P <this file>
#
# CLod's implementation is every file under the module's src/Runtime/ (CLOD_MODULE_RUNTIME_DIR, default
# ../Plugins/ClusterLOD/src/Runtime: VirtualGeometry/, VirtualShadows/, Transparency/GraphIntegration/CLodAlphaVariant.*), and its
# public headers are ORGClusterLOD/Runtime/ (BasicRenderer forwards them from include/BasicRenderer/Extensions/VirtualGeometry/).
# Each #include line of BasicRenderer's C++ files is resolved the way the compiler finds it (beside the including file, then
# include/, src/, generated/, the root, shaders/ and the module's src/Runtime/), and a line that lands in CLod's implementation is
# an internal include:
#
# - Files under src/ and include/ outside CLod and src/Integrations/CLod/ may have none. This fails on the first.
# - src/Integrations/CLod/ holds BasicRenderer's adapters to CLod's contracts (mesh registry, frame source, scene inputs, bindings).
#   Their count fails above CLOD_INTEGRATION_INTERNAL_INCLUDE_CEILING (0: they use the public headers only).
# - tests/ is not checked: its white-box tests of CLod's passes include the runtime's private sources on purpose (the
#   BASICRENDERER_CLOD_RUNTIME_PRIVATE_DIR include in BasicRenderer/CMakeLists.txt). The compiler enforces the rest: src/Runtime is
#   a private include directory of CLodRuntime.
cmake_minimum_required(VERSION 3.16)
if(NOT CLOD_BR_ROOT)
    message(FATAL_ERROR "CLOD_BR_ROOT is not set")
endif()
if(NOT DEFINED CLOD_INTEGRATION_INTERNAL_INCLUDE_CEILING)
    set(CLOD_INTEGRATION_INTERNAL_INCLUDE_CEILING 0)
endif()
get_filename_component(_root "${CLOD_BR_ROOT}" ABSOLUTE)

if(NOT CLOD_MODULE_RUNTIME_DIR)
    set(CLOD_MODULE_RUNTIME_DIR "${_root}/../Plugins/ClusterLOD/src/Runtime")
endif()
get_filename_component(_runtimeDir "${CLOD_MODULE_RUNTIME_DIR}" ABSOLUTE)
set(_integrationPrefix "src/Integrations/CLod/")
set(_searchDirs "${_root}/include" "${_root}/src" "${_root}/generated" "${_root}" "${_root}/shaders" "${_runtimeDir}")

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

# Sets <out> to TRUE when the absolute path is in CLod's implementation.
function(_clod_is_internal out path)
    string(FIND "${path}/" "${_runtimeDir}/" _at)
    if(_at EQUAL 0)
        set(${out} TRUE PARENT_SCOPE)
    else()
        set(${out} FALSE PARENT_SCOPE)
    endif()
endfunction()

set(_violations "")
set(_integrationCount 0)
set(_integrationHits "")
foreach(_file IN LISTS _files)
    _clod_relative(_fileRel "${_file}")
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
        _clod_is_internal(_internal "${_resolved}")
        if(NOT _internal)
            continue()
        endif()
        file(RELATIVE_PATH _rel "${_runtimeDir}" "${_resolved}")
        set(_rel "CLod runtime: ${_rel}")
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
    message(FATAL_ERROR "${_report}BasicRenderer includes CLod's implementation outside ${_integrationPrefix}; use CLod's public headers "
        "(ORGClusterLOD/Runtime/; add what is missing there):\n  ${_list}")
endif()
if(_integrationCount GREATER CLOD_INTEGRATION_INTERNAL_INCLUDE_CEILING)
    message(FATAL_ERROR "${_report}The CLod integration includes CLod's implementation more than the ceiling allows: use the public "
        "headers, or add what is missing to them.")
endif()
message(STATUS "${_report}")
