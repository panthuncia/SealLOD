# Regression tests of the 2026-12-26 review, area vsm (BasicRenderer/Plugins/VirtualShadows and its users).
# - Regression_vsm_Setup: the module has no tests of its own; it links ORGVirtualShadows::Core as BasicRenderer does (the target is
#   declared in BasicRenderer/Plugins/VirtualShadows/CMakeLists.txt) and includes the module's private src folder.
# - Regression_vsm_RemovedCaster: modelled on VirtualShadowBudgetTests in BasicRenderer/BasicRenderer/CMakeLists.txt.
# - Regression_vsm_Kernels: modelled on RenderingModuleGpuTests, same file.
set(_regression_vsm_dir "${BR_REGRESSION_ROOT}/Plugins/VirtualShadows/tests/Regression")
set(_regression_vsm_br "${BR_REGRESSION_ROOT}/BasicRenderer")

add_executable(Regression_vsm_Setup "${_regression_vsm_dir}/vsm_setup_cpu.cpp")
target_link_libraries(Regression_vsm_Setup PRIVATE ORGVirtualShadows::Core BasicRenderer Microsoft::DirectX-Headers d3d12 dxgi)
target_include_directories(Regression_vsm_Setup PRIVATE "${BR_REGRESSION_ROOT}/Plugins/VirtualShadows/src")
target_compile_features(Regression_vsm_Setup PRIVATE cxx_std_23)
target_compile_definitions(Regression_vsm_Setup PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)

add_executable(Regression_vsm_RemovedCaster "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/vsm_removed_caster.cpp")
target_link_libraries(Regression_vsm_RemovedCaster PRIVATE BasicRenderer)
target_include_directories(Regression_vsm_RemovedCaster PRIVATE "${_regression_vsm_br}/src")
if(MSVC)
    target_compile_options(Regression_vsm_RemovedCaster PRIVATE /std:c++latest)
    target_compile_options(Regression_vsm_Setup PRIVATE /Zc:preprocessor /EHsc)
else()
    set_target_properties(Regression_vsm_RemovedCaster PROPERTIES CXX_STANDARD 26 CXX_STANDARD_REQUIRED ON)
endif()

set(_regression_vsm_tests Regression_vsm_F1_RemovedCaster Regression_vsm_F2_ReleasedFaces Regression_vsm_F3_PageCountSetting)
add_test(NAME Regression_vsm_F1_RemovedCaster COMMAND Regression_vsm_RemovedCaster)
add_test(NAME Regression_vsm_F2_ReleasedFaces COMMAND Regression_vsm_Setup F2)
add_test(NAME Regression_vsm_F3_PageCountSetting COMMAND Regression_vsm_Setup F3)

if(WIN32)
    add_executable(Regression_vsm_Kernels "${_regression_vsm_dir}/vsm_kernels_gpu.cpp")
    target_link_libraries(Regression_vsm_Kernels PRIVATE ORGVirtualShadows::Core Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_vsm_Kernels PRIVATE "${_regression_vsm_br}/tests" "${_regression_vsm_br}/include")
    target_compile_features(Regression_vsm_Kernels PRIVATE cxx_std_23)
    target_compile_definitions(Regression_vsm_Kernels PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "VSM_REGRESSION_SHADER=L\"${_regression_vsm_dir}/vsm_kernels_test.hlsl\""
        "VSM_REGRESSION_STUB_DIR=L\"${_regression_vsm_dir}/vsm_host_stub\""
        "GPU_TEST_INCLUDE_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}\""
        "MODULE_ABI_INCLUDE_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}/VsmShaders\"")
    # It compiles the staged VsmShaders/, which building BasicRenderer copies.
    add_dependencies(Regression_vsm_Kernels BasicRenderer)
    # GPU. BR_GPU_TESTS_WARP=1 runs them on WARP.
    add_test(NAME Regression_vsm_F4_MarkGap COMMAND Regression_vsm_Kernels F4)
    add_test(NAME Regression_vsm_F5_PoolPressure COMMAND Regression_vsm_Kernels F5)
    add_test(NAME Regression_vsm_F6_BehindFace COMMAND Regression_vsm_Kernels F6)
    add_test(NAME Regression_vsm_NarrowFace COMMAND Regression_vsm_Kernels NarrowFace)
    list(APPEND _regression_vsm_tests Regression_vsm_F4_MarkGap Regression_vsm_F5_PoolPressure Regression_vsm_F6_BehindFace
        Regression_vsm_NarrowFace)
endif()

set_tests_properties(${_regression_vsm_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32)
    # The renderer's DLLs (dxcompiler.dll among them), as BASICRENDERER_OUTPUT_ROOT in that file.
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_regression_vsm_tests} PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(${_regression_vsm_tests} PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    endif()
endif()
