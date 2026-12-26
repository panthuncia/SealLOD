# Tests of the open defect rows, area shadows: compute kernels cut from the production shaders, on WARP by default (unset
# BR_GPU_TESTS_WARP for the hardware adapter).
if(WIN32)
    set(_drows_shadows_br "${BR_REGRESSION_ROOT}")
    set(_drows_shadows_clod "${_drows_shadows_br}/Plugins/ClusterLOD")

    # The headers the kernels include, under the hosts' prefixes.
    set(_drows_shadows_stage "${CMAKE_CURRENT_BINARY_DIR}/regression_drows_shadows_shaders")
    foreach(_header vsmClipmap.hlsli vsmDepth.hlsli)
        configure_file("${_drows_shadows_br}/Plugins/VirtualShadows/shaders/${_header}"
            "${_drows_shadows_stage}/VsmShaders/${_header}" COPYONLY)
    endforeach()

    function(_regression_drows_shadows_test name source)
        set(_target "Regression_${name}")
        add_executable(${_target} "${source}")
        target_link_libraries(${_target} PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
        target_include_directories(${_target} PRIVATE
            "${_drows_shadows_br}/BasicRenderer/tests/Regression" # limits_args_kernel.h
            "${_drows_shadows_br}/BasicRenderer/tests"
            "${_drows_shadows_br}/BasicRenderer/include"
            "${_drows_shadows_clod}/tests/Regression") # vsm6_shader_text.h
        target_compile_features(${_target} PRIVATE cxx_std_23)
        target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
            "STAGED_SHADERS_DIR=L\"${_drows_shadows_stage}\""
            "VOXEL_RASTER_SHADER=\"${_drows_shadows_clod}/shaders/voxelSoftwareRaster.hlsl\""
            "CLOD_SCENE_TYPES=\"${_drows_shadows_clod}/shaders/include/clodSceneTypes.hlsli\""
            "CLOD_HOST_SCENE=\"${_drows_shadows_br}/BasicRenderer/shaders/Include/clodHostScene.hlsli\""
            "BR_SHADER_STRUCTS=\"${_drows_shadows_br}/BasicRenderer/shaders/Include/structs.hlsli\"")
        add_test(NAME ${_target} COMMAND ${_target})
        set_tests_properties(${_target} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 60)
        # dxcompiler.dll is in the renderer's runtime directory.
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_target} PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
        endif()
    endfunction()

    _regression_drows_shadows_test(d280_skip_shadow_flag "${_drows_shadows_br}/BasicRenderer/tests/Regression/d280_skip_shadow_flag_gpu.cpp")
    _regression_drows_shadows_test(d289_moved_voxel_shadow_layer
        "${_drows_shadows_clod}/tests/Regression/d289_moved_voxel_shadow_layer_gpu.cpp")
endif()
