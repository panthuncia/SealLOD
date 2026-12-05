# Fails if the procedural wind module reaches into a host. Run as:
#   cmake -DWIND_ROOT=<Plugins/ProceduralWind> -DWIND_LINKS=<a|b|...> -P <this file>.
#
# The module side (include/, src/, shaders/, tests/) may include OpenRenderGraph, ORGModuleServices, BasicRHI and its own
# headers. It may not include a host's headers (BasicRenderer/..., the BasicRenderer integration's
# ProceduralWindIntegration/...), name a BasicRenderer resource (a Builtin:: token outside a comment), or link a host
# library. integration/ is the host side and is not checked.
if(NOT WIND_ROOT)
    message(FATAL_ERROR "WIND_ROOT is not set")
endif()

set(_violations "")
set(_globs)
foreach(_dir include src shaders tests)
    list(APPEND _globs "${WIND_ROOT}/${_dir}/*.h" "${WIND_ROOT}/${_dir}/*.hpp" "${WIND_ROOT}/${_dir}/*.cpp"
        "${WIND_ROOT}/${_dir}/*.hlsl" "${WIND_ROOT}/${_dir}/*.hlsli")
endforeach()
file(GLOB_RECURSE _files ${_globs})

foreach(_file IN LISTS _files)
    # Read lines without CMake's list syntax getting in the way: ';' and brackets would split or join them.
    file(READ "${_file}" _content)
    string(REPLACE ";" "," _content "${_content}")
    string(REPLACE "[" "(" _content "${_content}")
    string(REPLACE "]" ")" _content "${_content}")
    string(REPLACE "\\" "/" _content "${_content}")
    string(REPLACE "\n" ";" _lines "${_content}")
    set(_lineNumber 0)
    foreach(_line IN LISTS _lines)
        math(EXPR _lineNumber "${_lineNumber} + 1")
        # Only code counts: drop a line comment, and skip lines inside or opening a block comment's prose.
        string(REGEX REPLACE "//.*$" "" _code "${_line}")
        string(REGEX MATCH "^[ \t]*\\*" _blockProse "${_code}")
        if(_blockProse)
            continue()
        endif()
        if(_code MATCHES "#[ \t]*include[ \t]*[<\"](BasicRenderer/|basicrenderer/|ProceduralWindIntegration/)")
            file(RELATIVE_PATH _rel "${WIND_ROOT}" "${_file}")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: includes a host header: ${_line}\n")
        endif()
        if(_code MATCHES "Builtin::")
            file(RELATIVE_PATH _rel "${WIND_ROOT}" "${_file}")
            string(APPEND _violations "  ${_rel}:${_lineNumber}: names a host resource: ${_line}\n")
        endif()
    endforeach()
endforeach()

string(REPLACE "|" ";" _links "${WIND_LINKS}")
foreach(_link IN LISTS _links)
    if(_link MATCHES "^BasicRenderer(::|$)" OR _link MATCHES "ProceduralWindPlugin")
        string(APPEND _violations "  ProceduralWindModule/ProceduralWindOffline link a host library: ${_link}\n")
    endif()
endforeach()

list(LENGTH _files _count)
if(_violations)
    message(FATAL_ERROR "The procedural wind module reaches into a host:\n${_violations}")
endif()
message(STATUS "Procedural wind module boundary: ${_count} files checked, no host includes, resources or links")
