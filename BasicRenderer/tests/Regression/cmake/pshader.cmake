# Tests of the 2026-12-26 review, round 4, area pshader (HLSL kernels against CPU references). Include as the round 1 fragments
# (BasicRenderer/BasicRenderer/tests/Regression/cmake). GPU tests, WARP by default: unset BR_GPU_TESTS_WARP to run on the hardware
# adapter. Each program takes a group (its ctest case), then an optional seed and an optional sample count multiplier.
if(WIN32)
    set(_pshader_br "${BR_REGRESSION_ROOT}")
    set(_pshader_tests "${_pshader_br}/BasicRenderer/tests/Regression")

    # _pshader_program(<name> <finding ids> <property groups>): the target Regression_pshader_<name> and one test a group.
    function(_pshader_program name findings groups)
        set(target Regression_pshader_${name})
        add_executable(${target} "${_pshader_tests}/pshader_${name}.cpp")
        target_link_libraries(${target} PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
        # SlabGpuHarness.h, the renderer's headers it includes, and the header-only C++ sides of CLod's SGGX and the hair fibre.
        target_include_directories(${target} PRIVATE "${_pshader_tests}" "${_pshader_br}/BasicRenderer/tests"
            "${_pshader_br}/BasicRenderer/include" "${_pshader_br}/Plugins/ClusterLOD/include" "${_pshader_br}/Plugins/Hair/include")
        target_compile_features(${target} PRIVATE cxx_std_23)
        target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
            "PSHADER_LIGHT_SHADER=L\"${_pshader_tests}/pshader_light.hlsl\""
            "PSHADER_CLOD_SHADER=L\"${_pshader_tests}/pshader_clod.hlsl\""
            "PSHADER_CODEC_SHADER=L\"${_pshader_tests}/pshader_codec.hlsl\""
            "PSHADER_MISC_SHADER=L\"${_pshader_tests}/pshader_misc.hlsl\""
            "PSHADER_STOCHASTIC_SHADER=L\"${_pshader_tests}/pshader_stochastic.hlsl\""
            "PSHADER_TEST_DIR=L\"${_pshader_tests}\""
            "PSHADER_DATA_DIR=L\"${_pshader_br}/BasicRenderer/tests/data\""
            "PSHADER_BR_SHADERS_DIR=L\"${_pshader_br}/BasicRenderer/shaders\""
            "GPU_TEST_INCLUDE_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}\""
            # The module ABI headers as the VSM stages them.
            "MODULE_ABI_INCLUDE_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}/VsmShaders\""
            "HAIR_INCLUDE_DIR=L\"${_pshader_br}/Plugins/Hair/include\"")
        # The staged module shaders are made when BasicRenderer builds.
        add_dependencies(${target} BasicRenderer)
        foreach(group IN LISTS findings groups)
            string(REPLACE "pshader-" "" case "${group}")
            string(REPLACE "-" "_" case "${case}")
            set(test Regression_pshader_${name}_${case})
            add_test(NAME ${test} COMMAND ${target} ${group})
            set_tests_properties(${test} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 120)
            # dxcompiler.dll is in the renderer's runtime directory.
            if(BASICRENDERER_TEST_RUNTIME_DIR)
                set_tests_properties(${test} PROPERTIES
                    WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
            else()
                set_tests_properties(${test} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
            endif()
        endforeach()
    endfunction()

    # The second argument's groups are findings, since fixed: Regression_pshader_clod_1, _2 and _5, codec_3, light_4.
    _pshader_program(clod "pshader-1;pshader-2;pshader-5" "packing;bary;sggx;assembly;vsm")
    _pshader_program(codec "pshader-3" "bc7;bc5")
    _pshader_program(light "pshader-4" "falloff;spot;cone;froxel;bright;irradiance;random;uv;pack")
    _pshader_program(misc "" "pupil;wavelength;subsurface-sampling;subsurface-profile;hair;tone")
    _pshader_program(stochastic "" "shadow-ray;quadrant;words;random")
endif()
