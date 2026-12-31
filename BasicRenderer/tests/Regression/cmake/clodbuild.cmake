# Regression tests of the 2026-12-26 review, area clodbuild. The module's existing tests are declared in BasicRenderer/BasicRenderer/CMakeLists.txt
# (MergeHierarchyTests, CLodCacheFormatTests: targets near line 1016, add_test near 2267, run environment near 2317) and in
# BasicRenderer/CLodCore/CMakeLists.txt (CLodEvalTests). Include this file after add_subdirectory(BasicRenderer).
set(_regression_clodbuild_dir "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD/tests/Regression")

function(_regression_clodbuild_properties test_name)
  if(BASICRENDERER_TEST_RUNTIME_DIR)
    set(_dlls "${BASICRENDERER_TEST_RUNTIME_DIR}")
    set_tests_properties(${test_name} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
  else()
    set(_dlls "${BASICRENDERER_OUTPUT_ROOT}")
  endif()
  set_tests_properties(${test_name} PROPERTIES
    SKIP_RETURN_CODE 77
    TIMEOUT 60
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_dlls}")
endfunction()

function(_regression_clodbuild_target target source)
  add_executable(${target} "${source}")
  target_compile_features(${target} PRIVATE cxx_std_23)
  target_compile_definitions(${target} PRIVATE NOMINMAX _UNICODE UNICODE)
  if(MSVC)
    target_compile_options(${target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
  endif()
endfunction()

if(TARGET CLodBuildCore AND TARGET CLodCacheFormat)
  _regression_clodbuild_target(Regression_clodbuild_findings "${_regression_clodbuild_dir}/clodbuild_findings.cpp")
  target_link_libraries(Regression_clodbuild_findings PRIVATE CLodBuildCore CLodCacheFormat)
  target_include_directories(Regression_clodbuild_findings PRIVATE "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD/include")
  foreach(_finding assembly-bounds corrupt-replaced stale-skeleton tangent-uv merge-mirror merge-cutout merge-thinned merge-thinned-cutout merge-thinned-edges merge-thinned-surface merge-thinned-surface-cutout shared-borders several-parents voxel-wrap corrupt-count
      piecewise-surface)
    add_test(NAME Regression_clodbuild_${_finding} COMMAND Regression_clodbuild_findings ${_finding})
    _regression_clodbuild_properties(Regression_clodbuild_${_finding})
  endforeach()
endif()

# Links the renderer: the USD extractor forms the cache identity under test.
if(TARGET BasicRenderer)
  _regression_clodbuild_target(Regression_clodbuild_usd_source_change "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/clodbuild_usd_source_change.cpp")
  target_link_libraries(Regression_clodbuild_usd_source_change PRIVATE BasicRenderer)
  target_include_directories(Regression_clodbuild_usd_source_change PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src")
  add_test(NAME Regression_clodbuild_usd-source-change COMMAND Regression_clodbuild_usd_source_change)
  _regression_clodbuild_properties(Regression_clodbuild_usd-source-change)
endif()
# USD's plugin descriptions.
set_property(TEST Regression_clodbuild_usd-source-change APPEND PROPERTY ENVIRONMENT
    "PXR_PLUGINPATH_NAME=${BASICRENDERER_OUTPUT_ROOT}/usd")
