# Round 8 of the 2026-12-26 review, area clodraster. As BasicRenderer/BasicRenderer/tests/Regression/cmake/drows_material.cmake. CPU only.
set(_clodraster8_br "${BR_REGRESSION_ROOT}")
set(_clodraster8_runtime "${CMAKE_BINARY_DIR}/BasicRenderer")
if(BASICRENDERER_TEST_RUNTIME_DIR)
    set(_clodraster8_runtime "${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
add_executable(Regression_clodraster8_masked_displacement "${_clodraster8_br}/BasicRenderer/tests/Regression/clodraster8_masked_displacement.cpp")
target_link_libraries(Regression_clodraster8_masked_displacement PRIVATE BasicRenderer ORGMaterials::Core)
target_include_directories(Regression_clodraster8_masked_displacement PRIVATE "${_clodraster8_br}/BasicRenderer/src")
target_compile_features(Regression_clodraster8_masked_displacement PRIVATE cxx_std_23)
target_compile_definitions(Regression_clodraster8_masked_displacement PRIVATE NOMINMAX _UNICODE UNICODE)
if(MSVC)
    target_compile_options(Regression_clodraster8_masked_displacement PRIVATE /Zc:preprocessor /EHsc /bigobj)
endif()
add_test(NAME Regression_clodraster8_masked_displacement COMMAND Regression_clodraster8_masked_displacement)
set_tests_properties(Regression_clodraster8_masked_displacement PROPERTIES WORKING_DIRECTORY "${_clodraster8_runtime}"
    SKIP_RETURN_CODE 77 TIMEOUT 30
    ENVIRONMENT "PXR_PLUGINPATH_NAME=${CMAKE_BINARY_DIR}/BasicRenderer/usd"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_clodraster8_runtime}")

# A compute kernel cut from the production shaders at run time, on WARP by default (unset BR_GPU_TESTS_WARP for the hardware adapter).
if(WIN32)
    set(_clodraster8_clod "${_clodraster8_br}/Plugins/ClusterLOD")
    set(_clodraster8_merged Regression_clodraster8_merged_displacement)
    add_executable(${_clodraster8_merged} "${_clodraster8_clod}/tests/Regression/clodraster8_merged_displacement_gpu.cpp")
    target_link_libraries(${_clodraster8_merged} PRIVATE Microsoft::DirectX-Headers d3d12 dxgi)
    target_include_directories(${_clodraster8_merged} PRIVATE
        "${_clodraster8_br}/BasicRenderer/tests/Regression" # limits_args_kernel.h
        "${_clodraster8_br}/BasicRenderer/tests"
        "${_clodraster8_br}/BasicRenderer/include"
        "${_clodraster8_br}/BasicRenderer/src" # BrPaletteDisplacement.h
        "${_clodraster8_clod}/tests/Regression") # vsm6_shader_text.h
    target_compile_features(${_clodraster8_merged} PRIVATE cxx_std_23)
    target_compile_definitions(${_clodraster8_merged} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
        "CULLING_SHADER=\"${_clodraster8_clod}/shaders/workGraphCulling.hlsl\""
        "REYES_CLASSIFY=\"${_clodraster8_clod}/shaders/reyesClassify.hlsl\""
        "SCENE_TYPES=\"${_clodraster8_clod}/shaders/include/clodSceneTypes.hlsli\""
        "MATERIAL_PALETTE=\"${_clodraster8_clod}/shaders/include/clodMaterialPalette.hlsli\""
        "DRAW_MESH=\"${_clodraster8_clod}/shaders/include/clodDrawMesh.hlsli\""
        "COVERAGE=\"${_clodraster8_clod}/shaders/include/clodRayTracingCoverage.hlsli\"")
    add_test(NAME ${_clodraster8_merged} COMMAND ${_clodraster8_merged})
    set_tests_properties(${_clodraster8_merged} PROPERTIES LABELS GPU WORKING_DIRECTORY "${_clodraster8_runtime}"
        ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 30
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_clodraster8_runtime}")
endif()
