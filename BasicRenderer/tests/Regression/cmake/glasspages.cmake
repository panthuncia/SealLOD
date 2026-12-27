# Transparent surfaces request shadow pages. Modelled on Regression_vsm_Kernels in vsm.cmake, same folder. WARP.
if(WIN32)
    set(_glasspages_br "${BR_REGRESSION_ROOT}/BasicRenderer")
    set(_glasspages_dir "${BR_REGRESSION_ROOT}/Plugins/VirtualShadows/tests/Regression")
    add_executable(Regression_glasspages_ReceiverRequests "${_glasspages_dir}/glass_receiver_requests_gpu.cpp")
    target_link_libraries(Regression_glasspages_ReceiverRequests PRIVATE ORGVirtualShadows::Core Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_glasspages_ReceiverRequests PRIVATE "${_glasspages_br}/tests" "${_glasspages_br}/include")
    target_compile_features(Regression_glasspages_ReceiverRequests PRIVATE cxx_std_23)
    target_compile_definitions(Regression_glasspages_ReceiverRequests PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "VSM_GLASS_SHADER=L\"${_glasspages_dir}/glass_receiver_requests_test.hlsl\""
        "VSM_GLASS_STUB_DIR=L\"${_glasspages_dir}/vsm_host_stub\""
        "GPU_TEST_INCLUDE_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}\""
        "MODULE_ABI_INCLUDE_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}/VsmShaders\"")
    # It compiles the staged VsmShaders/, which building BasicRenderer copies.
    add_dependencies(Regression_glasspages_ReceiverRequests BasicRenderer)
    foreach(_case Sky Scroll Layers Stale)
        set(_test Regression_glasspages_${_case})
        add_test(NAME ${_test} COMMAND Regression_glasspages_ReceiverRequests ${_case})
        set_tests_properties(${_test} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 60)
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_test} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_test} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
        endif()
    endforeach()
endif()
