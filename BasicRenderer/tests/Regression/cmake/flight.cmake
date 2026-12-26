# Round 3 of the 2026-12-26 review, area flight (a camera flying through a streamed world, a cut, a resize).
# Modelled on BasicRenderer/BasicRenderer/tests/Regression/cmake/bruse.cmake (Regression_bruse_FsrHistoryReset).

set(_regression_flight_dir "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression")
set(_regression_flight_shared "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression") # bruse_test_support.h, bruse_FakeFfxModule.cpp

add_executable(Regression_flight_upscaler_camera_cut "${_regression_flight_dir}/flight_upscaler_camera_cut.cpp")
target_link_libraries(Regression_flight_upscaler_camera_cut PRIVATE BasicRenderer)
target_compile_features(Regression_flight_upscaler_camera_cut PRIVATE cxx_std_23)
target_compile_definitions(Regression_flight_upscaler_camera_cut PRIVATE NOMINMAX)
# Renderer-private headers: the library's own include directories.
target_include_directories(Regression_flight_upscaler_camera_cut PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src"
    "${_regression_flight_shared}" $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
if(TARGET Streamline::headers)
    target_link_libraries(Regression_flight_upscaler_camera_cut PRIVATE Streamline::headers)
endif()

# The fake FidelityFX module, beside the test in a folder of its own: no other program may load it.
add_library(Regression_flight_FakeFfxModule SHARED "${_regression_flight_shared}/bruse_FakeFfxModule.cpp")
target_include_directories(Regression_flight_FakeFfxModule PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/include")
target_compile_features(Regression_flight_FakeFfxModule PRIVATE cxx_std_20)
set_target_properties(Regression_flight_FakeFfxModule PROPERTIES OUTPUT_NAME amd_fidelityfx_dx12 PREFIX ""
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/regression_flight_fsr/lib")
set_target_properties(Regression_flight_FakeFfxModule Regression_flight_upscaler_camera_cut PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/regression_flight_fsr/$<CONFIG>")
add_dependencies(Regression_flight_upscaler_camera_cut Regression_flight_FakeFfxModule)

add_test(NAME Regression_flight_2_UpscalerCameraCut COMMAND Regression_flight_upscaler_camera_cut) # GPU: a device, nothing submitted
set_tests_properties(Regression_flight_2_UpscalerCameraCut PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_flight_2_UpscalerCameraCut PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
    # The renderer's DLLs, and the vcpkg DLLs beside the other tests, since this program has a folder of its own.
    set_tests_properties(Regression_flight_2_UpscalerCameraCut PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT};PATH=path_list_prepend:${CMAKE_BINARY_DIR}/RelWithDebInfo")
endif()

add_executable(Regression_flight_camera_history "${_regression_flight_dir}/flight_camera_history.cpp")
target_link_libraries(Regression_flight_camera_history PRIVATE BasicRenderer)
target_compile_features(Regression_flight_camera_history PRIVATE cxx_std_23)
target_compile_definitions(Regression_flight_camera_history PRIVATE NOMINMAX)
target_include_directories(Regression_flight_camera_history PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
add_test(NAME Regression_flight_1_ZoomKeepsPreviousProjection COMMAND Regression_flight_camera_history) # CPU
set_tests_properties(Regression_flight_1_ZoomKeepsPreviousProjection PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32)
    set_tests_properties(Regression_flight_1_ZoomKeepsPreviousProjection PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
endif()
