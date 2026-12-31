# Regression tests of the 2026-12-26 review, area clodrt. Include from the SARP root CMakeLists.txt after add_subdirectory(BasicRenderer), with the
# renderer host enabled and Windows as the target.
set(_clodrt_br "${BR_REGRESSION_ROOT}")
set(_clodrt_clod "${_clodrt_br}/Plugins/ClusterLOD")
set(_clodrt_tests "${_clodrt_clod}/tests/Regression")

# F1, F2, F4, grow, cost. Modelled on GraphJobTests (a WARP device over the renderer library) and AsyncStateGraphTests (CLod's private
# headers), BasicRenderer/BasicRenderer/CMakeLists.txt.
add_executable(Regression_clodrt_streaming "${_clodrt_tests}/clodrt_streaming_tests.cpp")
target_link_libraries(Regression_clodrt_streaming PRIVATE BasicRenderer ORGModuleServices::ORGModuleServices d3d12 dxgi)
# DeletionManager.h: the grow case does what frames do for memory that goes.
target_include_directories(Regression_clodrt_streaming PRIVATE "${_clodrt_clod}/src/Runtime" "${_clodrt_br}/OpenRenderGraph/src/include")
target_compile_features(Regression_clodrt_streaming PRIVATE cxx_std_23)
target_compile_definitions(Regression_clodrt_streaming PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
set(_clodrt_cases)
foreach(_id F1 F2 F4 grow cost)
    add_test(NAME Regression_clodrt_${_id} COMMAND Regression_clodrt_streaming ${_id})
    list(APPEND _clodrt_cases Regression_clodrt_${_id})
endforeach()

# Stage 4 of docs/clod-unified-parts-plan.md: a root's parts, loaded by name. Same harness, with a cache of its own.
add_executable(Regression_clod_parts_by_name "${_clodrt_tests}/clod_parts_by_name.cpp")
target_link_libraries(Regression_clod_parts_by_name PRIVATE BasicRenderer ORGModuleServices::ORGModuleServices d3d12 dxgi)
target_include_directories(Regression_clod_parts_by_name PRIVATE "${_clodrt_clod}/src/Runtime" "${_clodrt_br}/OpenRenderGraph/src/include")
target_compile_features(Regression_clod_parts_by_name PRIVATE cxx_std_23)
target_compile_definitions(Regression_clod_parts_by_name PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
foreach(_id order missing content damaged life lifemissing)
    add_test(NAME Regression_clod_parts_by_name_${_id} COMMAND Regression_clod_parts_by_name ${_id})
    list(APPEND _clodrt_cases Regression_clod_parts_by_name_${_id})
endforeach()

# The end of the disk reads. No device.
add_executable(Regression_clod_list_demand "${_clodrt_tests}/clod_list_demand.cpp")
target_link_libraries(Regression_clod_list_demand PRIVATE BasicRenderer ORGModuleServices::ORGModuleServices)
target_compile_features(Regression_clod_list_demand PRIVATE cxx_std_23)
target_compile_definitions(Regression_clod_list_demand PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
add_test(NAME Regression_clod_list_demand COMMAND Regression_clod_list_demand)
list(APPEND _clodrt_cases Regression_clod_list_demand)

add_executable(Regression_disk_read_lifetime "${_clodrt_tests}/disk_read_lifetime.cpp")
target_link_libraries(Regression_disk_read_lifetime PRIVATE BasicRenderer ORGModuleServices::ORGModuleServices)
target_compile_features(Regression_disk_read_lifetime PRIVATE cxx_std_23)
target_compile_definitions(Regression_disk_read_lifetime PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
foreach(_id running waiting stopped refused)
    add_test(NAME Regression_disk_read_lifetime_${_id} COMMAND Regression_disk_read_lifetime ${_id})
    list(APPEND _clodrt_cases Regression_disk_read_lifetime_${_id})
endforeach()

# F3. Modelled on RenderingModuleGpuTests, same file. WARP by default; unset BR_GPU_TESTS_WARP to run on the hardware adapter.
add_executable(Regression_clodrt_dispatch_args "${_clodrt_tests}/clodrt_dispatch_args_gpu_test.cpp")
target_link_libraries(Regression_clodrt_dispatch_args PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
target_include_directories(Regression_clodrt_dispatch_args PRIVATE "${_clodrt_br}/BasicRenderer/tests" "${_clodrt_br}/BasicRenderer/include")
target_compile_features(Regression_clodrt_dispatch_args PRIVATE cxx_std_23)
target_compile_definitions(Regression_clodrt_dispatch_args PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    "COMPUTE_CULLING_SHADER=\"${_clodrt_clod}/shaders/computeCulling.hlsl\""
    "CLOD_ROOT_CONSTANTS_DIR=L\"${_clodrt_clod}/include/ORGClusterLOD/RootConstants\""
    "ORG_MODULE_SHADERS_DIR=L\"${_clodrt_br}/ORGModuleServices/shaders/Modules\"")
add_test(NAME Regression_clodrt_F3 COMMAND Regression_clodrt_dispatch_args)
set_tests_properties(Regression_clodrt_F3 PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
list(APPEND _clodrt_cases Regression_clodrt_F3)

# Whose CLAS and whose visibility record a run's hits get. Same harness.
add_executable(Regression_clodrt_run_identity "${_clodrt_tests}/clodrt_run_identity_gpu_test.cpp")
target_link_libraries(Regression_clodrt_run_identity PRIVATE ORGModuleServices::ORGModuleServices Microsoft::DirectX-Headers d3d12 dxgi)
target_include_directories(Regression_clodrt_run_identity PRIVATE "${_clodrt_br}/BasicRenderer/tests" "${_clodrt_br}/BasicRenderer/tests/Regression"
    "${_clodrt_br}/BasicRenderer/include" "${_clodrt_clod}/include")
target_compile_features(Regression_clodrt_run_identity PRIVATE cxx_std_23)
target_compile_definitions(Regression_clodrt_run_identity PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    "CLOD_RT_CONSTANTS=\"${_clodrt_clod}/include/ORGClusterLOD/RootConstants/clodRayTracingSetupRootConstants.h\""
    "CLOD_RT_CACHE_INCLUDE=\"${_clodrt_clod}/shaders/include/clodRayTracingCache.hlsli\""
    "CLOD_RT_SCENE_BUILD=\"${_clodrt_clod}/shaders/rayTracingSceneBuild.hlsl\"")
add_test(NAME Regression_clodrt_run_identity COMMAND Regression_clodrt_run_identity)
set_tests_properties(Regression_clodrt_run_identity PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
list(APPEND _clodrt_cases Regression_clodrt_run_identity)

# The CLAS cache's pages and the BLAS cache's blocks while slabs of their memory come and go. Same harness.
foreach(_case slab_pages blas_blocks)
    add_executable(Regression_clodrt_${_case} "${_clodrt_tests}/clodrt_${_case}_gpu_test.cpp")
    target_link_libraries(Regression_clodrt_${_case} PRIVATE ORGModuleServices::ORGModuleServices Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(Regression_clodrt_${_case} PRIVATE "${_clodrt_br}/BasicRenderer/tests" "${_clodrt_br}/BasicRenderer/tests/Regression"
        "${_clodrt_br}/BasicRenderer/include" "${_clodrt_clod}/include")
    target_compile_features(Regression_clodrt_${_case} PRIVATE cxx_std_23)
    target_compile_definitions(Regression_clodrt_${_case} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "CLOD_RT_CONSTANTS=\"${_clodrt_clod}/include/ORGClusterLOD/RootConstants/clodRayTracingSetupRootConstants.h\""
        "CLOD_RT_CACHE_INCLUDE=\"${_clodrt_clod}/shaders/include/clodRayTracingCache.hlsli\""
        "CLOD_RT_SCENE_BUILD=\"${_clodrt_clod}/shaders/rayTracingSceneBuild.hlsl\"")
    add_test(NAME Regression_clodrt_${_case} COMMAND Regression_clodrt_${_case})
    set_tests_properties(Regression_clodrt_${_case} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
    list(APPEND _clodrt_cases Regression_clodrt_${_case})
endforeach()

# Directories written in place while shaders read them, and the report of used pages. Same harness.
add_executable(Regression_pclod_directory "${_clodrt_tests}/pclod_directory_gpu_test.cpp")
target_link_libraries(Regression_pclod_directory PRIVATE ORGModuleServices::ORGModuleServices Microsoft::DirectX-Headers d3d12 dxgi)
target_include_directories(Regression_pclod_directory PRIVATE "${_clodrt_br}/BasicRenderer/tests" "${_clodrt_br}/BasicRenderer/tests/Regression"
    "${_clodrt_br}/BasicRenderer/include" "${_clodrt_clod}/include")
target_compile_features(Regression_pclod_directory PRIVATE cxx_std_23)
target_compile_definitions(Regression_pclod_directory PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN "CLOD_SHADERS=\"${_clodrt_clod}/shaders/\"")
add_test(NAME Regression_pclod_directory COMMAND Regression_pclod_directory)
set_tests_properties(Regression_pclod_directory PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
list(APPEND _clodrt_cases Regression_pclod_directory)

# UVs of pages past 512 MiB of a pool buffer. Same harness.
add_executable(Regression_clodpages_high_offset_uv "${_clodrt_tests}/clodpages_high_offset_uv_gpu_test.cpp")
target_link_libraries(Regression_clodpages_high_offset_uv PRIVATE ORGModuleServices::ORGModuleServices Microsoft::DirectX-Headers d3d12 dxgi)
target_include_directories(Regression_clodpages_high_offset_uv PRIVATE "${_clodrt_br}/BasicRenderer/tests" "${_clodrt_br}/BasicRenderer/tests/Regression"
    "${_clodrt_br}/BasicRenderer/include" "${_clodrt_clod}/include")
target_compile_features(Regression_clodpages_high_offset_uv PRIVATE cxx_std_23)
target_compile_definitions(Regression_clodpages_high_offset_uv PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    "CLOD_CLUSTER_FORMAT=\"${_clodrt_clod}/shaders/include/clodClusterFormat.hlsli\""
    "CLOD_RESOLVE_MESHLET=\"${_clodrt_clod}/shaders/include/clodResolveMeshlet.hlsli\""
    "CLOD_FETCH=\"${_clodrt_clod}/shaders/include/clodFetch.hlsli\"")
add_test(NAME Regression_clodpages_high_offset_uv COMMAND Regression_clodpages_high_offset_uv)
set_tests_properties(Regression_clodpages_high_offset_uv PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1")
list(APPEND _clodrt_cases Regression_clodpages_high_offset_uv)

set_tests_properties(${_clodrt_cases} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
# As _basicrenderer_runtime_tests: the renderer's DLLs and dxcompiler.dll are in its runtime directory.
if(BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(${_clodrt_cases} PROPERTIES
        WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
# The renderer's DLLs.
set_tests_properties(Regression_clodrt_F1 Regression_clodrt_F2 Regression_clodrt_F4 Regression_clodrt_F3 Regression_clodrt_run_identity Regression_clodrt_slab_pages Regression_clodrt_blas_blocks PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
