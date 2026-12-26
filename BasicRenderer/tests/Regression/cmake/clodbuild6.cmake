# Tests of the 2026-12-26 review, round 6, area clodbuild. CPU only.
set(_regression_clodbuild6_clod "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD")

if(TARGET CLodBuildCore AND TARGET CLodCacheFormat)
  add_executable(Regression_clodbuild6_findings "${_regression_clodbuild6_clod}/tests/Regression/clodbuild6_findings.cpp")
  target_compile_features(Regression_clodbuild6_findings PRIVATE cxx_std_23)
  target_compile_definitions(Regression_clodbuild6_findings PRIVATE NOMINMAX _UNICODE UNICODE)
  if(MSVC)
    target_compile_options(Regression_clodbuild6_findings PRIVATE /Zc:preprocessor /EHsc /bigobj)
  endif()
  target_include_directories(Regression_clodbuild6_findings PRIVATE "${_regression_clodbuild6_clod}/include")
  target_link_libraries(Regression_clodbuild6_findings PRIVATE CLodBuildCore CLodCacheFormat)

  if(BASICRENDERER_TEST_RUNTIME_DIR)
    set(_regression_clodbuild6_dlls "${BASICRENDERER_TEST_RUNTIME_DIR}")
  else()
    set(_regression_clodbuild6_dlls "${BASICRENDERER_OUTPUT_ROOT}")
  endif()
  foreach(_finding overflow-nodes assembly-refined-groups assembly-group-limit)
    add_test(NAME Regression_clodbuild6_${_finding} COMMAND Regression_clodbuild6_findings ${_finding})
    set_tests_properties(Regression_clodbuild6_${_finding} PROPERTIES
      SKIP_RETURN_CODE 77
      TIMEOUT 30
      ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_regression_clodbuild6_dlls}")
    if(BASICRENDERER_TEST_RUNTIME_DIR)
      set_tests_properties(Regression_clodbuild6_${_finding} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
  endforeach()
endif()
