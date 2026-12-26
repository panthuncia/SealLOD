# Tests of the 2026-12-26 review, round 2, area layout (C++ and HLSL agreement). Include as the round 1 fragments
# (BasicRenderer/BasicRenderer/tests/Regression/cmake); modelled on bruse.cmake there and on round2/limits.cmake.
set(_layout_br "${BR_REGRESSION_ROOT}")
set(_layout_tests "${_layout_br}/BasicRenderer/tests/Regression")

# These two include renderer-private headers: they take the library's own include directories.
foreach(_test fsr_jitter exposure_range)
    add_executable(Regression_layout_${_test} "${_layout_tests}/layout_${_test}_test.cpp")
    target_link_libraries(Regression_layout_${_test} PRIVATE BasicRenderer)
    target_compile_features(Regression_layout_${_test} PRIVATE cxx_std_23)
    target_compile_definitions(Regression_layout_${_test} PRIVATE NOMINMAX)
    target_include_directories(Regression_layout_${_test} PRIVATE "${_layout_br}/BasicRenderer/src"
        $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
endforeach()
target_link_libraries(Regression_layout_exposure_range PRIVATE ORGCORTAO::CORTAO ORGMaterials::Org)
if(TARGET Streamline::headers)
    target_link_libraries(Regression_layout_fsr_jitter PRIVATE Streamline::headers)
endif()

# The fake FidelityFX module, beside the FSR test in a folder of its own: no other program may load it.
add_library(Regression_layout_fake_ffx_module SHARED "${_layout_tests}/layout_fake_ffx_module.cpp")
target_include_directories(Regression_layout_fake_ffx_module PRIVATE "${_layout_br}/BasicRenderer/include")
target_compile_features(Regression_layout_fake_ffx_module PRIVATE cxx_std_20)
set_target_properties(Regression_layout_fake_ffx_module PROPERTIES OUTPUT_NAME amd_fidelityfx_dx12 PREFIX ""
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/regression_layout_fsr/lib")
set_target_properties(Regression_layout_fake_ffx_module Regression_layout_fsr_jitter PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/regression_layout_fsr/$<CONFIG>")
add_dependencies(Regression_layout_fsr_jitter Regression_layout_fake_ffx_module)

add_executable(Regression_layout_srgb_mips "${_layout_tests}/layout_srgb_mips_gpu_test.cpp")
target_link_libraries(Regression_layout_srgb_mips PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
target_include_directories(Regression_layout_srgb_mips PRIVATE "${_layout_br}/BasicRenderer/tests" "${_layout_br}/BasicRenderer/include")
target_compile_features(Regression_layout_srgb_mips PRIVATE cxx_std_23)
target_compile_definitions(Regression_layout_srgb_mips PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    "MIPMAPPING_SHADER=\"${_layout_br}/BasicRenderer/shaders/Utilities/mipmapping.hlsl\""
    "BR_SHADERS_DIR=L\"${_layout_br}/BasicRenderer/shaders\"")

add_test(NAME Regression_layout_1 COMMAND Regression_layout_fsr_jitter)      # GPU: a device, nothing submitted
add_test(NAME Regression_layout_2 COMMAND Regression_layout_exposure_range)  # CPU
add_test(NAME Regression_layout_3 COMMAND Regression_layout_srgb_mips)       # GPU, WARP by default
set(_layout_cases Regression_layout_1 Regression_layout_2 Regression_layout_3)
set_tests_properties(${_layout_cases} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
set_tests_properties(Regression_layout_3 PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
if(WIN32)
    # The renderer's DLLs and dxcompiler.dll.
    set_tests_properties(${_layout_cases} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_layout_cases} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
endif()
# The vcpkg DLLs beside the other tests, since this program has a folder of its own.
set_tests_properties(Regression_layout_1 PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT};PATH=path_list_prepend:${CMAKE_BINARY_DIR}/RelWithDebInfo")
