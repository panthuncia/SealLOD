# Counts how often the CLod runtime includes BasicRenderer. Run as: cmake -DCLOD_BR_ROOT=<BasicRenderer/BasicRenderer> -P <this file>
#
# The CLod runtime is every C++ source and header (but the VSM's own, below) under
#
#   src/VirtualGeometry/
#   src/VirtualShadows/
#   include/BasicRenderer/Extensions/VirtualGeometry/
#   src/Transparency/GraphIntegration/CLodAlphaVariant.*
#
# Each #include line of those files is resolved the way the compiler finds it (beside the including file, then include/, src/,
# generated/, the root and shaders/). A line counts when it lands on a BasicRenderer file outside CLod's own code: the runtime
# directories above and include/ThirdParty/ (vendored code). Headers outside BasicRenderer's tree (CLod's
# module in Plugins/ClusterLOD, the transparency contract in Plugins/Transparency, the standard library, OpenRenderGraph, ORGModuleServices, BasicRHI, BasicTelemetry, third-party
# packages) do not count.
#
# The ceiling is 0 since stage B7 (2026-12-06): the CLod runtime includes nothing of BasicRenderer's directly. It prints the
# count and the BasicRenderer headers included most, and fails when the count rises above CLOD_RUNTIME_BR_INCLUDE_CEILING.
# Transitive includes (and BasicRenderer's precompiled header) are not counted: the standalone build of stage B8 checks those.
cmake_minimum_required(VERSION 3.16)
if(NOT CLOD_BR_ROOT)
    message(FATAL_ERROR "CLOD_BR_ROOT is not set")
endif()
if(NOT DEFINED CLOD_RUNTIME_BR_INCLUDE_CEILING)
    set(CLOD_RUNTIME_BR_INCLUDE_CEILING 0)
endif()
get_filename_component(_root "${CLOD_BR_ROOT}" ABSOLUTE)

set(_runtimeDirs
    "src/VirtualGeometry"
    "src/VirtualShadows"
    "include/BasicRenderer/Extensions/VirtualGeometry"
)
set(_ownedPrefixes
    "src/VirtualGeometry/"
    "src/VirtualShadows/"
    "include/BasicRenderer/Extensions/VirtualGeometry/"
    "src/Transparency/GraphIntegration/CLodAlphaVariant."
    "include/ThirdParty/"
)
set(_searchDirs "${_root}/include" "${_root}/src" "${_root}/generated" "${_root}" "${_root}/shaders")

set(_globs)
foreach(_dir IN LISTS _runtimeDirs)
    foreach(_ext h hpp cpp inl)
        list(APPEND _globs "${_root}/${_dir}/*.${_ext}")
    endforeach()
endforeach()
file(GLOB_RECURSE _files ${_globs})
file(GLOB _alphaVariant "${_root}/src/Transparency/GraphIntegration/CLodAlphaVariant.*")
list(APPEND _files ${_alphaVariant})
list(REMOVE_DUPLICATES _files)
# The virtual shadow map's own code (page management and its extension) is leaving CLod for Plugins/VirtualShadows, whose
# VsmModuleBoundaryAudit holds it; it is not CLod's, so its includes do not count here.
list(FILTER _files EXCLUDE REGEX "/src/VirtualShadows/(PageManagement/|GraphIntegration/VsmExtension\.)")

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

set(_count 0)
set(_hits "")
foreach(_file IN LISTS _files)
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
            continue() # outside BasicRenderer's tree
        endif()
        _clod_relative(_rel "${_resolved}")
        if(_rel STREQUAL "")
            continue() # a sibling repository, not BasicRenderer
        endif()
        set(_owned FALSE)
        foreach(_prefix IN LISTS _ownedPrefixes)
            string(FIND "${_rel}" "${_prefix}" _at)
            if(_at EQUAL 0)
                set(_owned TRUE)
                break()
            endif()
        endforeach()
        if(NOT _owned)
            math(EXPR _count "${_count} + 1")
            list(APPEND _hits "${_rel}")
        endif()
    endforeach()
endforeach()

# The most included BasicRenderer headers, as zero-padded "count path" rows so a plain sort orders them.
set(_rows "")
set(_unique ${_hits})
if(_unique)
    list(REMOVE_DUPLICATES _unique)
endif()
foreach(_header IN LISTS _unique)
    set(_n 0)
    foreach(_hit IN LISTS _hits)
        if(_hit STREQUAL _header)
            math(EXPR _n "${_n} + 1")
        endif()
    endforeach()
    string(LENGTH "${_n}" _digits)
    set(_padded "${_n}")
    while(_digits LESS 5)
        set(_padded "0${_padded}")
        math(EXPR _digits "${_digits} + 1")
    endwhile()
    list(APPEND _rows "${_padded} ${_header}")
endforeach()
list(SORT _rows)
list(REVERSE _rows)
list(LENGTH _files _fileCount)
list(LENGTH _unique _headerCount)
set(_report "CLod runtime boundary: ${_fileCount} files, ${_count} BasicRenderer include lines (ceiling ${CLOD_RUNTIME_BR_INCLUDE_CEILING}) of ${_headerCount} headers. Most included:\n")
set(_shown 0)
foreach(_row IN LISTS _rows)
    if(_shown EQUAL 25)
        break()
    endif()
    string(REGEX REPLACE "^0+([0-9])" "\\1" _row "${_row}")
    string(APPEND _report "  ${_row}\n")
    math(EXPR _shown "${_shown} + 1")
endforeach()

if(_count GREATER CLOD_RUNTIME_BR_INCLUDE_CEILING)
    message(FATAL_ERROR "${_report}The CLod runtime includes BasicRenderer more than the ceiling allows: remove the new include, or move what it needs into CLod's code.")
endif()
message(STATUS "${_report}")
