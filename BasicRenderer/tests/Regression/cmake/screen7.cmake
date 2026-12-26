# Tests of the 2026-12-26 review, round 7, area screen. Include from the SARP root list file after add_subdirectory(BasicRenderer).
set(_screen7_br "${BR_REGRESSION_ROOT}/BasicRenderer")

function(_screen7_register target case)
    add_test(NAME ${case} COMMAND ${target})
    set_tests_properties(${case} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    if(WIN32)
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${case} PROPERTIES
                WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${case} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
        endif()
    endif()
endfunction()

# Creates a D3D12 device for the object buffers; no GPU work.
add_executable(Regression_screen7_wind_phase_of_parts "${_screen7_br}/tests/Regression/screen7_wind_phase_of_parts.cpp")
target_link_libraries(Regression_screen7_wind_phase_of_parts PRIVATE BasicRenderer)
target_compile_features(Regression_screen7_wind_phase_of_parts PRIVATE cxx_std_23)
target_compile_definitions(Regression_screen7_wind_phase_of_parts PRIVATE NOMINMAX)
target_include_directories(Regression_screen7_wind_phase_of_parts PRIVATE "${_screen7_br}/src" "${_screen7_br}/tests/Regression"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
_screen7_register(Regression_screen7_wind_phase_of_parts Regression_screen7_1_wind_phase_of_parts)
set_tests_properties(Regression_screen7_1_wind_phase_of_parts PROPERTIES ENVIRONMENT "TRACY_ONLY_LOCALHOST=1")

# GPU, WARP by default.
if(WIN32)
    add_executable(Regression_screen7_subsurface_history_zero "${_screen7_br}/tests/Regression/screen7_subsurface_history_zero_gpu.cpp")
    target_link_libraries(Regression_screen7_subsurface_history_zero PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_screen7_subsurface_history_zero PRIVATE "${_screen7_br}/tests/Regression" "${_screen7_br}/tests"
        "${_screen7_br}/include")
    target_compile_features(Regression_screen7_subsurface_history_zero PRIVATE cxx_std_23)
    target_compile_definitions(Regression_screen7_subsurface_history_zero PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "RT_SUBSURFACE_RESOLVE_SHADER=\"${_screen7_br}/shaders/Lighting/rayTracedSubsurfaceResolve.hlsl\"")
    _screen7_register(Regression_screen7_subsurface_history_zero Regression_screen7_2_subsurface_history_zero)
    set_tests_properties(Regression_screen7_2_subsurface_history_zero PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
endif()
