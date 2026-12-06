# ORGTransparency: order-independent transparency for OpenRenderGraph hosts. This directory is to become the root of the
# ORG-Transparency repository; for now it builds only as a subdirectory of a host (BasicRenderer adds it).
#
# What lives here so far is the contract a geometry provider draws its transparent fragments through (include/OIT/):
# the phases its raster passes go between (OitAnchors.h), the resources it declares by name and the host resources the
# module imports (OitResourceNames.h), and the shader interface ids (OitShaderInterfaces.h); and its shader side
# (shaders/include/: the AVBOIT types and helpers, oit.fragment.v1). The AVBOIT passes, their extension and their screen-space
# shaders are still in BasicRenderer (src/Transparency, shaders/oit).
#
# The contract names nothing of a host or a geometry provider: its C++ headers include only the standard library, its shaders
# only each other and the host's view interface (host/oit_view.hlsli).
cmake_minimum_required(VERSION 3.21)

add_library(ORGTransparencyContract INTERFACE)
add_library(ORGTransparency::Contract ALIAS ORGTransparencyContract)
target_sources(ORGTransparencyContract INTERFACE
    FILE_SET HEADERS
    BASE_DIRS "${CMAKE_CURRENT_LIST_DIR}/include"
    FILES
        "${CMAKE_CURRENT_LIST_DIR}/include/OIT/OitAnchors.h"
        "${CMAKE_CURRENT_LIST_DIR}/include/OIT/OitResourceNames.h"
        "${CMAKE_CURRENT_LIST_DIR}/include/OIT/OitShaderInterfaces.h")
target_include_directories(ORGTransparencyContract INTERFACE "${CMAKE_CURRENT_LIST_DIR}/include")
target_compile_features(ORGTransparencyContract INTERFACE cxx_std_17)

# The provider-facing shaders: the AVBOIT types, the helpers that read the module's resources through the host's view
# interface (host/oit_view.hlsli), and oit.fragment.v1 (oitFragment.hlsli), the functions a geometry provider's transparent
# fragments call. A host compiles them at run time from the folder oit_stage_module_shaders stages them into, registered as
# the "OitShaders/" include prefix (shaders include them as "OitShaders/include/...").
set(OIT_SHADER_INCLUDE_FILES
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/avboitCommon.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/avboitTypes.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/include/oitFragment.hlsli")
# A global property, because hosts call oit_stage_module_shaders from their own directories.
set_property(GLOBAL PROPERTY OIT_SHADER_INCLUDE_FILES ${OIT_SHADER_INCLUDE_FILES})

# Stages the shaders under <stage_dir>/include/ before <target> builds.
function(oit_stage_module_shaders target stage_dir)
    get_property(_files GLOBAL PROPERTY OIT_SHADER_INCLUDE_FILES)
    string(MAKE_C_IDENTIFIER "${target}" _id)
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${_id}_OitShaders.stamp")
    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}/include"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${_files} "${stage_dir}/include"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS ${_files}
        COMMENT "Staging the transparency module's shaders for ${target}"
        VERBATIM)
    add_custom_target(${_id}_OitShaders DEPENDS "${_stamp}")
    add_dependencies(${target} ${_id}_OitShaders)
endfunction()
