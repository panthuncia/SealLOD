# Review round 8, area orgexec (OpenRenderGraph, from declared passes to submitted lists). Modelled on
# BasicRenderer/tests/Regression/cmake/orggraph6.cmake (F1). No device.
set(_regression8_orgexec_org "${BR_REGRESSION_ROOT}/OpenRenderGraph")
set(_regression8_target Regression_orgexec8_F1_ContinuingMipAfterTakeover)
add_executable(${_regression8_target} "${_regression8_orgexec_org}/tests/Regression/orgexec8_ContinuingMipAfterTakeover.cpp")
target_compile_features(${_regression8_target} PRIVATE cxx_std_23)
target_compile_definitions(${_regression8_target} PRIVATE NOMINMAX)
target_include_directories(${_regression8_target} PRIVATE "${_regression8_orgexec_org}/include")
target_link_libraries(${_regression8_target} PRIVATE OpenRenderGraph)
if(COMMAND _org_provide_backend_runtime)
    _org_provide_backend_runtime(${_regression8_target})
endif()
add_test(NAME ${_regression8_target} COMMAND ${_regression8_target})
set_tests_properties(${_regression8_target} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
if(WIN32 AND BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(${_regression8_target} PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
