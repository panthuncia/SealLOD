# Review round 8, area light. Modelled on BasicRenderer/BasicRenderer/tests/Regression/cmake/light.cmake.
# GPU: the test creates a D3D12 device, buffers and two small cubemaps, and dispatches nothing.
set(_regression8_light_br "${BR_REGRESSION_ROOT}/BasicRenderer")
set(_regression8_light_target Regression_light8_F1_ReplacedEnvironment)

add_executable(${_regression8_light_target} "${_regression8_light_br}/tests/Regression/light8_replaced_environment_gpu.cpp")
target_link_libraries(${_regression8_light_target} PRIVATE BasicRenderer)
target_compile_features(${_regression8_light_target} PRIVATE cxx_std_23)
target_compile_definitions(${_regression8_light_target} PRIVATE NOMINMAX)
# Renderer-private headers: the library's own include directories. tests/Regression holds seq_renderer_settings.h.
target_include_directories(${_regression8_light_target} PRIVATE "${_regression8_light_br}/src" "${_regression8_light_br}/tests/Regression"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)

add_test(NAME ${_regression8_light_target} COMMAND ${_regression8_light_target})
set_tests_properties(${_regression8_light_target} PROPERTIES LABELS GPU SKIP_RETURN_CODE 77 TIMEOUT 30)
if(WIN32)
    set_tests_properties(${_regression8_light_target} PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_regression8_light_target} PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
endif()
