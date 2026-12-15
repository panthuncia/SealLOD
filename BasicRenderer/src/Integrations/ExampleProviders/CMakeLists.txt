# BasicRenderer's binding of the example material providers (Plugins/ExampleMaterialProviders, OP8.3): the module's shader
# prefix, its provider library in the materials registry, the resource set mapped to the module's exports and the wetness pass's
# placement. Its own library, like the hair integration: only a host that links it (the demo, as
# BasicRenderer::ExampleProvidersPlugin) pulls in the module.
add_library(BrExampleProvidersIntegration STATIC
    BrExampleProviders.h
    BrExampleProviders.cpp)
add_library(BasicRenderer::ExampleProvidersPlugin ALIAS BrExampleProvidersIntegration)
target_compile_features(BrExampleProvidersIntegration PUBLIC cxx_std_20)
# Included as "Integrations/ExampleProviders/...", like the renderer's own integrations.
get_filename_component(_brExampleProvidersIntegrationSrc "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
target_include_directories(BrExampleProvidersIntegration PUBLIC "${_brExampleProvidersIntegrationSrc}")
target_link_libraries(BrExampleProvidersIntegration PUBLIC ORGExampleMaterialProviders::ExampleMaterialProviders BasicRenderer::BasicRenderer
    PRIVATE ORGMaterials::Materials)
