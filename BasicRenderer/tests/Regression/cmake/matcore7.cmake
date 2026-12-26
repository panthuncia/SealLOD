# Round 7 of the 2026-12-26 review, area matcore. CPU only. Include from the end of the SARP root CMakeLists.txt.
set(_regression_matcore7_br "${BR_REGRESSION_ROOT}")
# Both are set in BasicRenderer's scope only; from the SARP root its output directory is the runtime folder.
set(_regression_matcore7_output "${CMAKE_BINARY_DIR}/BasicRenderer")
if(BASICRENDERER_OUTPUT_ROOT)
    set(_regression_matcore7_output "${BASICRENDERER_OUTPUT_ROOT}")
endif()
set(_regression_matcore7_runtime "${_regression_matcore7_output}")
if(BASICRENDERER_TEST_RUNTIME_DIR)
    set(_regression_matcore7_runtime "${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()

function(_regression_matcore7_target target)
    target_compile_features(${target} PRIVATE cxx_std_23)
    target_compile_definitions(${target} PRIVATE NOMINMAX)
    if(MSVC)
        target_compile_options(${target} PRIVATE /Zc:preprocessor /EHsc /bigobj /utf-8)
    endif()
endfunction()

# The material graph: only the materials module's core.
add_executable(Regression_matcore7_shader_opacity "${_regression_matcore7_br}/Plugins/Materials/tests/Regression/matcore7_shader_opacity.cpp")
target_link_libraries(Regression_matcore7_shader_opacity PRIVATE ORGMaterials::Core)
_regression_matcore7_target(Regression_matcore7_shader_opacity)
add_test(NAME Regression_matcore7_1_shader_opacity COMMAND Regression_matcore7_shader_opacity)
set_tests_properties(Regression_matcore7_1_shader_opacity PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)

# The glTF importer: as BasicRenderer/tests/Regression/cmake/drows_material.cmake.
add_executable(Regression_matcore7_shared_image "${_regression_matcore7_br}/BasicRenderer/tests/Regression/matcore7_shared_image.cpp")
target_link_libraries(Regression_matcore7_shared_image PRIVATE BasicRenderer ORGMaterials::Core nlohmann_json::nlohmann_json)
target_include_directories(Regression_matcore7_shared_image PRIVATE "${_regression_matcore7_br}/BasicRenderer/src" "${_regression_matcore7_br}/BasicRenderer/tests/Regression")
target_compile_definitions(Regression_matcore7_shared_image PRIVATE _UNICODE UNICODE)
_regression_matcore7_target(Regression_matcore7_shared_image)
add_test(NAME Regression_matcore7_3_shared_image COMMAND Regression_matcore7_shared_image)
add_test(NAME Regression_matcore7_3_shared_image_usd COMMAND Regression_matcore7_shared_image usd)
set_tests_properties(Regression_matcore7_3_shared_image Regression_matcore7_3_shared_image_usd PROPERTIES WORKING_DIRECTORY "${_regression_matcore7_runtime}" SKIP_RETURN_CODE 77 TIMEOUT 30
    ENVIRONMENT "PXR_PLUGINPATH_NAME=${_regression_matcore7_output}/usd;TRACY_ONLY_LOCALHOST=1"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_regression_matcore7_runtime}")
