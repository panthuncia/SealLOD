# Tests of the 2026-12-26 review, round 8, area posters. Include from the end of the SARP root CMakeLists.txt.
# Modelled on BasicRenderer/BasicRenderer/tests/Regression/cmake/bruse7.cmake.
if(TARGET BasicRenderer)
    set(_regression8_posters_br "${BR_REGRESSION_ROOT}/BasicRenderer")

    function(_regression8_posters_test source test_name)
        add_executable(${test_name} "${_regression8_posters_br}/tests/Regression/${source}")
        target_link_libraries(${test_name} PRIVATE BasicRenderer)
        target_compile_features(${test_name} PRIVATE cxx_std_23)
        target_compile_definitions(${test_name} PRIVATE NOMINMAX)
        # Renderer-private headers: the library's own include directories. tests/Regression holds seq_renderer_settings.h.
        target_include_directories(${test_name} PRIVATE "${_regression8_posters_br}/src" "${_regression8_posters_br}/tests/Regression"
            $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
        add_test(NAME ${test_name} COMMAND ${test_name})
        set_tests_properties(${test_name} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 ENVIRONMENT "TRACY_ONLY_LOCALHOST=1")
        if(WIN32)
            if(BASICRENDERER_TEST_RUNTIME_DIR)
                set_tests_properties(${test_name} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
            else()
                set_tests_properties(${test_name} PROPERTIES
                    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
            endif()
        endif()
    endfunction()

    # GPU: creates a D3D12 device and small buffers, and dispatches nothing.
    _regression8_posters_test(posters8_material_table_failure.cpp Regression_posters8_F1_material_table_failure)

    # CPU only.
    _regression8_posters_test(posters8_second_set_camera.cpp Regression_posters8_F2_second_set_camera)
    _regression8_posters_test(posters8_module_state_failure.cpp Regression_posters8_D293_module_state_failure)
endif()
