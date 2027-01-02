# Review round 8, area clodcull. Include after add_subdirectory(BasicRenderer). Compute kernels cut from the production shaders at run
# time, on WARP by default (unset BR_GPU_TESTS_WARP for the hardware adapter). Modelled on
# BasicRenderer/BasicRenderer/tests/Regression/cmake/vsm6.cmake.
if(WIN32)
    set(_regression8_clodcull_br "${BR_REGRESSION_ROOT}")
    set(_regression8_clodcull_clod "${_regression8_clodcull_br}/Plugins/ClusterLOD")

    function(_regression8_clodcull_test name source)
        set(_target "Regression_clodcull8_${name}")
        add_executable(${_target} "${_regression8_clodcull_clod}/tests/Regression/${source}")
        target_link_libraries(${_target} PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
        target_include_directories(${_target} PRIVATE
            "${_regression8_clodcull_br}/BasicRenderer/tests/Regression" # limits_args_kernel.h
            "${_regression8_clodcull_br}/BasicRenderer/tests"
            "${_regression8_clodcull_br}/BasicRenderer/include"
            "${_regression8_clodcull_clod}/include"
            "${_regression8_clodcull_clod}/tests/Regression") # vsm6_shader_text.h
        target_compile_features(${_target} PRIVATE cxx_std_23)
        target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
            "CLOD_SHADERS=\"${_regression8_clodcull_clod}/shaders\""
            "OCCLUSION_CULLING=\"${_regression8_clodcull_clod}/shaders/include/clodOcclusionCulling.hlsli\""
            "SPHERE_EXTENTS=\"${_regression8_clodcull_clod}/shaders/include/clodSphereScreenExtents.hlsli\""
            "CLOD_STRUCTS=\"${_regression8_clodcull_clod}/shaders/include/clodStructs.hlsli\""
            "CLOD_WG_ROOT_CONSTANTS=\"${_regression8_clodcull_clod}/include/ORGClusterLOD/RootConstants/clodWorkGraphRootConstants.h\""
            "CLOD_PC_ROOT_CONSTANTS=\"${_regression8_clodcull_clod}/include/ORGClusterLOD/RootConstants/clodPureComputeCullingRootConstants.h\""
            "ORG_DISPATCH=\"${_regression8_clodcull_br}/ORGModuleServices/shaders/Modules/orgDispatch.hlsli\""
            "WAVE_INTRINSICS=\"${_regression8_clodcull_br}/ORGModuleServices/shaders/Modules/orgWaveIntrinsics.hlsli\"")
        add_test(NAME ${_target} COMMAND ${_target})
        set_tests_properties(${_target} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 30)
        # dxcompiler.dll is in the renderer's runtime directory.
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_target} PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
        endif()
    endfunction()

    _regression8_clodcull_test(phase2_cluster_room clodcull8_phase2_cluster_room_gpu.cpp)
    _regression8_clodcull_test(overflow_occlusion clodcull8_overflow_occlusion_gpu.cpp)
    _regression8_clodcull_test(displaced_occlusion clodcull8_displaced_occlusion_gpu.cpp)
    _regression8_clodcull_test(displaced_frustum clodcull8_displaced_frustum_gpu.cpp)
    _regression8_clodcull_test(voxel_leaf_split clodcull_voxel_leaf_split_gpu.cpp)
    _regression8_clodcull_test(voxel_cluster_occlusion clodcull_voxel_cluster_occlusion_gpu.cpp)
    set_tests_properties(Regression_clodcull8_voxel_cluster_occlusion PROPERTIES TIMEOUT 60)
endif()

# CPU only: which template rows a change of a material's displacement bound writes.
if(TARGET BasicRenderer)
    set(_regression8_clodcull_template Regression_clodcull8_template_displacement)
    add_executable(${_regression8_clodcull_template} "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/clodcull8_template_displacement.cpp")
    target_link_libraries(${_regression8_clodcull_template} PRIVATE BasicRenderer)
    target_compile_features(${_regression8_clodcull_template} PRIVATE cxx_std_23)
    target_compile_definitions(${_regression8_clodcull_template} PRIVATE NOMINMAX)
    target_include_directories(${_regression8_clodcull_template} PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src"
        $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
    add_test(NAME ${_regression8_clodcull_template} COMMAND ${_regression8_clodcull_template})
    set_tests_properties(${_regression8_clodcull_template} PROPERTIES TIMEOUT 30 ENVIRONMENT "TRACY_ONLY_LOCALHOST=1")
    if(WIN32 AND BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_regression8_clodcull_template} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    elseif(WIN32)
        set_tests_properties(${_regression8_clodcull_template} PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
    endif()
endif()
