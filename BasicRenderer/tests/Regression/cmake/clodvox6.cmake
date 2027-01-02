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

# F1, F4, F5, CutOut, PageRoom, Thinning, ClosedWalls, LooseLeaves, CutOutWall, Placed, Threads, CellLimit, PlacesOnce, CoarseLevels, NoneMissed, OldVoxels: CPU. Modelled on Regression_clodbuild_findings (clodbuild.cmake there).
if(TARGET CLodBuildCore AND TARGET CLodCacheFormat)
  _regression_clodvox6_target(Regression_clodvox6_findings "${_regression_clodvox6_clod}/tests/Regression/clodvox6_findings.cpp")
  target_link_libraries(Regression_clodvox6_findings PRIVATE CLodBuildCore CLodCacheFormat)
  target_compile_definitions(Regression_clodvox6_findings PRIVATE _UNICODE UNICODE)
  target_include_directories(Regression_clodvox6_findings PRIVATE "${_regression_clodvox6_clod}/include" "${_regression_clodvox6_clod}/src")
  foreach(_finding F1 F4 F5 CutOut PageRoom Thinning ClosedWalls LooseLeaves CutOutWall Placed Threads CellLimit PlacesOnce CoarseLevels NoneMissed OldVoxels)
    _regression_clodvox6_test(Regression_clodvox6_${_finding} Regression_clodvox6_findings ${_finding})
  endforeach()
  set_tests_properties(Regression_clodvox6_CoarseLevels PROPERTIES TIMEOUT 150) # regions are traced, and not estimated, before they are refused
endif()

# F6: CPU. Modelled on CLodEvalTests (BasicRenderer/CLodCore/CMakeLists.txt).
if(TARGET CLodEvalCore)
  _regression_clodvox6_target(Regression_clodvox6_compare_missing "${_regression_clodvox6_clod}/tests/Regression/clodvox6_compare_missing.cpp")
  target_link_libraries(Regression_clodvox6_compare_missing PRIVATE CLodEvalCore)
  target_compile_definitions(Regression_clodvox6_compare_missing PRIVATE _UNICODE UNICODE)
  _regression_clodvox6_test(Regression_clodvox6_F6 Regression_clodvox6_compare_missing)
endif()
