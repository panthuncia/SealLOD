# Tests of the 2026-12-26 review, round 7, area clodbuild. Include after add_subdirectory(BasicRenderer), as the fragments in
# BasicRenderer/BasicRenderer/tests/Regression/cmake (modelled on clodrt6.cmake there).
set(_regression_clodbuild7_clod "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD")

# F1. The real builder, then the geometry store's check over a WARP device (no command list).
add_executable(Regression_clodbuild7_static_parts_upload "${_regression_clodbuild7_clod}/tests/Regression/clodbuild7_static_parts_upload.cpp")
target_link_libraries(Regression_clodbuild7_static_parts_upload PRIVATE BasicRenderer CLodBuildCore CLodCacheFormat ORGModuleServices::ORGModuleServices d3d12 dxgi)
target_include_directories(Regression_clodbuild7_static_parts_upload PRIVATE "${_regression_clodbuild7_clod}/include" "${_regression_clodbuild7_clod}/src/Runtime")
target_compile_features(Regression_clodbuild7_static_parts_upload PRIVATE cxx_std_23)
target_compile_definitions(Regression_clodbuild7_static_parts_upload PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
if(MSVC)
    target_compile_options(Regression_clodbuild7_static_parts_upload PRIVATE /Zc:preprocessor /EHsc /bigobj)
endif()
add_test(NAME Regression_clodbuild7_F1 COMMAND Regression_clodbuild7_static_parts_upload)
set_tests_properties(Regression_clodbuild7_F1 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
if(BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(Regression_clodbuild7_F1 PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
# The renderer's DLLs.
set_tests_properties(Regression_clodbuild7_F1 PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")

# F2. The cache and the disk streaming, CPU only. Runs itself for each step.
add_executable(Regression_clodbuild7_damaged_entry_is_rebuilt "${_regression_clodbuild7_clod}/tests/Regression/clodbuild7_damaged_entry_is_rebuilt.cpp")
target_link_libraries(Regression_clodbuild7_damaged_entry_is_rebuilt PRIVATE BasicRenderer ORGModuleServices::ORGModuleServices d3d12 dxgi)
target_include_directories(Regression_clodbuild7_damaged_entry_is_rebuilt PRIVATE "${_regression_clodbuild7_clod}/src/Runtime")
# F3. The real builder, in memory.
add_executable(Regression_clodbuild7_mixed_cluster "${_regression_clodbuild7_clod}/tests/Regression/clodbuild7_mixed_cluster.cpp")
target_link_libraries(Regression_clodbuild7_mixed_cluster PRIVATE CLodBuildCore CLodCacheFormat)
target_include_directories(Regression_clodbuild7_mixed_cluster PRIVATE "${_regression_clodbuild7_clod}/include")
add_test(NAME Regression_clodbuild7_F2 COMMAND Regression_clodbuild7_damaged_entry_is_rebuilt)
add_test(NAME Regression_clodbuild7_F3 COMMAND Regression_clodbuild7_mixed_cluster)
foreach(_name Regression_clodbuild7_damaged_entry_is_rebuilt Regression_clodbuild7_mixed_cluster)
    target_compile_features(${_name} PRIVATE cxx_std_23)
    target_compile_definitions(${_name} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(${_name} PRIVATE /Zc:preprocessor /EHsc /bigobj)
    endif()
endforeach()
foreach(_name Regression_clodbuild7_F2 Regression_clodbuild7_F3)
    set_tests_properties(${_name} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_name} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
endforeach()
