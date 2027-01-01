# Round 2 of the 2026-12-26 review, area seq (sequences of change: settings, rebuilds, reloads). CPU only: no device is made.
# Modelled on tests/Regression/cmake/bruse.cmake. Every executable links the renderer library, whose target is BasicRenderer.

set(_regression_seq_dir "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression")

foreach(_test technique_toggle_keeps_place raster_settings_survive_path_tracing rvt_rebuilds_path_tracer recipe_setting_sequences
    build_reads_recipe_settings)
    add_executable(Regression_seq_${_test} "${_regression_seq_dir}/seq_${_test}.cpp")
    target_link_libraries(Regression_seq_${_test} PRIVATE BasicRenderer)
    target_compile_features(Regression_seq_${_test} PRIVATE cxx_std_23)
    target_compile_definitions(Regression_seq_${_test} PRIVATE NOMINMAX)
    # Renderer-private headers: the library's own include directories.
    target_include_directories(Regression_seq_${_test} PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src" "${_regression_seq_dir}"
        $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
endforeach()

add_test(NAME Regression_seq_1a_AmbientOcclusionToggle COMMAND Regression_seq_technique_toggle_keeps_place ao)
add_test(NAME Regression_seq_1b_LightGridToggle COMMAND Regression_seq_technique_toggle_keeps_place lightgrid)
add_test(NAME Regression_seq_1c_TerrainRvtToggle COMMAND Regression_seq_technique_toggle_keeps_place rvt)
add_test(NAME Regression_seq_2a_BloomAcrossPathTracing COMMAND Regression_seq_raster_settings_survive_path_tracing bloom)
add_test(NAME Regression_seq_2b_AmbientOcclusionAcrossPathTracing COMMAND Regression_seq_raster_settings_survive_path_tracing ao)
add_test(NAME Regression_seq_2c_LightGridAcrossPathTracing COMMAND Regression_seq_raster_settings_survive_path_tracing lightgrid)
add_test(NAME Regression_seq_2d_TerrainRvtAcrossPathTracing COMMAND Regression_seq_raster_settings_survive_path_tracing rvt)
add_test(NAME Regression_seq_2e_AmbientOcclusionLeavingPathTracing COMMAND Regression_seq_raster_settings_survive_path_tracing ao_same_frame)
add_test(NAME Regression_seq_3_TerrainRvtRebuildsPathTracer COMMAND Regression_seq_rvt_rebuilds_path_tracer)
add_test(NAME Regression_seq_4a_RefusedSettingGoesBack COMMAND Regression_seq_recipe_setting_sequences refused)
add_test(NAME Regression_seq_4b_RefusedSettingGoesBackPathTracing COMMAND Regression_seq_recipe_setting_sequences refused_path_tracing)
add_test(NAME Regression_seq_4c_ChangesValidTogether COMMAND Regression_seq_recipe_setting_sequences order)
add_test(NAME Regression_seq_4d_ChangesValidTogetherReversed COMMAND Regression_seq_recipe_setting_sequences order_reversed)
add_test(NAME Regression_seq_4e_ReyesAcrossPathTracing COMMAND Regression_seq_recipe_setting_sequences reyes)
add_test(NAME Regression_seq_4f_PathTracingAskedAgain COMMAND Regression_seq_recipe_setting_sequences path_tracing_again)
add_test(NAME Regression_seq_5_BuildReadsRecipeSettings COMMAND Regression_seq_build_reads_recipe_settings)
set(_regression_seq_tests Regression_seq_1a_AmbientOcclusionToggle Regression_seq_1b_LightGridToggle Regression_seq_1c_TerrainRvtToggle
    Regression_seq_2a_BloomAcrossPathTracing Regression_seq_2b_AmbientOcclusionAcrossPathTracing Regression_seq_2c_LightGridAcrossPathTracing
    Regression_seq_2d_TerrainRvtAcrossPathTracing Regression_seq_2e_AmbientOcclusionLeavingPathTracing
    Regression_seq_3_TerrainRvtRebuildsPathTracer Regression_seq_4a_RefusedSettingGoesBack Regression_seq_4b_RefusedSettingGoesBackPathTracing Regression_seq_4c_ChangesValidTogether
    Regression_seq_4d_ChangesValidTogetherReversed Regression_seq_4e_ReyesAcrossPathTracing Regression_seq_4f_PathTracingAskedAgain
    Regression_seq_5_BuildReadsRecipeSettings)
set_tests_properties(${_regression_seq_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32)
    set_tests_properties(${_regression_seq_tests} PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_regression_seq_tests} PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
endif()
