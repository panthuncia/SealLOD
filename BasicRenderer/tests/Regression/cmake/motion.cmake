# What moves: wind on imported objects, authored animation. Include from the SARP root list file after add_subdirectory(BasicRenderer).
set(_motion_br "${BR_REGRESSION_ROOT}/BasicRenderer")

function(_motion_register target case)
    add_test(NAME ${case} COMMAND ${target})
    set_tests_properties(${case} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    if(WIN32)
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${case} PROPERTIES
                WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${case} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
        endif()
    endif()
endfunction()

# Creates a D3D12 device for the object buffers; no GPU work.
add_executable(Regression_motion_wind_placements_of_objects "${_motion_br}/tests/Regression/motion_wind_placements_of_objects.cpp")
target_link_libraries(Regression_motion_wind_placements_of_objects PRIVATE BasicRenderer)
target_compile_features(Regression_motion_wind_placements_of_objects PRIVATE cxx_std_23)
target_compile_definitions(Regression_motion_wind_placements_of_objects PRIVATE NOMINMAX)
target_include_directories(Regression_motion_wind_placements_of_objects PRIVATE "${_motion_br}/src" "${_motion_br}/tests/Regression"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
_motion_register(Regression_motion_wind_placements_of_objects Regression_motion_wind_placements_of_objects)
set_tests_properties(Regression_motion_wind_placements_of_objects PROPERTIES ENVIRONMENT "TRACY_ONLY_LOCALHOST=1")

# Compute kernels cut from the production shaders at run time, on WARP.
if(WIN32)
    set(_motion_clod "${_motion_br}/../Plugins/ClusterLOD")
    foreach(_motion_case rays_of_posed_meshes portals_of_posed_meshes shaded_corners_of_posed_meshes poses_of_mixed_assets)
        set(_motion_target Regression_motion_${_motion_case})
        set(_motion_source "${_motion_clod}/tests/Regression/motion_${_motion_case}_gpu.cpp")
        if(NOT EXISTS "${_motion_source}") # those that also test BasicRenderer's side of CLodHost
            set(_motion_source "${_motion_br}/tests/Regression/motion_${_motion_case}_gpu.cpp")
        endif()
        add_executable(${_motion_target} "${_motion_source}")
        target_link_libraries(${_motion_target} PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
        target_include_directories(${_motion_target} PRIVATE "${_motion_br}/tests/Regression" "${_motion_br}/tests" "${_motion_br}/include"
            "${_motion_clod}/include" "${_motion_clod}/tests/Regression")
        target_compile_features(${_motion_target} PRIVATE cxx_std_23)
        target_compile_definitions(${_motion_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
            "CLOD_SHADERS=\"${_motion_clod}/shaders\""
            "VERTEX_FLAGS=\"${_motion_clod}/shaders/include/vertexFlags.hlsli\""
            "COVERAGE=\"${_motion_clod}/shaders/include/clodRayTracingCoverage.hlsli\""
            "PAGE_WALK=\"${_motion_clod}/shaders/include/clodPageWalk.hlsli\""
            "BR_SHADER_STRUCTS=\"${_motion_br}/shaders/Include/structs.hlsli\""
            "HOST_DEFORMATION=\"${_motion_br}/shaders/Include/clodHostDeformation.hlsli\""
            "CULLING_BOUNDS=\"${_motion_clod}/shaders/include/clodCullingBounds.hlsli\""
            "CLOD_STRUCTS=\"${_motion_clod}/shaders/include/clodStructs.hlsli\""
            "RASTER_CLUSTER=\"${_motion_clod}/shaders/include/clodRasterCluster.hlsli\""
            "MERGE_SPHERE=\"${_motion_clod}/shaders/include/clodReyesTransition.hlsli\""
            "FETCH=\"${_motion_clod}/shaders/include/clodFetch.hlsli\"")
        _motion_register(${_motion_target} ${_motion_target})
        set_tests_properties(${_motion_target} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
    endforeach()
endif()
