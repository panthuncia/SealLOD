# Review round 6, area vsm. Modelled on BasicRenderer/tests/Regression/cmake/limits.cmake: compute kernels cut from the
# production shaders, on WARP by default (unset BR_GPU_TESTS_WARP for the hardware adapter).
if(WIN32)
    set(_regression_vsm6_br "${BR_REGRESSION_ROOT}")
    set(_regression_vsm6_clod "${_regression_vsm6_br}/Plugins/ClusterLOD")
    set(_regression_vsm6_shaders "${_regression_vsm6_clod}/shaders")

    # The headers the kernels include, under the hosts' prefixes.
    set(_regression_vsm6_stage "${CMAKE_CURRENT_BINARY_DIR}/regression_vsm6_shaders")
    configure_file("${_regression_vsm6_br}/ORGModuleServices/shaders/Modules/orgDispatch.hlsli"
        "${_regression_vsm6_stage}/ORGModuleServices/Modules/orgDispatch.hlsli" COPYONLY)
    configure_file("${_regression_vsm6_br}/Plugins/VirtualShadows/shaders/vsmClipmap.hlsli"
        "${_regression_vsm6_stage}/VsmShaders/vsmClipmap.hlsli" COPYONLY)
    foreach(_header IN ITEMS visibleClusterPacking clodPageAddress clodSceneTypes)
        configure_file("${_regression_vsm6_shaders}/include/${_header}.hlsli"
        "${_regression_vsm6_stage}/CLodShaders/include/${_header}.hlsli" COPYONLY)
    endforeach()

    function(_regression_vsm6_test name source)
        set(_target "Regression_vsm6_${name}")
        add_executable(${_target} "${source}")
        target_link_libraries(${_target} PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
        target_include_directories(${_target} PRIVATE
            "${_regression_vsm6_br}/BasicRenderer/tests/Regression" # limits_args_kernel.h
            "${_regression_vsm6_br}/BasicRenderer/tests"
            "${_regression_vsm6_br}/BasicRenderer/include"
            "${_regression_vsm6_clod}/tests/Regression") # vsm6_shader_text.h
        target_compile_features(${_target} PRIVATE cxx_std_23)
        target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
            "STAGED_SHADERS_DIR=L\"${_regression_vsm6_stage}\""
            "VOXEL_RASTER_SHADER=\"${_regression_vsm6_shaders}/voxelSoftwareRaster.hlsl\""
            "CLOD_SCENE_TYPES=\"${_regression_vsm6_shaders}/include/clodSceneTypes.hlsli\""
            "CLOD_FETCH=\"${_regression_vsm6_shaders}/include/clodFetch.hlsli\""
            "CLOD_FETCH_VOXEL=\"${_regression_vsm6_shaders}/include/clodFetchVoxel.hlsli\""
            "CLOD_STRUCTS=\"${_regression_vsm6_shaders}/include/clodStructs.hlsli\""
            "CLOD_RASTER_TYPES=\"${_regression_vsm6_shaders}/include/clodRasterTypes.hlsli\""
            "CLOD_RASTER_VIRTUAL_SHADOW=\"${_regression_vsm6_shaders}/include/clodRasterVirtualShadow.hlsli\"")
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

    _regression_vsm6_test(voxel_ortho_trace "${_regression_vsm6_clod}/tests/Regression/vsm6_voxel_ortho_trace_gpu.cpp")
    _regression_vsm6_test(voxel_hit_cell "${_regression_vsm6_clod}/tests/Regression/clodvox8_hit_cell_gpu.cpp")
    _regression_vsm6_test(moved_caster_triangle_pages "${_regression_vsm6_clod}/tests/Regression/vsm6_moved_caster_triangle_pages_gpu.cpp")
endif()
