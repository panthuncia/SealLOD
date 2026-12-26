# Tests of rows D239, D254 and D260 of the defects table (CLod).
set(_drows_clod "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD")
if(BASICRENDERER_TEST_RUNTIME_DIR)
  set(_drows_clod_dlls "${BASICRENDERER_TEST_RUNTIME_DIR}")
else()
  set(_drows_clod_dlls "${BASICRENDERER_OUTPUT_ROOT}")
endif()
set(_drows_clod_tests)

# The hierarchy builder alone. As Regression_clodbuild6_findings (clodbuild6.cmake).
if(TARGET CLodBuildCore AND TARGET CLodCacheFormat)
  foreach(_name d239_static_parts_flag d260_assembly_instances_reachable)
    add_executable(Regression_${_name} "${_drows_clod}/tests/Regression/${_name}.cpp")
    target_compile_features(Regression_${_name} PRIVATE cxx_std_23)
    target_compile_definitions(Regression_${_name} PRIVATE NOMINMAX _UNICODE UNICODE)
    if(MSVC)
      target_compile_options(Regression_${_name} PRIVATE /Zc:preprocessor /EHsc /bigobj)
    endif()
    target_include_directories(Regression_${_name} PRIVATE "${_drows_clod}/include")
    target_link_libraries(Regression_${_name} PRIVATE CLodBuildCore CLodCacheFormat)
    list(APPEND _drows_clod_tests Regression_${_name})
  endforeach()
endif()

# CLod's disk streaming over a cache file. As Regression_clodrt6_asset_address_reuse (clodrt6.cmake), without a device.
add_executable(Regression_d254_damaged_page_is_refused "${_drows_clod}/tests/Regression/d254_damaged_page_is_refused.cpp")
target_link_libraries(Regression_d254_damaged_page_is_refused PRIVATE BasicRenderer ORGModuleServices::ORGModuleServices d3d12 dxgi)
target_include_directories(Regression_d254_damaged_page_is_refused PRIVATE "${_drows_clod}/src/Runtime")
target_compile_features(Regression_d254_damaged_page_is_refused PRIVATE cxx_std_23)
target_compile_definitions(Regression_d254_damaged_page_is_refused PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
list(APPEND _drows_clod_tests Regression_d254_damaged_page_is_refused)

foreach(_name IN LISTS _drows_clod_tests)
  add_test(NAME ${_name} COMMAND ${_name})
  set_tests_properties(${_name} PROPERTIES
    SKIP_RETURN_CODE 77
    TIMEOUT 30
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_drows_clod_dlls}")
  if(BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(${_name} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
  endif()
endforeach()
