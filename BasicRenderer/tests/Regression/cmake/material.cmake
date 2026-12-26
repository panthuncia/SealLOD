# Regression tests of the 2026-12-26 review, round 3, area material (a material from its source to a pixel). CPU only; every executable
# links the renderer, whose importers are under test. rev_test_support.h (tests/Regression) gives them their folder and scheduler.
set(_regression_material_dir "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression")

function(_regression_material_test number behaviour)
  set(_target "Regression_material_${behaviour}")
  add_executable(${_target} "${_regression_material_dir}/material_${behaviour}.cpp")
  target_link_libraries(${_target} PRIVATE BasicRenderer ORGMaterials::Core nlohmann_json::nlohmann_json)
  target_include_directories(${_target} PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src" "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression")
  target_compile_features(${_target} PRIVATE cxx_std_23)
  target_compile_definitions(${_target} PRIVATE NOMINMAX _UNICODE UNICODE)
  if(MSVC)
    target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
  endif()
  set(_test "Regression_material_${number}_${behaviour}")
  add_test(NAME ${_test} COMMAND ${_target})
  set(_dlls "${BASICRENDERER_OUTPUT_ROOT}")
  if(BASICRENDERER_TEST_RUNTIME_DIR)
    set(_dlls "${BASICRENDERER_TEST_RUNTIME_DIR}")
    set_tests_properties(${_test} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
  endif()
  # USD's plugin descriptions, as Regression_clodbuild_usd-source-change.
  set_tests_properties(${_test} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60
    ENVIRONMENT "PXR_PLUGINPATH_NAME=${BASICRENDERER_OUTPUT_ROOT}/usd"
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_dlls}")
endfunction()

_regression_material_test(1 usd_textures_beside_their_layer)
_regression_material_test(3 gltf_ior_zero_is_fully_reflective)
