# Shadow map invalidation for static placements that arrive or leave. The GPU test is modelled on Regression_vsm7_invalidate_wrap_seam
# (vsm7.cmake), the others on Regression_vsm_RemovedCaster (vsm.cmake) and Regression_screen7_wind_phase_of_parts (screen7.cmake).
set(_regression_d281_br "${BR_REGRESSION_ROOT}/BasicRenderer")

function(_regression_d281_runtime test)
    if(WIN32)
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${test} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${test} PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer") # BASICRENDERER_OUTPUT_ROOT there
        endif()
    endif()
endfunction()

add_executable(Regression_d281_static_casters "${_regression_d281_br}/tests/Regression/d281_static_casters.cpp")
target_link_libraries(Regression_d281_static_casters PRIVATE BasicRenderer)
target_include_directories(Regression_d281_static_casters PRIVATE "${_regression_d281_br}/src")
if(MSVC)
    target_compile_options(Regression_d281_static_casters PRIVATE /std:c++latest)
else()
    set_target_properties(Regression_d281_static_casters PROPERTIES CXX_STANDARD 26 CXX_STANDARD_REQUIRED ON)
endif()
add_test(NAME Regression_d281_static_casters COMMAND Regression_d281_static_casters)
set_tests_properties(Regression_d281_static_casters PROPERTIES TIMEOUT 30)
_regression_d281_runtime(Regression_d281_static_casters)

# Creates a D3D12 device for the object buffers; no GPU work.
add_executable(Regression_d281_static_shadow_reports "${_regression_d281_br}/tests/Regression/d281_static_shadow_reports.cpp")
target_link_libraries(Regression_d281_static_shadow_reports PRIVATE BasicRenderer)
target_compile_features(Regression_d281_static_shadow_reports PRIVATE cxx_std_23)
target_compile_definitions(Regression_d281_static_shadow_reports PRIVATE NOMINMAX)
target_include_directories(Regression_d281_static_shadow_reports PRIVATE "${_regression_d281_br}/src" "${_regression_d281_br}/tests/Regression"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
add_test(NAME Regression_d281_static_shadow_reports COMMAND Regression_d281_static_shadow_reports)
set_tests_properties(Regression_d281_static_shadow_reports PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 ENVIRONMENT "TRACY_ONLY_LOCALHOST=1")
_regression_d281_runtime(Regression_d281_static_shadow_reports)

if(WIN32)
    set(_regression_d281_module "${BR_REGRESSION_ROOT}/Plugins/VirtualShadows")
    set(_regression_d281_output "${CMAKE_BINARY_DIR}/BasicRenderer")
    add_executable(Regression_d281_static_bounds "${_regression_d281_br}/tests/Regression/d281_static_bounds_gpu.cpp")
    target_link_libraries(Regression_d281_static_bounds PRIVATE ORGVirtualShadows::Core Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_d281_static_bounds PRIVATE "${_regression_d281_br}/tests" "${_regression_d281_br}/include"
        "${_regression_d281_br}/src")
    target_compile_features(Regression_d281_static_bounds PRIVATE cxx_std_23)
    target_compile_definitions(Regression_d281_static_bounds PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "VSM_TEST_SHADER=L\"${_regression_d281_br}/tests/Regression/d281_static_bounds_test.hlsl\""
        "VSM_TEST_STUB_DIR=L\"${_regression_d281_module}/tests/Regression/vsm_host_stub\""
        "GPU_TEST_INCLUDE_DIR=L\"${_regression_d281_output}\""
        "MODULE_ABI_INCLUDE_DIR=L\"${_regression_d281_output}/VsmShaders\"")
    # It compiles the staged VsmShaders/, which building BasicRenderer copies.
    add_dependencies(Regression_d281_static_bounds BasicRenderer)
    add_test(NAME Regression_d281_static_bounds COMMAND Regression_d281_static_bounds)
    set_tests_properties(Regression_d281_static_bounds PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1"
        SKIP_RETURN_CODE 77 TIMEOUT 60)
    _regression_d281_runtime(Regression_d281_static_bounds)
endif()
