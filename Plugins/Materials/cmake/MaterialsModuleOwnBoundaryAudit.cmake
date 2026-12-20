# Fails if the materials module reaches into a host. Run as:
#   cmake -DMATERIALS_MODULE_ROOT=<Plugins/Materials> -P <this file>
#
# The module's C++ (include/, src/) may include OpenRenderGraph, ORGModuleServices, BasicRHI and its own headers.
# It may not include a host's headers (BasicRenderer/...) or another module's, reach out of its tree with "../", or
# name a BasicRenderer resource (a Builtin:: token outside a comment). Its shaders (shaders/) include only each other, through
# the "MaterialsShaders/" prefix, the registered slab kinds' dispatch ("MaterialsKinds/", the module's stub or the one generated
# for a host's registrations: Materials/MaterialKinds.h), the module ABI ("ORGModuleServices/") and the host's interface
# implementations ("MaterialsHost/"). Nothing in it, comments included, names SARP ("sarp" in any case: OP6b.4): a host's
# surface names and identity are the host's (SurfaceContract.h, surfaceTargets.hlsli's identity hook).
# Nor does it name Skyrim (OP11): the Skyrim library is its own target, libraries/skyrim/ (ORGMaterialsSkyrim), outside these folders.
if(NOT MATERIALS_MODULE_ROOT)
    message(FATAL_ERROR "MATERIALS_MODULE_ROOT is not set")
endif()

set(_violations "")
set(_globs)
foreach(_dir include src shaders SlabCore)
    list(APPEND _globs "${MATERIALS_MODULE_ROOT}/${_dir}/*.h" "${MATERIALS_MODULE_ROOT}/${_dir}/*.cpp"
        "${MATERIALS_MODULE_ROOT}/${_dir}/*.hlsl" "${MATERIALS_MODULE_ROOT}/${_dir}/*.hlsli")
endforeach()
file(GLOB_RECURSE _files ${_globs})

foreach(_file IN LISTS _files)
    file(READ "${_file}" _content)
    string(REPLACE ";" "," _content "${_content}")
    string(REPLACE "[" "(" _content "${_content}")
    string(REPLACE "]" ")" _content "${_content}")
    string(REPLACE "\\" "/" _content "${_content}")
    string(REPLACE "\n" ";" _lines "${_content}")
    get_filename_component(_ext "${_file}" LAST_EXT)
    file(RELATIVE_PATH _rel "${MATERIALS_MODULE_ROOT}" "${_file}")
    set(_lineNumber 0)
    foreach(_line IN LISTS _lines)
        math(EXPR _lineNumber "${_lineNumber} + 1")
        string(REGEX REPLACE "//.*$" "" _code "${_line}")
        if(_code MATCHES "#[ \t]*include[ \t]*[<\"](BasicRenderer/|basicrenderer/|CLod/|VSM/|OIT/|Hair/|CORTAO/|DepthPyramid/|StochasticLighting/|Terrain/)")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: includes a host or module header: ${_line}\n")
        endif()
        if(_code MATCHES "#[ \t]*include[ \t]*[<\"]\\.\\./")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: includes out of its directory: ${_line}\n")
        endif()
        if(_ext MATCHES "^\\.hlsli?$" AND _code MATCHES "#[ \t]*include[ \t]*[<\"]"
            AND NOT _code MATCHES "#[ \t]*include[ \t]*[<\"](MaterialsShaders/|MaterialsKinds/|ORGModuleServices/|MaterialsHost/)")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: a shader include outside MaterialsShaders/, MaterialsKinds/, ORGModuleServices/ and MaterialsHost/: ${_line}\n")
        endif()
        if(_code MATCHES "Builtin::")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: names a host resource: ${_line}\n")
        endif()
        string(TOLOWER "${_line}" _lower)
        if(_lower MATCHES "sarp")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: names SARP: ${_line}\n")
        endif()
        if(_lower MATCHES "skyrim")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: names Skyrim (its library is libraries/skyrim/, ORGMaterialsSkyrim): ${_line}\n")
        endif()
    endforeach()
endforeach()

list(LENGTH _files _count)
if(_violations)
    message(FATAL_ERROR "The materials module reaches into a host:\n${_violations}")
endif()
message(STATUS "Materials module boundary: ${_count} files checked, no host includes, no host resources, no SARP, no Skyrim")
