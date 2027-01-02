# Tests of the 2026-12-26 review, round 2, area limits (capacities, counters and overflow). Include as the round 1 fragments
# (BasicRenderer/BasicRenderer/tests/Regression/cmake). GPU tests, WARP by default: unset BR_GPU_TESTS_WARP to run on the
# hardware adapter.
set(_limits_br "${BR_REGRESSION_ROOT}")
set(_limits_tests "${_limits_br}/BasicRenderer/tests/Regression")
set(_limits_clod "${_limits_br}/Plugins/ClusterLOD")

# The shared header the shaders include under the hosts' "ORGModuleServices/" prefix.
set(_limits_stage "${CMAKE_CURRENT_BINARY_DIR}/regression_limits_shaders")
configure_file("${_limits_br}/ORGModuleServices/shaders/Modules/orgDispatch.hlsli"
    "${_limits_stage}/ORGModuleServices/Modules/orgDispatch.hlsli" COPYONLY)

function(_limits_args_test target source case)
    add_executable(${target} "${_limits_tests}/${source}")
    target_link_libraries(${target} PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(${target} PRIVATE "${_limits_br}/BasicRenderer/tests" "${_limits_br}/BasicRenderer/include")
    target_compile_features(${target} PRIVATE cxx_std_23)
    target_compile_definitions(${target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "SLAB_TILE_CLASSIFY_SHADER=\"${_limits_br}/BasicRenderer/shaders/slabTileClassify.hlsl\""
        "DEFERRED_SHADER=\"${_limits_br}/BasicRenderer/shaders/deferred.hlsl\""
        "BR_SHADERS_DIR=L\"${_limits_br}/BasicRenderer/shaders\""
        "STAGED_SHADERS_DIR=L\"${_limits_stage}\""
        "VOXEL_RASTER_SHADER=\"${_limits_clod}/shaders/voxelSoftwareRaster.hlsl\""
        "CLOD_ROOT_CONSTANTS_DIR=L\"${_limits_clod}/include/ORGClusterLOD/RootConstants\"")
    add_test(NAME ${case} COMMAND ${target})
    set_tests_properties(${case} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 120)
    # dxcompiler.dll is in the renderer's runtime directory.
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${case} PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    else()
        set_tests_properties(${case} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    endif()
endfunction()

_limits_args_test(Regression_limits_pixel_list_args limits_pixel_list_args_gpu_test.cpp Regression_limits_1)
_limits_args_test(Regression_limits_voxel_raster_args limits_voxel_raster_args_gpu_test.cpp Regression_limits_2)
_limits_args_test(Regression_limits_deferred_sun_split limits_deferred_sun_split_gpu_test.cpp Regression_limits_3)
