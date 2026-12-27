# Scene synchronisation and the object manager. Modelled on tests/Regression/cmake/light.cmake.
# GPU: the test creates a D3D12 device and buffers, and dispatches nothing.
set(_regression_drows_scene_br "${BR_REGRESSION_ROOT}/BasicRenderer")

add_executable(Regression_d288_object_state_failure "${_regression_drows_scene_br}/tests/Regression/d288_object_state_failure.cpp")
target_link_libraries(Regression_d288_object_state_failure PRIVATE BasicRenderer)
target_compile_features(Regression_d288_object_state_failure PRIVATE cxx_std_23)
target_compile_definitions(Regression_d288_object_state_failure PRIVATE NOMINMAX)
# Renderer-private headers: the library's own include directories. tests/Regression holds seq_renderer_settings.h.
target_include_directories(Regression_d288_object_state_failure PRIVATE "${_regression_drows_scene_br}/src"
    "${_regression_drows_scene_br}/tests/Regression" $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)

add_test(NAME Regression_d288_object_state_failure COMMAND Regression_d288_object_state_failure)
set_tests_properties(Regression_d288_object_state_failure PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_d288_object_state_failure PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(Regression_d288_object_state_failure PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    endif()
endif()

# CPU only: no device is made.
add_executable(Regression_d158_moved_object_rows "${_regression_drows_scene_br}/tests/Regression/d158_moved_object_rows.cpp")
target_link_libraries(Regression_d158_moved_object_rows PRIVATE BasicRenderer)
target_compile_features(Regression_d158_moved_object_rows PRIVATE cxx_std_23)
target_compile_definitions(Regression_d158_moved_object_rows PRIVATE NOMINMAX)
target_include_directories(Regression_d158_moved_object_rows PRIVATE "${_regression_drows_scene_br}/src"
    "${_regression_drows_scene_br}/tests/Regression" $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)

add_test(NAME Regression_d158_moved_object_rows COMMAND Regression_d158_moved_object_rows)
set_tests_properties(Regression_d158_moved_object_rows PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_d158_moved_object_rows PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(Regression_d158_moved_object_rows PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    endif()
endif()
