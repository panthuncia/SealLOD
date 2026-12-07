# BasicRenderer's binding of the hair module (Plugins/Hair, the ORGHair repository): the scene source over the renderer's
# scene, the binding table from hair's logical names and symbolic anchors to the renderer's resources and passes, the
# adapter onto the renderer's virtual shadow caster interface, and the registration of the renderer's HLSL for hair's shader
# interfaces (shaders/host/hair/). Unlike the other integrations beside it, it is its own library, not part of BasicRenderer:
# hair is opt-in, so only a host that links it (the demo, as BasicRenderer::HairPlugin) pulls in the hair module.
add_library(BrHairIntegration STATIC
    BrHairBindings.h
    BrHairExtension.h
    BrHairSceneSource.h
    BrHairShaderInterfaces.h
    BrHairBindings.cpp
    BrHairExtension.cpp
    BrHairSceneSource.cpp
    BrHairShaderInterfaces.cpp)
add_library(BasicRenderer::HairPlugin ALIAS BrHairIntegration)
target_compile_features(BrHairIntegration PUBLIC cxx_std_20)
# Included as "Integrations/Hair/...", like the renderer's own integrations.
get_filename_component(_brHairIntegrationSrc "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
target_include_directories(BrHairIntegration PUBLIC "${_brHairIntegrationSrc}")
target_link_libraries(BrHairIntegration PUBLIC ORGHair::HairModule BasicRenderer::BasicRenderer)

# The renderer compiles hair's shaders at run time from HairShaders/ in its runtime root (beside shaders/), as the module stages
# them. The renderer's implementations of hair's interfaces are in shaders/host/hair/, which RegisterBrHairShaderInterfaces
# maps the "HairHost/" include prefix to.
hair_stage_module_shaders(BrHairIntegration "${CMAKE_BINARY_DIR}/BasicRenderer/HairShaders")
