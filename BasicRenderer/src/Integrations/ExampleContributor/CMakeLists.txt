# BasicRenderer's binding of the example surface contributor (Plugins/ExampleContributor, OP8.4): the module's shader prefix, the
# renderer's implementation of its view interface (shaders/host/example_contributor/), its programs through the materials
# module's contributor API with the renderer's host injected, and the pass's placement. Its own library, like the example
# providers' binding: only a host that links it (the demo, as BasicRenderer::ExampleContributorPlugin) pulls in the module.
add_library(BrExampleContributorIntegration STATIC
    BrExampleContributor.h
    BrExampleContributor.cpp)
add_library(BasicRenderer::ExampleContributorPlugin ALIAS BrExampleContributorIntegration)
target_compile_features(BrExampleContributorIntegration PUBLIC cxx_std_20)
# Included as "Integrations/ExampleContributor/...", like the renderer's own integrations.
get_filename_component(_brExampleContributorIntegrationSrc "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
target_include_directories(BrExampleContributorIntegration PUBLIC "${_brExampleContributorIntegrationSrc}")
target_link_libraries(BrExampleContributorIntegration PUBLIC ORGExampleContributor::ExampleContributor BasicRenderer::BasicRenderer
    PRIVATE ORGMaterials::Materials)
