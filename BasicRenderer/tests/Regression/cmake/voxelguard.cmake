# The voxel raster with large cubes and bad data. WARP only: the test picks it itself.
if(WIN32 AND TARGET BasicRenderer)
    set(_voxelguard_clod "${BR_REGRESSION_ROOT}/Plugins/ClusterLOD")
    add_executable(Regression_voxel_raster_guard "${_voxelguard_clod}/tests/Regression/voxel_raster_guard_gpu.cpp")
    target_link_libraries(Regression_voxel_raster_guard PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_voxel_raster_guard PRIVATE
        "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression" # limits_args_kernel.h
        "${BR_REGRESSION_ROOT}/BasicRenderer/tests"
        "${BR_REGRESSION_ROOT}/BasicRenderer/include"
        "${_voxelguard_clod}/tests/Regression") # vsm6_shader_text.h
    target_compile_features(Regression_voxel_raster_guard PRIVATE cxx_std_23)
    target_compile_definitions(Regression_voxel_raster_guard PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "STAGED_SHADERS_DIR=L\"${BASICRENDERER_OUTPUT_ROOT}\""
        "VOXEL_RASTER_SHADER=\"${_voxelguard_clod}/shaders/voxelSoftwareRaster.hlsl\""
        "CLOD_RASTER_TYPES=\"${_voxelguard_clod}/shaders/include/clodRasterTypes.hlsli\""
        "CLOD_ROOT_CONSTANTS_DIR=L\"${_voxelguard_clod}/include/ORGClusterLOD/RootConstants\"")
    # The staged shaders are made when BasicRenderer builds.
    add_dependencies(Regression_voxel_raster_guard BasicRenderer)
    add_test(NAME Regression_voxel_raster_guard COMMAND Regression_voxel_raster_guard)
    set_tests_properties(Regression_voxel_raster_guard PROPERTIES LABELS GPU TIMEOUT 120)
    # dxcompiler.dll is in the renderer's runtime directory.
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_voxel_raster_guard PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(Regression_voxel_raster_guard PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
    endif()
endif()
