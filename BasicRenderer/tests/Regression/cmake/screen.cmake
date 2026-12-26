# Regression tests of the 2026-12-26 review, area screen.
# Modelled on RenderingModuleGpuTests (GPU) and RenderingModuleHostTests (CPU) in BasicRenderer/BasicRenderer/CMakeLists.txt, and on
# their working directory there (_basicrenderer_runtime_tests): the renderer's runtime directory, for dxcompiler.dll.
if(WIN32)
	set(_screen_br "${BR_REGRESSION_ROOT}")
	set(_screen_oit "${_screen_br}/Plugins/Transparency/tests/Regression")
	set(_screen_pyramid "${_screen_br}/Plugins/DepthPyramid/tests/Regression")
	set(_screen_stage "${BASICRENDERER_OUTPUT_ROOT}") # where the modules' shaders are staged (<module>Shaders)

	# F1, CPU.
	add_executable(Regression_screen_early_depth_direction "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/screen_early_depth_direction.cpp")
	target_link_libraries(Regression_screen_early_depth_direction PRIVATE BasicRenderer ORGClusterLOD::Runtime)
	target_compile_features(Regression_screen_early_depth_direction PRIVATE cxx_std_23)
	target_compile_definitions(Regression_screen_early_depth_direction PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
	add_test(NAME Regression_screen_F1 COMMAND Regression_screen_early_depth_direction)

	# F2 and F3, GPU (BR_GPU_TESTS_WARP=1: WARP). BasicRenderer stages the shaders, so it is built first.
	add_executable(Regression_screen_avboit_gpu "${_screen_oit}/screen_avboit_gpu.cpp")
	target_link_libraries(Regression_screen_avboit_gpu PRIVATE ORGTransparency::Contract Microsoft::DirectX-Headers d3d12 dxgi)
	target_include_directories(Regression_screen_avboit_gpu PRIVATE "${_screen_br}/BasicRenderer/include" "${_screen_br}/BasicRenderer/tests")
	target_compile_features(Regression_screen_avboit_gpu PRIVATE cxx_std_23)
	target_compile_definitions(Regression_screen_avboit_gpu PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
		"SCREEN_AVBOIT_TEST_SHADER=L\"${_screen_oit}/screen_avboit_test.hlsl\""
		"GPU_TEST_INCLUDE_DIR=L\"${_screen_stage}\""
		"MODULE_ABI_INCLUDE_DIR=L\"${_screen_stage}/VsmShaders\"")
	add_dependencies(Regression_screen_avboit_gpu BasicRenderer)
	add_test(NAME Regression_screen_F2 COMMAND Regression_screen_avboit_gpu F2)
	add_test(NAME Regression_screen_F3 COMMAND Regression_screen_avboit_gpu F3)

	# F5, GPU.
	add_executable(Regression_screen_pyramid_nearest "${_screen_pyramid}/screen_pyramid_nearest.cpp")
	target_link_libraries(Regression_screen_pyramid_nearest PRIVATE ORGDepthPyramid::DepthPyramid Microsoft::DirectX-Headers d3d12 dxgi)
	target_include_directories(Regression_screen_pyramid_nearest PRIVATE "${_screen_oit}" "${_screen_br}/BasicRenderer/include"
		"${_screen_br}/BasicRenderer/tests" "${_screen_br}/Plugins/DepthPyramid/src")
	target_compile_features(Regression_screen_pyramid_nearest PRIVATE cxx_std_23)
	target_compile_definitions(Regression_screen_pyramid_nearest PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
		"SCREEN_PYRAMID_TEST_SHADER=L\"${_screen_pyramid}/screen_pyramid_test.hlsl\""
		"DEPTH_PYRAMID_SHADER=L\"${_screen_stage}/DepthPyramidShaders/DepthPyramid.hlsl\""
		"GPU_TEST_INCLUDE_DIR=L\"${_screen_stage}\""
		"MODULE_ABI_INCLUDE_DIR=L\"${_screen_stage}/VsmShaders\"")
	add_dependencies(Regression_screen_pyramid_nearest BasicRenderer)
	add_test(NAME Regression_screen_F5 COMMAND Regression_screen_pyramid_nearest)

	set(_screen_tests Regression_screen_F1 Regression_screen_F2 Regression_screen_F3 Regression_screen_F5)
	set_tests_properties(${_screen_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 120)
	if(BASICRENDERER_TEST_RUNTIME_DIR)
		set_tests_properties(${_screen_tests} PROPERTIES
			WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
			ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
	else()
		set_tests_properties(${_screen_tests} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
	endif()
endif()
