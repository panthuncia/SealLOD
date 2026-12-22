# Fails if the example providers module reaches into a host. Run as:
#   cmake -DEXAMPLE_PROVIDERS_MODULE_ROOT=<Plugins/ExampleMaterialProviders> -P <this file>
#
# The module's C++ (include/, src/) may include OpenRenderGraph, ORGModuleServices, BasicRHI and its own headers.
# It may not include a host's headers (BasicRenderer/...) or another module's (the materials module's among them: its providers
# are data, a library the host registers), reach out of its tree with "../", or name a BasicRenderer resource (a Builtin:: token
# outside a comment). Its shaders (shaders/) include only each other, through the "ExampleProvidersShaders/" prefix, the module
# ABI ("ORGModuleServices/") and the materials program ABI ("MaterialsShaders/include/"), which a provider's HLSL is written
# against. Its tests (tests/) are not checked.
if(NOT EXAMPLE_PROVIDERS_MODULE_ROOT)
    message(FATAL_ERROR "EXAMPLE_PROVIDERS_MODULE_ROOT is not set")
endif()

set(_violations "")
set(_globs)
foreach(_dir include src shaders)
    list(APPEND _globs "${EXAMPLE_PROVIDERS_MODULE_ROOT}/${_dir}/*.h" "${EXAMPLE_PROVIDERS_MODULE_ROOT}/${_dir}/*.cpp"
        "${EXAMPLE_PROVIDERS_MODULE_ROOT}/${_dir}/*.hlsl" "${EXAMPLE_PROVIDERS_MODULE_ROOT}/${_dir}/*.hlsli")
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
    file(RELATIVE_PATH _rel "${EXAMPLE_PROVIDERS_MODULE_ROOT}" "${_file}")
    set(_lineNumber 0)
    foreach(_line IN LISTS _lines)
        math(EXPR _lineNumber "${_lineNumber} + 1")
        string(REGEX REPLACE "//.*$" "" _code "${_line}")
        if(_code MATCHES "#[ \t]*include[ \t]*[<\"](BasicRenderer/|basicrenderer/|ORGClusterLOD/|ORGVirtualShadowMaps/|ORGTransparency/|ORGHair/|ORGCORTAO/|ORGMaterials/|ORGTerrainRVT/)")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: includes a host or module header: ${_line}\n")
        endif()
        if(_code MATCHES "#[ \t]*include[ \t]*[<\"]\\.\\./")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: includes out of its directory: ${_line}\n")
        endif()
        if(_ext MATCHES "^\\.hlsli?$" AND _code MATCHES "#[ \t]*include[ \t]*[<\"]"
            AND NOT _code MATCHES "#[ \t]*include[ \t]*[<\"](ExampleProvidersShaders/|ORGModuleServices/|MaterialsShaders/include/)")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: a shader include outside ExampleProvidersShaders/, ORGModuleServices/ and MaterialsShaders/include/: ${_line}\n")
        endif()
        if(_code MATCHES "Builtin::")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: names a host resource: ${_line}\n")
        endif()
    endforeach()
endforeach()

list(LENGTH _files _count)
if(_violations)
    message(FATAL_ERROR "The example providers module reaches into a host:\n${_violations}")
endif()
message(STATUS "Example providers module boundary: ${_count} files checked, no host includes, no host resources")
