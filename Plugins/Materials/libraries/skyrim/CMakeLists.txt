# ORGMaterialsSkyrim: the Skyrim material library (docs/material/Materials_Overhaul_Plan.md §11.8.3.1 in BasicRenderer, OP11): the
# argument block an importer fills, its serialization and the builder of its graph. Depends on SlabCore only; importers and hosts
# that read Skyrim content link it, the generic module does not.
add_library(ORGMaterialsSkyrim STATIC
    include/MaterialsSkyrim/SkyrimMaterial.h
    src/SkyrimMaterial.cpp)
add_library(ORGMaterials::MaterialsSkyrim ALIAS ORGMaterialsSkyrim)
set_target_properties(ORGMaterialsSkyrim PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_include_directories(ORGMaterialsSkyrim PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_link_libraries(ORGMaterialsSkyrim PUBLIC SlabCore)

add_executable(SkyrimMaterialTests tests/SkyrimMaterialTests.cpp)
set_target_properties(SkyrimMaterialTests PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
target_link_libraries(SkyrimMaterialTests PRIVATE ORGMaterialsSkyrim)
add_test(NAME SkyrimMaterialTests COMMAND SkyrimMaterialTests)
foreach(_skyrim_target ORGMaterialsSkyrim SkyrimMaterialTests)
    target_compile_definitions(${_skyrim_target} PRIVATE NOMINMAX)
    if(MSVC)
        target_compile_options(${_skyrim_target} PRIVATE /Zc:preprocessor /EHsc)
    endif()
endforeach()
