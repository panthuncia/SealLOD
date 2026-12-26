# Regression tests of the 2026-12-26 review, area matcore. Modelled on two places:
#   Regression_matcore_core: MaterialFoldTests in BasicRenderer/Plugins/Materials/CMakeLists.txt (near line 512).
#   Regression_matcore_mtlx: MaterialsMtlxLoadTests in the same file (near line 457); its arguments come from the global property
#     MATERIALS_MTLX_ARGS, as BasicRenderer/CMakeLists.txt reads them (near line 480), so any scope after BasicRenderer's works.
# No device in either.

set(_regression_matcore_dir "${BR_REGRESSION_ROOT}/Plugins/Materials/tests/Regression")

add_executable(Regression_matcore_core "${_regression_matcore_dir}/matcore_core_tests.cpp")
target_link_libraries(Regression_matcore_core PRIVATE ORGMaterials::Core)
target_include_directories(Regression_matcore_core PRIVATE "${BR_REGRESSION_ROOT}/Plugins/Materials/tests") # TestLibraryText.h
set(_regression_matcore_targets Regression_matcore_core)

add_test(NAME Regression_matcore_F1_BakedSpaceTransform COMMAND Regression_matcore_core F1)
add_test(NAME Regression_matcore_F3_HandleDefaults COMMAND Regression_matcore_core F3)
add_test(NAME Regression_matcore_F5_FoldImageSpace COMMAND Regression_matcore_core F5)
add_test(NAME Regression_matcore_F7_WideForm COMMAND Regression_matcore_core F7)
set(_regression_matcore_tests Regression_matcore_F1_BakedSpaceTransform Regression_matcore_F3_HandleDefaults Regression_matcore_F5_FoldImageSpace
    Regression_matcore_F7_WideForm)

if(TARGET ORGMaterialsMtlx)
    get_property(_regression_matcore_args GLOBAL PROPERTY MATERIALS_MTLX_ARGS)
    add_executable(Regression_matcore_mtlx "${_regression_matcore_dir}/matcore_mtlx_tests.cpp")
    target_link_libraries(Regression_matcore_mtlx PRIVATE ORGMaterialsMtlx)
    list(APPEND _regression_matcore_targets Regression_matcore_mtlx)

    add_test(NAME Regression_matcore_F2a_DefinitionUsesItself COMMAND Regression_matcore_mtlx F2a ${_regression_matcore_args})
    add_test(NAME Regression_matcore_F2b_GraphReadsItself COMMAND Regression_matcore_mtlx F2b ${_regression_matcore_args})
    add_test(NAME Regression_matcore_F2c_DefinitionFoldsItself COMMAND Regression_matcore_mtlx F2c ${_regression_matcore_args})
    add_test(NAME Regression_matcore_F4_ShaderGraphWithoutOutputs COMMAND Regression_matcore_mtlx F4 ${_regression_matcore_args})
    add_test(NAME Regression_matcore_F6_UnitScaleText COMMAND Regression_matcore_mtlx F6 ${_regression_matcore_args})
    list(APPEND _regression_matcore_tests Regression_matcore_F2a_DefinitionUsesItself Regression_matcore_F2b_GraphReadsItself
        Regression_matcore_F2c_DefinitionFoldsItself Regression_matcore_F4_ShaderGraphWithoutOutputs Regression_matcore_F6_UnitScaleText)
endif()

foreach(_target ${_regression_matcore_targets})
    set_target_properties(${_target} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    target_compile_definitions(${_target} PRIVATE NOMINMAX)
    if(MSVC)
        target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc)
    endif()
endforeach()
set_tests_properties(${_regression_matcore_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
