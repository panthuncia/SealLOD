find_package(nlohmann_json CONFIG REQUIRED)
find_package(lz4 CONFIG REQUIRED)
find_package(DirectX-Headers CONFIG REQUIRED)

# Procedural wind: ProceduralWindOffline (bake, cache and profile code, no GPU), ProceduralWindModule (the ORG module:
# runtime, frame graph extension and shaders, on OpenRenderGraph and ORGModuleServices only) and ProceduralWindPlugin
# (BasicRenderer's integration: bindings, scene source, shader interfaces). The module side names no host header and no
# host resource; WindModuleBoundaryAudit enforces that.

add_library(ProceduralWindOffline STATIC
    src/WindOffline.cpp
    src/WindProfile.cpp)
add_library(BasicRenderer::ProceduralWindOffline ALIAS ProceduralWindOffline)
target_compile_features(ProceduralWindOffline PUBLIC cxx_std_23)
target_include_directories(ProceduralWindOffline PUBLIC "${CMAKE_CURRENT_LIST_DIR}/include")
target_link_libraries(ProceduralWindOffline PUBLIC nlohmann_json::nlohmann_json lz4::lz4 Microsoft::DirectX-Headers)

add_executable(ProceduralWindOfflineTests tests/WindOfflineTests.cpp)
target_link_libraries(ProceduralWindOfflineTests PRIVATE ProceduralWindOffline)
add_test(NAME ProceduralWindOfflineTests COMMAND ProceduralWindOfflineTests)

# The module. Publishes Wind:: resources and imports WindIn:: ones; a host maps both onto its own names with
# org::ModuleBindings (BasicRenderer: MakeBrWindBindings).
add_library(ProceduralWindModule STATIC
    include/ProceduralWind/DynamicWindGPU.h
    include/ProceduralWind/ProceduralWindExtension.h
    include/ProceduralWind/ProceduralWindRuntime.h
    include/ProceduralWind/WindSceneSource.h
    src/ProceduralWindExtension.cpp
    src/ProceduralWindRuntime.cpp
    src/WindStructuredBuffer.h)
add_library(ProceduralWind::Module ALIAS ProceduralWindModule)
target_compile_features(ProceduralWindModule PUBLIC cxx_std_20)
target_include_directories(ProceduralWindModule PUBLIC "${CMAKE_CURRENT_LIST_DIR}/include")
target_include_directories(ProceduralWindModule PRIVATE "${CMAKE_CURRENT_LIST_DIR}/src")
target_link_libraries(ProceduralWindModule PUBLIC ProceduralWindOffline ORGModuleServices::ORGModuleServices
    OpenRenderGraph::OpenRenderGraph)

# The shaders are compiled at run time by the host, from a directory it chooses (the module registers it as the
# "WindShaders/" include prefix):
#   <dir>/            the module's shaders (shaders/*.hlsl)
#   <dir>/interfaces/ the module's exported contract (dynamicWindShared.hlsli) and the shader interfaces it includes
#                     (org::modules::IShaderInterfaceService), as the module documents them
#   <dir>/ORGModuleServices/Modules/  the OMS module ABI headers the shaders include
# A host stages its own implementations of the interfaces itself (BasicRenderer: WindShaders/WindHost/).
set(WIND_SHADER_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}/shaders")
if(DEFINED ORG_MODULE_SERVICES_SHADER_DIR)
    set(WIND_ORG_MODULE_SHADER_DIR "${ORG_MODULE_SERVICES_SHADER_DIR}")
else()
    set(WIND_ORG_MODULE_SHADER_DIR "${CMAKE_CURRENT_LIST_DIR}/../../ORGModuleServices/shaders")
endif()
set(WIND_SHADER_FILES
    "${WIND_SHADER_SOURCE_DIR}/ProceduralWind.hlsl"
    "${WIND_SHADER_SOURCE_DIR}/ProceduralWindDebug.hlsl")
set(WIND_SHADER_INTERFACE_FILES
    "${WIND_SHADER_SOURCE_DIR}/interfaces/dynamicWindShared.hlsli"
    "${WIND_SHADER_SOURCE_DIR}/interfaces/windScene.hlsli"
    "${WIND_SHADER_SOURCE_DIR}/interfaces/windView.hlsli")
set(WIND_SHADER_ORG_MODULE_FILES
    "${WIND_ORG_MODULE_SHADER_DIR}/Modules/orgModuleAbi.hlsli"
    "${WIND_ORG_MODULE_SHADER_DIR}/Modules/orgSceneContracts.hlsli")

# The lists are kept as global properties, because hosts call wind_stage_module_shaders from their own directories.
foreach(_windList WIND_SHADER_FILES WIND_SHADER_INTERFACE_FILES WIND_SHADER_ORG_MODULE_FILES)
    set_property(GLOBAL PROPERTY ${_windList} ${${_windList}})
endforeach()

# wind_stage_module_shaders(<target> <stage dir>): stages the module's shaders into <stage dir> before <target> builds.
function(wind_stage_module_shaders target stage_dir)
    foreach(_windList WIND_SHADER_FILES WIND_SHADER_INTERFACE_FILES WIND_SHADER_ORG_MODULE_FILES)
        get_property(${_windList} GLOBAL PROPERTY ${_windList})
    endforeach()
    string(MAKE_C_IDENTIFIER "${target}" _id)
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${_id}_WindShaders.stamp")
    add_custom_command(
        OUTPUT "${_stamp}"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}/interfaces"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${stage_dir}/ORGModuleServices/Modules"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${WIND_SHADER_FILES} "${stage_dir}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${WIND_SHADER_INTERFACE_FILES} "${stage_dir}/interfaces"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${WIND_SHADER_ORG_MODULE_FILES} "${stage_dir}/ORGModuleServices/Modules"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS ${WIND_SHADER_FILES} ${WIND_SHADER_INTERFACE_FILES} ${WIND_SHADER_ORG_MODULE_FILES}
        COMMENT "Staging the procedural wind module shaders for ${target}"
        VERBATIM)
    add_custom_target(${_id}_WindShaders DEPENDS "${_stamp}")
    add_dependencies(${target} ${_id}_WindShaders)
endfunction()

# BasicRenderer's integration. The target and alias names are the ones the renderer has always linked.
set(WIND_BR_INTEGRATION_DIR "${CMAKE_CURRENT_LIST_DIR}/integration/basicrenderer")
add_library(ProceduralWindPlugin STATIC
    "${WIND_BR_INTEGRATION_DIR}/include/ProceduralWindIntegration/BrProceduralWindExtension.h"
    "${WIND_BR_INTEGRATION_DIR}/include/ProceduralWindIntegration/BrWindBindings.h"
    "${WIND_BR_INTEGRATION_DIR}/include/ProceduralWindIntegration/BrWindSceneSource.h"
    "${WIND_BR_INTEGRATION_DIR}/include/ProceduralWindIntegration/BrWindShaderInterfaces.h"
    "${WIND_BR_INTEGRATION_DIR}/src/BrProceduralWindExtension.cpp"
    "${WIND_BR_INTEGRATION_DIR}/src/BrWindBindings.cpp"
    "${WIND_BR_INTEGRATION_DIR}/src/BrWindSceneSource.cpp"
    "${WIND_BR_INTEGRATION_DIR}/src/BrWindShaderInterfaces.cpp")
add_library(BasicRenderer::ProceduralWindPlugin ALIAS ProceduralWindPlugin)
target_compile_features(ProceduralWindPlugin PUBLIC cxx_std_20)
target_include_directories(ProceduralWindPlugin PUBLIC "${WIND_BR_INTEGRATION_DIR}/include")
target_link_libraries(ProceduralWindPlugin PUBLIC ProceduralWindModule BasicRenderer::BasicRenderer)

# The renderer compiles the wind shaders at run time from WindShaders/ in its runtime root (beside shaders/): the module's
# shaders as the module stages them, plus the renderer's interface implementations in WindShaders/WindHost/, which
# RegisterBrWindShaderInterfaces maps the "WindHost/" include prefix to.
set(BR_WIND_SHADER_STAGE_DIR "${CMAKE_BINARY_DIR}/BasicRenderer/WindShaders")
wind_stage_module_shaders(ProceduralWindPlugin "${BR_WIND_SHADER_STAGE_DIR}")
set(BR_WIND_HOST_SHADER_FILES
    "${WIND_BR_INTEGRATION_DIR}/shaders/brWindHostCommon.hlsli"
    "${WIND_BR_INTEGRATION_DIR}/shaders/windScene.hlsli"
    "${WIND_BR_INTEGRATION_DIR}/shaders/windView.hlsli")
set(BR_WIND_HOST_SHADER_STAMP "${CMAKE_CURRENT_BINARY_DIR}/BrWindHostShaders.stamp")
add_custom_command(
    OUTPUT "${BR_WIND_HOST_SHADER_STAMP}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${BR_WIND_SHADER_STAGE_DIR}/WindHost"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${BR_WIND_HOST_SHADER_FILES} "${BR_WIND_SHADER_STAGE_DIR}/WindHost"
    COMMAND "${CMAKE_COMMAND}" -E touch "${BR_WIND_HOST_SHADER_STAMP}"
    DEPENDS ${BR_WIND_HOST_SHADER_FILES}
    COMMENT "Staging BasicRenderer's procedural wind interface shaders"
    VERBATIM)
add_custom_target(BrWindHostShaders DEPENDS "${BR_WIND_HOST_SHADER_STAMP}")
add_dependencies(ProceduralWindPlugin BrWindHostShaders)

# The module boundary: the module side names no host header and no host resource (BasicRenderer's Builtin:: names), and
# ProceduralWindModule/ProceduralWindOffline link no host library.
add_test(NAME WindModuleBoundaryAudit
    COMMAND "${CMAKE_COMMAND}"
        "-DWIND_ROOT=${CMAKE_CURRENT_LIST_DIR}"
        "-DWIND_LINKS=$<JOIN:$<TARGET_PROPERTY:ProceduralWindModule,LINK_LIBRARIES>;$<TARGET_PROPERTY:ProceduralWindOffline,LINK_LIBRARIES>,|>"
        -P "${CMAKE_CURRENT_LIST_DIR}/cmake/WindModuleBoundaryAudit.cmake")

# A wind pass's frame values survive the descriptors its Record writes into the same constants.
add_test(NAME WindConstantsAudit
    COMMAND "${CMAKE_COMMAND}"
        "-DWIND_SOURCE=${CMAKE_CURRENT_LIST_DIR}/src/ProceduralWindExtension.cpp"
        -P "${CMAKE_CURRENT_LIST_DIR}/cmake/WindConstantsAudit.cmake")
