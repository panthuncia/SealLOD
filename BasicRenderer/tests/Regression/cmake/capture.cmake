# GPU (WARP): the capture sites of the readback service across graph rebuilds.
if(WIN32 AND TARGET BasicRenderer)
    add_executable(Regression_capture_sites_across_rebuilds "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/capture_sites_across_rebuilds.cpp")
    target_compile_features(Regression_capture_sites_across_rebuilds PRIVATE cxx_std_23)
    target_compile_definitions(Regression_capture_sites_across_rebuilds PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_include_directories(Regression_capture_sites_across_rebuilds PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src"
        "${BR_REGRESSION_ROOT}/OpenRenderGraph/src/include")
    target_link_libraries(Regression_capture_sites_across_rebuilds PRIVATE BasicRenderer d3d12 dxgi)
    add_test(NAME Regression_capture_sites_across_rebuilds COMMAND Regression_capture_sites_across_rebuilds)
    set_tests_properties(Regression_capture_sites_across_rebuilds PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_capture_sites_across_rebuilds PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(Regression_capture_sites_across_rebuilds PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
    endif()
endif()
