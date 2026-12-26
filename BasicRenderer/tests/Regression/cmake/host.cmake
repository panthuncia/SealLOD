# Round 3 of the 2026-12-26 review, area host (another host's use of the packages). CPU only: no device is made.
# Modelled on tests/Regression/cmake/clodrt.cmake, clodbuild.cmake and oms.cmake.

set(_regression_host_clod "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD/tests/Regression")
set(_regression_host_oms "${BR_REGRESSION_ROOT}/ORGModuleServices/tests/Regression")
set(_regression_host_tests)

function(_regression_host_program name source)
    add_executable(Regression_host_${name} "${source}")
    target_compile_features(Regression_host_${name} PRIVATE cxx_std_23)
    target_compile_definitions(Regression_host_${name} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(Regression_host_${name} PRIVATE ${ARGN})
endfunction()

if(TARGET BasicRenderer)
    # CLod's runtime comes with the renderer library, as for Regression_clodrt_streaming.
    _regression_host_program(restart_pipelines "${_regression_host_clod}/host_restart_pipelines_test.cpp"
        BasicRenderer ORGModuleServices::ORGModuleServices)
    add_test(NAME Regression_host_restart_pipelines COMMAND Regression_host_restart_pipelines)
    list(APPEND _regression_host_tests Regression_host_restart_pipelines)
endif()

if(TARGET CLodCacheFormat)
    _regression_host_program(cache_folder "${_regression_host_clod}/host_cache_folder_test.cpp" CLodCacheFormat)
    add_test(NAME Regression_host_cache_folder COMMAND Regression_host_cache_folder)
    list(APPEND _regression_host_tests Regression_host_cache_folder)
endif()

_regression_host_program(shader_folder "${_regression_host_oms}/host_shader_folder_test.cpp" ORGModuleServices::ORGModuleServices)
if(TARGET BasicRHI::StreamlineStubs)
    target_link_libraries(Regression_host_shader_folder PRIVATE BasicRHI::StreamlineStubs)
endif()
find_library(REGRESSION_HOST_PIX_RUNTIME NAMES WinPixEventRuntime HINTS "${BR_REGRESSION_ROOT}/BasicRenderer")
if(REGRESSION_HOST_PIX_RUNTIME)
    target_link_libraries(Regression_host_shader_folder PRIVATE "${REGRESSION_HOST_PIX_RUNTIME}")
endif()
foreach(_regression_case accented unrepresentable)
    add_test(NAME Regression_host_shader_folder_${_regression_case} COMMAND Regression_host_shader_folder ${_regression_case})
    list(APPEND _regression_host_tests Regression_host_shader_folder_${_regression_case})
endforeach()

set_tests_properties(${_regression_host_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(BASICRENDERER_TEST_RUNTIME_DIR)
    # dxcompiler.dll, dxil.dll and the renderer's DLLs.
    set_tests_properties(${_regression_host_tests} PROPERTIES
        WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
else()
    set_tests_properties(${_regression_host_tests} PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
endif()
