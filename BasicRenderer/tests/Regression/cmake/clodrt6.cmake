# Tests of the 2026-12-26 review, round 6, area clodrt.
set(_regression_clodrt6_clod "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD")

# F1. Modelled on Regression_clodrt_streaming (clodrt.cmake there): a WARP device over the renderer library.
add_executable(Regression_clodrt6_asset_address_reuse "${_regression_clodrt6_clod}/tests/Regression/clodrt6_asset_address_reuse.cpp")
target_link_libraries(Regression_clodrt6_asset_address_reuse PRIVATE BasicRenderer ORGModuleServices::ORGModuleServices d3d12 dxgi)
target_include_directories(Regression_clodrt6_asset_address_reuse PRIVATE "${_regression_clodrt6_clod}/src/Runtime")
target_compile_features(Regression_clodrt6_asset_address_reuse PRIVATE cxx_std_23)
target_compile_definitions(Regression_clodrt6_asset_address_reuse PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
add_test(NAME Regression_clodrt6_F1 COMMAND Regression_clodrt6_asset_address_reuse)
set_tests_properties(Regression_clodrt6_F1 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
if(BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(Regression_clodrt6_F1 PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
# The renderer's DLLs.
set_tests_properties(Regression_clodrt6_F1 PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
