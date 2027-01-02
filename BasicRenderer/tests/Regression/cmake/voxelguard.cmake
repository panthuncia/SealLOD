# The voxel raster with large cubes and bad data, and its metrics against cubes counted by hand. WARP only: the test picks it itself.
if(WIN32 AND TARGET BasicRenderer)
    set(_voxelguard_clod "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD")
    foreach(_voxelguard_source voxel_raster_guard voxel_raster_cells voxel_raster_metrics)
        set(_voxelguard_test Regression_${_voxelguard_source})
        add_executable(${_voxelguard_test} "${_voxelguard_clod}/tests/Regression/${_voxelguard_source}_gpu.cpp")
        target_link_libraries(${_voxelguard_test} PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
        target_include_directories(${_voxelguard_test} PRIVATE
            "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression" # limits_args_kernel.h
            "${BR_REGRESSION_ROOT}/BasicRenderer/tests"
            "${BR_REGRESSION_ROOT}/BasicRenderer/include"
            "${_voxelguard_clod}/include"
            "${_voxelguard_clod}/tests/Regression") # vsm6_shader_text.h
        target_compile_features(${_voxelguard_test} PRIVATE cxx_std_23)
        target_compile_definitions(${_voxelguard_test} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
            "STAGED_SHADERS_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}\""
            "VOXEL_RASTER_SHADER=\"${_voxelguard_clod}/shaders/voxelSoftwareRaster.hlsl\""
            "CLOD_SHADER_INCLUDE_DIR=\"${_voxelguard_clod}/shaders/include/\""
            "CLOD_RASTER_TYPES=\"${_voxelguard_clod}/shaders/include/clodRasterTypes.hlsli\""
            "CLOD_ROOT_CONSTANTS_DIR=L\"${_voxelguard_clod}/include/ORGClusterLOD/RootConstants\"")
        # The staged shaders are made when BasicRenderer builds.
        add_dependencies(${_voxelguard_test} BasicRenderer)
        add_test(NAME ${_voxelguard_test} COMMAND ${_voxelguard_test})
        set_tests_properties(${_voxelguard_test} PROPERTIES LABELS GPU TIMEOUT 120)
        # dxcompiler.dll is in the renderer's runtime directory.
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_voxelguard_test} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_voxelguard_test} PROPERTIES
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
        endif()
    endforeach()
    target_sources(Regression_voxel_raster_metrics PRIVATE "${_voxelguard_clod}/src/Runtime/VirtualGeometry/Voxels/CLodVoxelRasterMetrics.cpp")
    target_link_libraries(Regression_voxel_raster_metrics PRIVATE nlohmann_json::nlohmann_json)
endif()
