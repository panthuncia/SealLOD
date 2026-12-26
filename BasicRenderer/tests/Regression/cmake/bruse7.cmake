# Tests of the 2026-12-26 review, round 7, area bruse. Include from the end of the SARP root CMakeLists.txt.
# Modelled on BasicRenderer/BasicRenderer/tests/Regression/cmake/drows_scene.cmake.
if(TARGET BasicRenderer)
    set(_regression_bruse7_br "${BR_REGRESSION_ROOT}/BasicRenderer")

    function(_regression_bruse7_test target source test_name)
        add_executable(${target} "${_regression_bruse7_br}/tests/Regression/${source}")
        target_link_libraries(${target} PRIVATE BasicRenderer)
        target_compile_features(${target} PRIVATE cxx_std_23)
        target_compile_definitions(${target} PRIVATE NOMINMAX)
        # Renderer-private headers: the library's own include directories. tests/Regression holds seq_renderer_settings.h.
        target_include_directories(${target} PRIVATE "${_regression_bruse7_br}/src" "${_regression_bruse7_br}/tests/Regression"
            $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
        add_test(NAME ${test_name} COMMAND ${target})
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

    # GPU: creates a D3D12 device and buffers, and dispatches nothing.
    _regression_bruse7_test(Regression_bruse7_geometry_state_failure bruse7_geometry_state_failure.cpp Regression_bruse7_F1_geometry_state_failure)

    # CPU only; writes a few bytes to a temporary folder.
    _regression_bruse7_test(Regression_bruse7_environment_caches_two_folders bruse7_environment_caches_two_folders.cpp
        Regression_bruse7_H1_environment_caches_two_folders)

    # CPU only.
    _regression_bruse7_test(Regression_bruse7_path_tracing_without_structures bruse7_path_tracing_without_structures.cpp
        Regression_bruse7_F2_path_tracing_without_structures)
endif()
