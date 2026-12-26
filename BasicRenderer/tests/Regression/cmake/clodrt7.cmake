# Tests of the 2026-12-26 review, round 7, area clodrt. Include from the SARP root CMakeLists.txt after add_subdirectory(BasicRenderer), with the
# renderer host enabled and Windows as the target, as the fragments in BasicRenderer/BasicRenderer/tests/Regression/cmake.
set(_regression_clodrt7_clod "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD")

# F1. As Regression_clodrt6_asset_address_reuse (clodrt6.cmake), a WARP device over the renderer library, with the hierarchy builder.
add_executable(Regression_clodrt7_static_parts_mesh_check "${_regression_clodrt7_clod}/tests/Regression/clodrt7_static_parts_mesh_check.cpp")
target_link_libraries(Regression_clodrt7_static_parts_mesh_check PRIVATE BasicRenderer ORGModuleServices::ORGModuleServices d3d12 dxgi)
if(TARGET CLodBuildCore)
    target_link_libraries(Regression_clodrt7_static_parts_mesh_check PRIVATE CLodBuildCore)
endif()
target_include_directories(Regression_clodrt7_static_parts_mesh_check PRIVATE "${_regression_clodrt7_clod}/src/Runtime")
target_compile_features(Regression_clodrt7_static_parts_mesh_check PRIVATE cxx_std_23)
target_compile_definitions(Regression_clodrt7_static_parts_mesh_check PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
add_test(NAME Regression_clodrt7_F1 COMMAND Regression_clodrt7_static_parts_mesh_check)
set_tests_properties(Regression_clodrt7_F1 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
if(BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(Regression_clodrt7_F1 PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
set_tests_properties(Regression_clodrt7_F1 PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")

# F2. The same setup, without the builder.
add_executable(Regression_clodrt7_refused_asset_template "${_regression_clodrt7_clod}/tests/Regression/clodrt7_refused_asset_template.cpp")
target_link_libraries(Regression_clodrt7_refused_asset_template PRIVATE BasicRenderer ORGModuleServices::ORGModuleServices d3d12 dxgi)
target_include_directories(Regression_clodrt7_refused_asset_template PRIVATE "${_regression_clodrt7_clod}/src/Runtime")
target_compile_features(Regression_clodrt7_refused_asset_template PRIVATE cxx_std_23)
target_compile_definitions(Regression_clodrt7_refused_asset_template PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
add_test(NAME Regression_clodrt7_F2 COMMAND Regression_clodrt7_refused_asset_template)
set_tests_properties(Regression_clodrt7_F2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
if(BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(Regression_clodrt7_F2 PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
set_tests_properties(Regression_clodrt7_F2 PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
