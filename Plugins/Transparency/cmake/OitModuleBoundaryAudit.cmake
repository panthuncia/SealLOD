# Fails if the transparency module reaches into a host or a geometry provider. Run as:
#   cmake -DOIT_MODULE_ROOT=<Plugins/Transparency> -P <this file>
#
# The module's C++ (include/, src/, samples/) may include OpenRenderGraph, ORGModuleServices, BasicRHI and its own headers. It
# may not include a host's headers (BasicRenderer/...), a geometry provider's or another module's (CLod/..., VSM/..., Hair/...),
# reach out of its tree with "../", or name a BasicRenderer resource (a Builtin:: token outside a comment).
# Its shaders (shaders/, samples/shaders/) include only each other, through the "OitShaders/" prefix, and the host's
# interfaces (host/oit_view.hlsli, host/oit_shading.hlsli).
if(NOT OIT_MODULE_ROOT)
    message(FATAL_ERROR "OIT_MODULE_ROOT is not set")
endif()

set(_violations "")
set(_globs)
foreach(_dir include src shaders samples tests)
    list(APPEND _globs "${OIT_MODULE_ROOT}/${_dir}/*.h" "${OIT_MODULE_ROOT}/${_dir}/*.hpp" "${OIT_MODULE_ROOT}/${_dir}/*.cpp"
        "${OIT_MODULE_ROOT}/${_dir}/*.hlsl" "${OIT_MODULE_ROOT}/${_dir}/*.hlsli")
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
    file(RELATIVE_PATH _rel "${OIT_MODULE_ROOT}" "${_file}")
    set(_lineNumber 0)
    foreach(_line IN LISTS _lines)
        math(EXPR _lineNumber "${_lineNumber} + 1")
        string(REGEX REPLACE "//.*$" "" _code "${_line}")
        string(REGEX MATCH "^[ \t]*\\*" _blockProse "${_code}")
        if(_blockProse)
            continue()
        endif()
        if(_code MATCHES "#[ \t]*include[ \t]*[<\"](BasicRenderer/|basicrenderer/|CLod/|VSM/|Hair/|HairIntegration/)")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: includes a host or provider header: ${_line}\n")
        endif()
        if(_code MATCHES "#[ \t]*include[ \t]*[<\"]\\.\\./")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: includes out of its directory: ${_line}\n")
        endif()
        if(_ext MATCHES "^\\.hlsli?$" AND _code MATCHES "#[ \t]*include[ \t]*[<\"]"
            AND NOT _code MATCHES "#[ \t]*include[ \t]*[<\"](OitShaders/|host/oit_)")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: a shader include outside OitShaders/ and the host interfaces: ${_line}\n")
        endif()
        if(_code MATCHES "Builtin::")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: names a host resource: ${_line}\n")
        endif()
    endforeach()
endforeach()

list(LENGTH _files _count)
if(_violations)
    message(FATAL_ERROR "The transparency module reaches into a host or a provider:\n${_violations}")
endif()
message(STATUS "Transparency module boundary: ${_count} files checked, no host or provider includes, no host resources")
