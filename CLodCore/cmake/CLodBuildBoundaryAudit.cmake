# Fails if CLodCacheFormat or CLodBuildCore reaches into BasicRenderer. Run as:
#   cmake -DCLOD_BR_ROOT=<BasicRenderer/BasicRenderer> -DCLOD_SOURCES=<a|b|...> -P <this file>
#
# Every source of the two libraries, and every header they include from BasicRenderer's tree (followed transitively, resolved
# the way the compiler does: beside the including file, then include/, src/, the root and shaders/), must be CLod's own code:
#
#   include/CLod/                                   CLod's public headers
#   shaders/Include/clod/                           CLod's shader headers (clodPageFormat.h is shared with C++)
#   src/Assets/GeometryProcessing/ClusterLOD/       the generator
#   src/Assets/GeometryProcessing/Voxels/           the voxelizer
#   src/Assets/Cache/ClusterLOD/                    the cache format, page decoder and cache store
#   include/ThirdParty/                             vendored code (meshoptimizer's clusterlod.h), not BasicRenderer's
#
# plus the CLod files that still sit at BasicRenderer paths until the extraction (C7) moves them (_clodAtBrPaths below). Headers
# outside the tree (the standard library, DirectXMath, meshoptimizer, oneTBB, spdlog, Tracy, BasicTelemetry, ...) are not
# checked. Any other BasicRenderer file is a violation unless it is in _allowedBrFiles, which is empty: CLod needs nothing of
# BasicRenderer's. What it used to take now comes from the host (CLod/CLodBuildHost.h: the task runner and the skeleton
# reference check) or is CLod's own type that BasicRenderer aliases (CLod/CLodVertexFormat.h, CLod/CLodSourceTypes.h).
cmake_minimum_required(VERSION 3.16)
if(NOT CLOD_BR_ROOT)
    message(FATAL_ERROR "CLOD_BR_ROOT is not set")
endif()
if(NOT CLOD_SOURCES)
    message(FATAL_ERROR "CLOD_SOURCES is not set")
endif()
get_filename_component(_root "${CLOD_BR_ROOT}" ABSOLUTE)

set(_ownedPrefixes
    "include/CLod/"
    "shaders/Include/clod/"
    "src/Assets/GeometryProcessing/ClusterLOD/"
    "src/Assets/GeometryProcessing/Voxels/"
    "src/Assets/Cache/ClusterLOD/"
    "include/ThirdParty/"
)
# CLod's own code at BasicRenderer paths, moved with CLod at C7. They are checked like the rest.
set(_clodAtBrPaths
    "include/BasicRenderer/Assets/CachePack.h"
    "include/BasicRenderer/Assets/CachePaths.h"
    "include/BasicRenderer/Assets/CLodCacheIdentity.h"
    "include/BasicRenderer/Assets/ClusterLODNormalSpread.h"
    "include/BasicRenderer/Assets/ClusterLODShaderTypes.h"
    "include/BasicRenderer/Assets/ClusterLODTextureColor.h"
    "include/BasicRenderer/Assets/ClusterLODTextureDecode.h"
    "include/BasicRenderer/Assets/ClusterLODUvRemap.h"
    "include/BasicRenderer/Assets/SGGX.h"
    "include/BasicRenderer/Assets/VoxelSurfaceTrace.h"
    "include/BasicRenderer/Assets/Import/CLodOpacityMicromapCache.h"
    "src/Assets/Cache/CachePack.cpp"
    "src/Assets/Cache/CachePathUtilities.cpp"
)
set(_allowedBrFiles "")

set(_searchDirs "${_root}/include" "${_root}/src" "${_root}" "${_root}/shaders")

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

function(_clod_is_clod out rel)
    set(_result FALSE)
    foreach(_prefix IN LISTS _ownedPrefixes)
        string(FIND "${rel}" "${_prefix}" _at)
        if(_at EQUAL 0)
            set(_result TRUE)
        endif()
    endforeach()
    if(rel IN_LIST _clodAtBrPaths OR rel IN_LIST _allowedBrFiles)
        set(_result TRUE)
    endif()
    set(${out} ${_result} PARENT_SCOPE)
endfunction()

set(_violations "")
set(_queue "")
set(_seen "")
string(REPLACE "|" ";" _sources "${CLOD_SOURCES}")
foreach(_source IN LISTS _sources)
    get_filename_component(_abs "${_source}" ABSOLUTE)
    _clod_relative(_rel "${_abs}")
    if(_rel STREQUAL "")
        continue()
    endif()
    _clod_is_clod(_ok "${_rel}")
    if(NOT _ok)
        string(APPEND _violations "  ${_rel}: compiled into a CLod library but is not CLod's code\n")
        continue()
    endif()
    if(NOT _abs IN_LIST _seen)
        list(APPEND _seen "${_abs}")
        list(APPEND _queue "${_abs}")
    endif()
endforeach()

while(_queue)
    list(POP_FRONT _queue _file)
    _clod_relative(_fileRel "${_file}")
    get_filename_component(_dir "${_file}" DIRECTORY)
    file(STRINGS "${_file}" _includes REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]")
    foreach(_line IN LISTS _includes)
        string(REGEX REPLACE "//.*$" "" _line "${_line}")
        if(NOT _line MATCHES "#[ \t]*include[ \t]*[<\"]([^>\"]+)[>\"]")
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
            continue() # a sibling repository (BasicTelemetry, ...), not BasicRenderer
        endif()
        _clod_is_clod(_ok "${_rel}")
        if(NOT _ok)
            string(APPEND _violations "  ${_fileRel}: includes BasicRenderer's ${_rel} (${_name})\n")
            continue()
        endif()
        if(NOT _resolved IN_LIST _seen)
            list(APPEND _seen "${_resolved}")
            list(APPEND _queue "${_resolved}")
        endif()
    endforeach()
endwhile()

list(LENGTH _seen _count)
if(_violations)
    message(FATAL_ERROR "CLodCacheFormat/CLodBuildCore reach into BasicRenderer:\n${_violations}")
endif()
message(STATUS "CLod build boundary: ${_count} files checked, no BasicRenderer includes")
