# Tests of the 2026-12-26 review, round 2, area fixhigh (round 1's fixes in the rendering modules). Include as the round 1
# fragments (BasicRenderer/BasicRenderer/tests/Regression/cmake).
# - Regression_fixhigh_FreeTies: CPU, modelled on Regression_hair_ImportBuild in hair.cmake.
# - Regression_fixhigh_VsmBias: GPU, WARP by default (unset BR_GPU_TESTS_WARP for the hardware adapter), modelled on
#   Regression_vsm_Kernels in vsm.cmake, whose shader wrapper and host stub it uses.
add_executable(Regression_fixhigh_FreeTies "${BR_REGRESSION_ROOT}/Plugins/Hair/tests/Regression/fixhigh_free_ties_test.cpp")
target_link_libraries(Regression_fixhigh_FreeTies PRIVATE HairCore)
target_compile_features(Regression_fixhigh_FreeTies PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(Regression_fixhigh_FreeTies PRIVATE /utf-8 /EHsc)
endif()
add_test(NAME Regression_fixhigh_FreeTies COMMAND Regression_fixhigh_FreeTies)
set_tests_properties(Regression_fixhigh_FreeTies PROPERTIES LABELS Hair SKIP_RETURN_CODE 77 TIMEOUT 60)

if(WIN32)
    set(_fixhigh_vsm "${BR_REGRESSION_ROOT}/Plugins/VirtualShadows/tests")
    add_executable(Regression_fixhigh_VsmBias "${_fixhigh_vsm}/Regression/fixhigh_vsm_bias_gpu.cpp")
    target_link_libraries(Regression_fixhigh_VsmBias PRIVATE ORGVirtualShadows::Core Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_fixhigh_VsmBias PRIVATE
        "${BR_REGRESSION_ROOT}/BasicRenderer/tests" "${BR_REGRESSION_ROOT}/BasicRenderer/include")
    target_compile_features(Regression_fixhigh_VsmBias PRIVATE cxx_std_23)
    target_compile_definitions(Regression_fixhigh_VsmBias PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "VSM_REGRESSION_SHADER=L\"${_fixhigh_vsm}/Regression/vsm_kernels_test.hlsl\""
        "VSM_REGRESSION_STUB_DIR=L\"${_fixhigh_vsm}/Regression/vsm_host_stub\""
        "GPU_TEST_INCLUDE_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}\""
        "MODULE_ABI_INCLUDE_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}/VsmShaders\"")
    # It compiles the staged VsmShaders/, which building BasicRenderer copies.
    add_dependencies(Regression_fixhigh_VsmBias BasicRenderer)
    add_test(NAME Regression_fixhigh_VsmBias COMMAND Regression_fixhigh_VsmBias)
    set_tests_properties(Regression_fixhigh_VsmBias PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 60)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_fixhigh_VsmBias PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(Regression_fixhigh_VsmBias PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    endif()
endif()
