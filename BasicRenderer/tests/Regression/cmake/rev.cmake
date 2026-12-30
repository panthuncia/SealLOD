# Regression tests of the 2026-12-26 review, round 2, area rev (kept recordings, revisions and cache keys). CPU only; every executable
# links the renderer, whose importers form the cache keys under test. Include where BasicRenderer/tests/Regression/cmake/*.cmake are.
set(_regression_rev_dir "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression")

function(_regression_rev_test number behaviour)
  set(_target "Regression_rev_${behaviour}")
  add_executable(${_target} "${_regression_rev_dir}/rev_${behaviour}.cpp")
  target_link_libraries(${_target} PRIVATE BasicRenderer nlohmann_json::nlohmann_json)
  target_include_directories(${_target} PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src" "${_regression_rev_dir}")
  target_compile_features(${_target} PRIVATE cxx_std_23)
  target_compile_definitions(${_target} PRIVATE NOMINMAX _UNICODE UNICODE)
  if(MSVC)
    target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
  endif()
  set(_test "Regression_rev_${number}_${behaviour}")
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

_regression_rev_test(1 replaced_nif_is_imported_again)
_regression_rev_test(2 gltf_buffer_edit_rebuilds_mesh)
_regression_rev_test(3 released_asset_is_loaded_again)
