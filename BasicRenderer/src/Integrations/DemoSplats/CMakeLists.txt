# The demo's record list provider demo.splats (OP9.2): a world-planar list of splat records holding texture handles, its provider
# library registered with the materials registry, the resource set mapped to its exports and the upload pass's placement. Its own
# library, like the example providers' binding: only the demo links it (BasicRenderer::DemoSplatsPlugin), used with BR_DEMO_SPLATS=1.
add_library(BrDemoSplatsIntegration STATIC
    BrDemoSplats.h
    BrDemoSplats.cpp)
add_library(BasicRenderer::DemoSplatsPlugin ALIAS BrDemoSplatsIntegration)
target_compile_features(BrDemoSplatsIntegration PUBLIC cxx_std_20)
# Included as "Integrations/DemoSplats/...", like the renderer's own integrations.
get_filename_component(_brDemoSplatsIntegrationSrc "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
target_include_directories(BrDemoSplatsIntegration PUBLIC "${_brDemoSplatsIntegrationSrc}")
target_link_libraries(BrDemoSplatsIntegration PUBLIC BasicRenderer::BasicRenderer
    PRIVATE ORGMaterials::Materials OpenRenderGraph::OpenRenderGraph ORGModuleServices::ORGModuleServices)
if(MSVC)
    target_compile_options(BrDemoSplatsIntegration PRIVATE /EHsc)
endif()
