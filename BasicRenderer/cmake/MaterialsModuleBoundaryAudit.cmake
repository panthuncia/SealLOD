# The material system's boundary, strict since stage 10 (docs/material/Materials_Module_Plan.md, MM11). Run as:
#   cmake -DMATERIALS_BR_ROOT=<BasicRenderer/BasicRenderer> -P <this file>
#
# Fails when a count is above its ceiling, and every ceiling is 0:
#
# (a) BasicRenderer include lines that reach the module's private parts. Every C++ and shader file under BasicRenderer's
#     src/, include/ and shaders/ is checked (BR's tests/ are not: white-box tests such as SlabGpuTests compile module sources on
#     purpose). The module's private parts, as paths under the repository root (BasicRenderer/), are:
#       - Plugins/Materials/src/, tests/ and cmake/ (the module library's implementation, its tests and audits),
#       - Plugins/Materials/SlabCore/src/, tests/ and tools/ (SlabCore's implementation),
#       - the internal headers: every detail/ directory under include/ORGMaterials/ and SlabCore/include/ORGMaterials/,
#       - the module's own entry shaders, the files directly under Plugins/Materials/shaders/ (materialClassify.hlsl,
#         materialEvaluate.hlsl): a host runs them through the module's passes, never includes them.
#     The module's public surface is <ORGMaterials/...> outside detail/ (C++: include/, SlabCore/include/ and
#     libraries/skyrim/include/) and shaders/include/ (the shader library a host reaches through "MaterialsShaders/include/", plan §3.2).
#     BasicRenderer's own side of the material system is host code, not the module's: src/Integrations/Materials/ (the
#     material store, row publication with its texture gating, the evaluation adapter; MM decisions keep them in BR) and
#     shaders/Include/slab/ (the lighting adapters over the closure API). BR's runtime owns that store and may include it, as it
#     includes src/Integrations/CLod/ for CLod (CLodConsumerBoundaryAudit draws the same line).
# (b) Module files (Plugins/Materials/) that include anything of BasicRenderer's tree.
# (c) Include lines of an <ORGMaterials/.../detail/...> header, by their text, in the files (a) leaves out: BR's tests/ and the
#     example modules (Plugins/Example*/). Only ORG-Materials itself, its tests included, may use its detail headers.
#
# Each #include is resolved the way the compilers find it: beside the including file, then BR's src/, include/, generated/,
# root, shaders/ and shaders/Include/, then the module's SlabCore/include, include/, libraries/skyrim/include and shaders/; a "MaterialsShaders/" include
# resolves to the module's shaders/ (the staged prefix). Only lines whose file name matches a private file's name are resolved
# for (a), which keeps the scan fast. Stages 0-9 ran this as a ratchet on a wider set (BR's store and adapters counted as
# internals, 34 lines at stage 0, 31 after stage 9); stage 10 drew the boundary where the module ends.
cmake_minimum_required(VERSION 3.16)
if(NOT MATERIALS_BR_ROOT)
    message(FATAL_ERROR "MATERIALS_BR_ROOT is not set")
endif()
# Strict: both ceilings are 0 (stage 10).
if(NOT DEFINED MATERIALS_BR_INTERNAL_INCLUDE_CEILING)
    set(MATERIALS_BR_INTERNAL_INCLUDE_CEILING 0)
endif()
if(NOT DEFINED MATERIALS_MODULE_BR_INCLUDE_CEILING)
    set(MATERIALS_MODULE_BR_INCLUDE_CEILING 0)
endif()

get_filename_component(_br "${MATERIALS_BR_ROOT}" ABSOLUTE)
get_filename_component(_repo "${_br}/.." ABSOLUTE)

# The module's private parts, as lower-case prefixes relative to the repository root.
set(_internalPrefixes
    "plugins/materials/src/"
    "plugins/materials/tests/"
    "plugins/materials/cmake/"
    "plugins/materials/include/orgmaterials/detail/"
    "plugins/materials/slabcore/include/orgmaterials/graph/detail/"
    "plugins/materials/slabcore/include/orgmaterials/slab/detail/"
    "plugins/materials/slabcore/src/"
    "plugins/materials/slabcore/tests/"
    "plugins/materials/slabcore/tools/")
# BR includers exempt from (a): none.
set(_allowedIncluderPrefixes "")

set(_searchDirs "${_br}/src" "${_br}/include" "${_br}/generated" "${_br}" "${_br}/shaders" "${_br}/shaders/Include"
    "${_repo}/Plugins/Materials/SlabCore/include" "${_repo}/Plugins/Materials/include"
    "${_repo}/Plugins/Materials/libraries/skyrim/include" "${_repo}/Plugins/Materials/shaders")
set(_exts h hpp cpp inl hlsl hlsli)

# Sets <out> to the lower-case path relative to the repository root, or "" when outside it.
function(_mm_relative out file)
    file(RELATIVE_PATH _rel "${_repo}" "${file}")
    string(REPLACE "\\" "/" _rel "${_rel}")
    if(_rel MATCHES "^\\.\\./" OR IS_ABSOLUTE "${_rel}")
        set(${out} "" PARENT_SCOPE)
    else()
        string(TOLOWER "${_rel}" _rel)
        set(${out} "${_rel}" PARENT_SCOPE)
    endif()
endfunction()

# Sets <out> to TRUE when <rel> starts with one of the prefixes in the list named <prefixes>.
function(_mm_has_prefix out rel prefixes)
    set(_hit FALSE)
    foreach(_prefix IN LISTS ${prefixes})
        string(FIND "${rel}" "${_prefix}" _at)
        if(_at EQUAL 0)
            set(_hit TRUE)
            break()
        endif()
    endforeach()
    set(${out} ${_hit} PARENT_SCOPE)
endfunction()

function(_mm_is_internal out rel)
    _mm_has_prefix(_internal "${rel}" _internalPrefixes)
    # The module's entry shaders: files directly under plugins/materials/shaders/.
    if(NOT _internal AND rel MATCHES "^plugins/materials/shaders/[^/]+$")
        set(_internal TRUE)
    endif()
    set(${out} ${_internal} PARENT_SCOPE)
endfunction()

# The internal files' names (lower case), to prefilter include lines.
set(_internalGlobs)
foreach(_dir "${_repo}/Plugins/Materials")
    foreach(_ext IN LISTS _exts)
        list(APPEND _internalGlobs "${_dir}/*.${_ext}")
    endforeach()
endforeach()
file(GLOB_RECURSE _internalFiles ${_internalGlobs})
set(_internalNames "")
foreach(_file IN LISTS _internalFiles)
    _mm_relative(_rel "${_file}")
    _mm_is_internal(_internal "${_rel}")
    if(_internal)
        get_filename_component(_name "${_file}" NAME)
        string(TOLOWER "${_name}" _name)
        list(APPEND _internalNames "${_name}")
    endif()
endforeach()
list(REMOVE_DUPLICATES _internalNames)

# Counts the include lines of <files> that resolve to a path accepted by <predicate> (internal or br); appends the hit
# paths to <hitsVar>.
function(_mm_scan countVar hitsVar files mode)
    set(_count 0)
    set(_hits "")
    foreach(_file IN LISTS files)
        _mm_relative(_fileRel "${_file}")
        get_filename_component(_dir "${_file}" DIRECTORY)
        file(STRINGS "${_file}" _includes REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]")
        foreach(_line IN LISTS _includes)
            if(NOT _line MATCHES "^[ \t]*#[ \t]*include[ \t]*[<\"]([^>\"]+)[>\"]")
                continue()
            endif()
            set(_name "${CMAKE_MATCH_1}")
            if(mode STREQUAL "internal")
                get_filename_component(_leaf "${_name}" NAME)
                string(TOLOWER "${_leaf}" _leaf)
                list(FIND _internalNames "${_leaf}" _known)
                if(_known EQUAL -1)
                    continue()
                endif()
            endif()
            set(_resolved "")
            if(_name MATCHES "^MaterialsShaders/(.*)$")
                set(_name "${CMAKE_MATCH_1}")
                set(_bases "${_repo}/Plugins/Materials/shaders")
            else()
                set(_bases "${_dir}" ${_searchDirs})
            endif()
            foreach(_base IN LISTS _bases)
                if(EXISTS "${_base}/${_name}" AND NOT IS_DIRECTORY "${_base}/${_name}")
                    get_filename_component(_resolved "${_base}/${_name}" ABSOLUTE)
                    break()
                endif()
            endforeach()
            if(_resolved STREQUAL "")
                continue()
            endif()
            _mm_relative(_rel "${_resolved}")
            if(_rel STREQUAL "")
                continue()
            endif()
            if(mode STREQUAL "internal")
                _mm_is_internal(_hit "${_rel}")
            else()
                string(FIND "${_rel}" "basicrenderer/" _at)
                if(_at EQUAL 0)
                    set(_hit TRUE)
                else()
                    set(_hit FALSE)
                endif()
            endif()
            if(_hit)
                math(EXPR _count "${_count} + 1")
                list(APPEND _hits "${_fileRel} -> ${_rel}")
            endif()
        endforeach()
    endforeach()
    set(${countVar} ${_count} PARENT_SCOPE)
    set(${hitsVar} "${_hits}" PARENT_SCOPE)
endfunction()

# (a) BR includers outside the internals and the allowed places.
set(_brGlobs)
foreach(_dir src include shaders)
    foreach(_ext IN LISTS _exts)
        list(APPEND _brGlobs "${_br}/${_dir}/*.${_ext}")
    endforeach()
endforeach()
file(GLOB_RECURSE _brFiles ${_brGlobs})
set(_includers "")
foreach(_file IN LISTS _brFiles)
    _mm_relative(_rel "${_file}")
    string(FIND "${_rel}" "basicrenderer/include/thirdparty/" _vendored)
    if(_vendored EQUAL 0)
        continue()
    endif()
    _mm_has_prefix(_allowed "${_rel}" _allowedIncluderPrefixes)
    if(NOT _allowed)
        list(APPEND _includers "${_file}")
    endif()
endforeach()
_mm_scan(_brCount _brHits "${_includers}" internal)

# (b) Module files that include BasicRenderer.
set(_moduleGlobs)
foreach(_ext IN LISTS _exts)
    list(APPEND _moduleGlobs "${_repo}/Plugins/Materials/*.${_ext}")
endforeach()
file(GLOB_RECURSE _moduleFiles ${_moduleGlobs})
_mm_scan(_moduleCount _moduleHits "${_moduleFiles}" br)

# (c) Detail headers included by BR's tests and the example modules.
set(_outsideGlobs)
foreach(_ext IN LISTS _exts)
    list(APPEND _outsideGlobs "${_br}/tests/*.${_ext}" "${_repo}/Plugins/Example*/*.${_ext}")
endforeach()
file(GLOB_RECURSE _outsideFiles ${_outsideGlobs})
set(_detailHits "")
foreach(_file IN LISTS _outsideFiles)
    file(STRINGS "${_file}" _includes REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]ORGMaterials/([^>\"]*/)?detail/")
    _mm_relative(_fileRel "${_file}")
    foreach(_line IN LISTS _includes)
        list(APPEND _detailHits "${_fileRel}: ${_line}")
    endforeach()
endforeach()
list(LENGTH _detailHits _detailCount)
list(LENGTH _outsideFiles _outsideCount)

# Report: the internal headers included most from outside.
set(_targets "")
foreach(_hit IN LISTS _brHits)
    string(REGEX REPLACE "^.* -> " "" _target "${_hit}")
    list(APPEND _targets "${_target}")
endforeach()
set(_rows "")
set(_unique ${_targets})
if(_unique)
    list(REMOVE_DUPLICATES _unique)
endif()
foreach(_header IN LISTS _unique)
    set(_n 0)
    foreach(_t IN LISTS _targets)
        if(_t STREQUAL _header)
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
list(LENGTH _includers _includerCount)
list(LENGTH _moduleFiles _moduleFileCount)
set(_report "Materials module boundary: (a) ${_brCount} include lines from ${_includerCount} BR files reach the module's private parts (ceiling ${MATERIALS_BR_INTERNAL_INCLUDE_CEILING}); (b) ${_moduleCount} include lines from ${_moduleFileCount} module files reach BasicRenderer (ceiling ${MATERIALS_MODULE_BR_INCLUDE_CEILING}). Internals included most:\n")
set(_shown 0)
foreach(_row IN LISTS _rows)
    if(_shown EQUAL 30)
        break()
    endif()
    string(REGEX REPLACE "^0+([0-9])" "\\1" _row "${_row}")
    string(APPEND _report "  ${_row}\n")
    math(EXPR _shown "${_shown} + 1")
endforeach()
string(APPEND _report "  (c) ${_detailCount} include lines from ${_outsideCount} test and example module files reach a detail/ header (ceiling 0)\n")
if(MATERIALS_AUDIT_LIST OR _brCount GREATER 0 OR _moduleCount GREATER 0 OR _detailCount GREATER 0)
    string(APPEND _report "Every line:\n")
    foreach(_hit IN LISTS _brHits _moduleHits _detailHits)
        string(APPEND _report "  ${_hit}\n")
    endforeach()
endif()

set(_failed FALSE)
if(_brCount GREATER MATERIALS_BR_INTERNAL_INCLUDE_CEILING)
    string(APPEND _report "BasicRenderer reaches the materials module's private parts: use its public headers (<ORGMaterials/...> outside detail/, MaterialsShaders/include/), or make what it needs public.\n")
    set(_failed TRUE)
endif()
if(_moduleCount GREATER MATERIALS_MODULE_BR_INCLUDE_CEILING)
    string(APPEND _report "The materials module includes BasicRenderer: reach the host through a host interface or service instead.\n")
    set(_failed TRUE)
endif()
if(_detailCount GREATER 0)
    string(APPEND _report "A test or example module includes an ORGMaterials detail/ header: use a public one, or make what it needs public.\n")
    set(_failed TRUE)
endif()
if(_failed)
    message(FATAL_ERROR "${_report}")
endif()
message(STATUS "${_report}")
