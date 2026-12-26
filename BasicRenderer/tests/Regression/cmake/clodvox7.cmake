# Tests of the 2026-12-26 review, round 7, area clodvox. Include after add_subdirectory(BasicRenderer), as the fragments in
# BasicRenderer/BasicRenderer/tests/Regression/cmake.
set(_regression_clodvox7_br "${BR_REGRESSION_ROOT}")
set(_regression_clodvox7_clod "${_regression_clodvox7_br}/Plugins/ClusterLOD")
if(BASICRENDERER_TEST_RUNTIME_DIR)
  set(_regression_clodvox7_dlls "${BASICRENDERER_TEST_RUNTIME_DIR}")
else()
  set(_regression_clodvox7_dlls "${BASICRENDERER_OUTPUT_ROOT}")
endif()

function(_regression_clodvox7_target target source)
  add_executable(${target} "${source}")
  target_compile_features(${target} PRIVATE cxx_std_23)
  target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
  if(MSVC)
    target_compile_options(${target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
  endif()
endfunction()

function(_regression_clodvox7_test test)
  add_test(NAME ${test} COMMAND ${ARGN})
  set_tests_properties(${test} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_regression_clodvox7_dlls}")
  if(BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(${test} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
  endif()
endfunction()

# F1: WARP. Modelled on _limits_args_test (limits.cmake there).
_regression_clodvox7_target(Regression_clodvox7_pixel_queue "${_regression_clodvox7_br}/BasicRenderer/tests/Regression/clodvox7_pixel_queue.cpp")
target_link_libraries(Regression_clodvox7_pixel_queue PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
target_include_directories(Regression_clodvox7_pixel_queue PRIVATE "${_regression_clodvox7_br}/BasicRenderer/tests" "${_regression_clodvox7_br}/BasicRenderer/include")
target_compile_definitions(Regression_clodvox7_pixel_queue PRIVATE
  "VOXEL_RASTER_SHADER=\"${_regression_clodvox7_clod}/shaders/voxelSoftwareRaster.hlsl\"")
_regression_clodvox7_test(Regression_clodvox7_F1 Regression_clodvox7_pixel_queue)
set_tests_properties(Regression_clodvox7_F1 PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")

# F2: CPU. Modelled on CLodEvalTests.
if(TARGET CLodEvalCore)
  _regression_clodvox7_target(Regression_clodvox7_build_key "${_regression_clodvox7_clod}/tests/Regression/clodvox7_build_key.cpp")
  target_link_libraries(Regression_clodvox7_build_key PRIVATE CLodEvalCore)
  target_compile_definitions(Regression_clodvox7_build_key PRIVATE _UNICODE UNICODE)
  _regression_clodvox7_test(Regression_clodvox7_F2 Regression_clodvox7_build_key)
endif()

# A1 and F3: CPU. Runs the cache tool itself, on a cube.
if(TARGET CLodCacheTool)
  _regression_clodvox7_test(Regression_clodvox7_A1 "${CMAKE_COMMAND}" "-DTOOL=$<TARGET_FILE:CLodCacheTool>" "-DASSET=${_regression_clodvox7_br}/Scripting/Scenarios/assets/cube.glb"
    "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/clodvox7_cache_tool_inputs" -P "${_regression_clodvox7_clod}/tests/Regression/clodvox7_cache_tool_inputs.cmake")
endif()
