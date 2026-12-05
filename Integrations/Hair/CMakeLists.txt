# BasicRenderer's binding of the hair module (Plugins/Hair, the ORGHair repository): the scene source over the renderer's
# scene, the binding table from hair's logical names and symbolic anchors to the renderer's resources and passes, the
# adapter onto the renderer's virtual shadow caster interface, and the renderer's HLSL for hair's shader interfaces.
# The demo links it as BasicRenderer::HairPlugin.
add_library(BrHairIntegration STATIC
    include/HairIntegration/BrHairBindings.h
    include/HairIntegration/BrHairExtension.h
    include/HairIntegration/BrHairSceneSource.h
    include/HairIntegration/BrHairShaderInterfaces.h
    src/BrHairBindings.cpp
    src/BrHairExtension.cpp
    src/BrHairSceneSource.cpp
    src/BrHairShaderInterfaces.cpp)
add_library(BasicRenderer::HairPlugin ALIAS BrHairIntegration)
target_compile_features(BrHairIntegration PUBLIC cxx_std_20)
target_include_directories(BrHairIntegration PUBLIC "${CMAKE_CURRENT_LIST_DIR}/include")
target_link_libraries(BrHairIntegration PUBLIC ORGHair::HairModule BasicRenderer::BasicRenderer)

# The renderer compiles hair's shaders at run time from HairShaders/ in its runtime root (beside shaders/): the module's
# shaders as the module stages them, plus the renderer's interface implementations in HairShaders/HairHost/, which
# RegisterBrHairShaderInterfaces maps the "HairHost/" include prefix to.
set(BR_HAIR_SHADER_STAGE_DIR "${CMAKE_BINARY_DIR}/BasicRenderer/HairShaders")
hair_stage_module_shaders(BrHairIntegration "${BR_HAIR_SHADER_STAGE_DIR}")
set(BR_HAIR_HOST_SHADER_FILES
    "${CMAKE_CURRENT_LIST_DIR}/shaders/brHairHostCommon.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/hairLighting.v1.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/hairScene.v1.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/hairShadowCaster.v1.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/hairSurfaceRead.v1.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/hairSurfaceWrite.v1.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/hairView.v1.hlsli"
    "${CMAKE_CURRENT_LIST_DIR}/shaders/hairWind.v1.hlsli")
set(BR_HAIR_HOST_SHADER_STAMP "${CMAKE_CURRENT_BINARY_DIR}/BrHairHostShaders.stamp")
add_custom_command(
    OUTPUT "${BR_HAIR_HOST_SHADER_STAMP}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${BR_HAIR_SHADER_STAGE_DIR}/HairHost"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${BR_HAIR_HOST_SHADER_FILES} "${BR_HAIR_SHADER_STAGE_DIR}/HairHost"
    COMMAND "${CMAKE_COMMAND}" -E touch "${BR_HAIR_HOST_SHADER_STAMP}"
    DEPENDS ${BR_HAIR_HOST_SHADER_FILES}
    COMMENT "Staging BasicRenderer's hair interface shaders"
    VERBATIM)
add_custom_target(BrHairHostShaders DEPENDS "${BR_HAIR_HOST_SHADER_STAMP}")
add_dependencies(BrHairIntegration BrHairHostShaders)
