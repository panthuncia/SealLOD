# Round 3 of the 2026-12-26 review, area asset (a mesh asset loaded, from file to visible geometry). CPU only: no device is made.
# Modelled on tests/Regression/cmake/rev.cmake, whose test support they share.
set(_regression_asset_dir "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression")

function(_regression_asset_test number behaviour)
  set(_target "Regression_asset_${behaviour}")
  add_executable(${_target} "${_regression_asset_dir}/asset_${behaviour}.cpp")
  target_link_libraries(${_target} PRIVATE BasicRenderer nlohmann_json::nlohmann_json)
  # Renderer-private headers: the library's own include directories.
  target_include_directories(${_target} PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src" "${_regression_asset_dir}"
    "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression" $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
  target_compile_features(${_target} PRIVATE cxx_std_23)
  target_compile_definitions(${_target} PRIVATE NOMINMAX _UNICODE UNICODE)
  if(MSVC)
    target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
  endif()
  set(_test "Regression_asset_${number}_${behaviour}")
  add_test(NAME ${_test} COMMAND ${_target})
  set(_dlls "${BASICRENDERER_OUTPUT_ROOT}")
  if(BASICRENDERER_TEST_RUNTIME_DIR)
    set(_dlls "${BASICRENDERER_TEST_RUNTIME_DIR}")
    set_tests_properties(${_test} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
  endif()
  set_tests_properties(${_test} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_dlls}")
endfunction()

_regression_asset_test(1 skinned_gltf_uses_only_joint_transforms)
_regression_asset_test(2 usd_hard_edges_keep_their_normals)
_regression_asset_test(3 instanced_gltf_follows_its_model)
_regression_asset_test(4 sheared_node_keeps_its_rotation)
_regression_asset_test(5 gltf_escaped_uri_names_its_file)
_regression_asset_test(6 usd_skin_applies_geom_bind_transform)
_regression_asset_test(7 usd_proxy_is_not_drawn_with_render)
_regression_asset_test(8 nif_cut_out_voxels_follow_the_alpha_test)
_regression_asset_test(9 usd_blended_materials_share_the_assembly)
_regression_asset_test(10 usd_skinned_placements_merge)
_regression_asset_test(11 usd_skeleton_slots)
_regression_asset_test(12 cut_out_voxels_follow_the_material)
set_tests_properties(Regression_asset_12_cut_out_voxels_follow_the_material PROPERTIES TIMEOUT 180) # many builds of voxels
