# Round 3 of the 2026-12-26 review, area light (the life of lights). Modelled on tests/Regression/cmake/seq.cmake and bruse.cmake.
# GPU: the test creates a D3D12 device and buffers, and dispatches nothing.

set(_regression_light_br "${BR_REGRESSION_ROOT}/BasicRenderer")

add_executable(Regression_light_MovedLightReachesTable "${_regression_light_br}/tests/Regression/light_moved_light_reaches_table.cpp")
target_link_libraries(Regression_light_MovedLightReachesTable PRIVATE BasicRenderer)
target_compile_features(Regression_light_MovedLightReachesTable PRIVATE cxx_std_23)
target_compile_definitions(Regression_light_MovedLightReachesTable PRIVATE NOMINMAX)
# Renderer-private headers: the library's own include directories. tests/Regression holds seq_renderer_settings.h.
target_include_directories(Regression_light_MovedLightReachesTable PRIVATE "${_regression_light_br}/src" "${_regression_light_br}/tests/Regression"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)

add_test(NAME Regression_light_1_MovedLightReachesTable COMMAND Regression_light_MovedLightReachesTable)
set_tests_properties(Regression_light_1_MovedLightReachesTable PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32)
    set_tests_properties(Regression_light_1_MovedLightReachesTable PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_light_1_MovedLightReachesTable PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
endif()

# CPU: the values and names the renderer chooses for lights and environments, and the shade interface without a light grid.
add_executable(Regression_light_ValuesAndNames "${_regression_light_br}/tests/Regression/light_values_and_names.cpp")
target_link_libraries(Regression_light_ValuesAndNames PRIVATE BasicRenderer)
target_compile_features(Regression_light_ValuesAndNames PRIVATE cxx_std_23)
target_compile_definitions(Regression_light_ValuesAndNames PRIVATE NOMINMAX)
target_include_directories(Regression_light_ValuesAndNames PRIVATE "${_regression_light_br}/src"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)

add_test(NAME Regression_light_2_ValuesAndNames COMMAND Regression_light_ValuesAndNames)
set_tests_properties(Regression_light_2_ValuesAndNames PROPERTIES TIMEOUT 60)
if(WIN32)
    set_tests_properties(Regression_light_2_ValuesAndNames PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_light_2_ValuesAndNames PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
endif()
