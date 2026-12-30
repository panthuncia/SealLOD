# Tests of the 2026-12-26 review, round 6, area clodvox.
set(_regression_clodvox6_br "${BR_REGRESSION_ROOT}")
set(_regression_clodvox6_clod "${_regression_clodvox6_br}/Plugins/ClusterLOD")
if(BASICRENDERER_TEST_RUNTIME_DIR)
  set(_regression_clodvox6_dlls "${BASICRENDERER_TEST_RUNTIME_DIR}")
else()
  set(_regression_clodvox6_dlls "${BASICRENDERER_OUTPUT_ROOT}")
endif()

function(_regression_clodvox6_target target source)
  add_executable(${target} "${source}")
  target_compile_features(${target} PRIVATE cxx_std_23)
  target_compile_definitions(${target} PRIVATE NOMINMAX)
  if(MSVC)
    target_compile_options(${target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
  endif()
endfunction()

function(_regression_clodvox6_test test)
  add_test(NAME ${test} COMMAND ${ARGN})
  set_tests_properties(${test} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_regression_clodvox6_dlls}")
  if(BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(${test} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
  endif()
endfunction()

# F1, F4, F5, CutOut: CPU. Modelled on Regression_clodbuild_findings (clodbuild.cmake there).
if(TARGET CLodBuildCore AND TARGET CLodCacheFormat)
  _regression_clodvox6_target(Regression_clodvox6_findings "${_regression_clodvox6_clod}/tests/Regression/clodvox6_findings.cpp")
  target_link_libraries(Regression_clodvox6_findings PRIVATE CLodBuildCore CLodCacheFormat)
  target_compile_definitions(Regression_clodvox6_findings PRIVATE _UNICODE UNICODE)
  target_include_directories(Regression_clodvox6_findings PRIVATE "${_regression_clodvox6_clod}/include")
  foreach(_finding F1 F4 F5 CutOut)
    _regression_clodvox6_test(Regression_clodvox6_${_finding} Regression_clodvox6_findings ${_finding})
  endforeach()
endif()

# F6: CPU. Modelled on CLodEvalTests (BasicRenderer/CLodCore/CMakeLists.txt).
if(TARGET CLodEvalCore)
  _regression_clodvox6_target(Regression_clodvox6_compare_missing "${_regression_clodvox6_clod}/tests/Regression/clodvox6_compare_missing.cpp")
  target_link_libraries(Regression_clodvox6_compare_missing PRIVATE CLodEvalCore)
  target_compile_definitions(Regression_clodvox6_compare_missing PRIVATE _UNICODE UNICODE)
  _regression_clodvox6_test(Regression_clodvox6_F6 Regression_clodvox6_compare_missing)
endif()

# F2, F3: WARP. Modelled on _limits_args_test (limits.cmake there).
_regression_clodvox6_target(Regression_clodvox6_voxel_raster_bounds "${_regression_clodvox6_br}/BasicRenderer/tests/Regression/clodvox6_voxel_raster_bounds.cpp")
target_link_libraries(Regression_clodvox6_voxel_raster_bounds PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
target_include_directories(Regression_clodvox6_voxel_raster_bounds PRIVATE "${_regression_clodvox6_br}/BasicRenderer/tests" "${_regression_clodvox6_br}/BasicRenderer/include")
target_compile_definitions(Regression_clodvox6_voxel_raster_bounds PRIVATE WIN32_LEAN_AND_MEAN
  "VOXEL_RASTER_SHADER=\"${_regression_clodvox6_clod}/shaders/voxelSoftwareRaster.hlsl\""
  "CLOD_SCENE_TYPES=\"${_regression_clodvox6_clod}/shaders/include/clodSceneTypes.hlsli\""
  "CLOD_RASTER_TYPES=\"${_regression_clodvox6_clod}/shaders/include/clodRasterTypes.hlsli\"")
foreach(_finding F2 F3)
  _regression_clodvox6_test(Regression_clodvox6_${_finding} Regression_clodvox6_voxel_raster_bounds ${_finding})
  set_tests_properties(Regression_clodvox6_${_finding} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
endforeach()
