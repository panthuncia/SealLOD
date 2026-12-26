# Round 6 of the 2026-12-26 review, area matcore. CPU only.
set(_matcore_br "${BR_REGRESSION_ROOT}")

# The material graph: only the materials module's core.
add_executable(Regression_matcore6_core "${_matcore_br}/Plugins/Materials/tests/Regression/matcore6_core.cpp")
target_link_libraries(Regression_matcore6_core PRIVATE ORGMaterials::Core)
add_test(NAME Regression_matcore6_1_divided_coordinate_feedback COMMAND Regression_matcore6_core 1)
add_test(NAME Regression_matcore6_6_stochastic_image_seams COMMAND Regression_matcore6_core 6)
set_tests_properties(Regression_matcore6_1_divided_coordinate_feedback Regression_matcore6_6_stochastic_image_seams PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)

# The USD importer: as tests/Regression/cmake/material.cmake.
add_executable(Regression_matcore6_usd_network "${_matcore_br}/BasicRenderer/tests/Regression/matcore6_usd_network.cpp")
target_link_libraries(Regression_matcore6_usd_network PRIVATE BasicRenderer ORGMaterials::Core nlohmann_json::nlohmann_json)
target_include_directories(Regression_matcore6_usd_network PRIVATE "${_matcore_br}/BasicRenderer/src" "${_matcore_br}/BasicRenderer/tests/Regression")
target_compile_definitions(Regression_matcore6_usd_network PRIVATE _UNICODE UNICODE)

foreach(_target Regression_matcore6_core Regression_matcore6_usd_network)
    target_compile_features(${_target} PRIVATE cxx_std_23)
    target_compile_definitions(${_target} PRIVATE NOMINMAX)
    if(MSVC)
        target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
    endif()
endforeach()

# Both are set in BasicRenderer's scope only; from the SARP root its output directory is the runtime folder.
set(_matcore_output "${CMAKE_BINARY_DIR}/BasicRenderer")
if(BASICRENDERER_OUTPUT_ROOT)
    set(_matcore_output "${BASICRENDERER_OUTPUT_ROOT}")
endif()
set(_matcore_runtime "${_matcore_output}")
if(BASICRENDERER_TEST_RUNTIME_DIR)
    set(_matcore_runtime "${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
foreach(_case "2;data_image_tagged_srgb" "3;image_color_space_kept" "4;constant_color_space" "5;standard_surface_default_radius")
    list(GET _case 0 _number)
    list(GET _case 1 _name)
    set(_test "Regression_matcore6_${_number}_${_name}")
    add_test(NAME ${_test} COMMAND Regression_matcore6_usd_network ${_number})
    set_tests_properties(${_test} PROPERTIES WORKING_DIRECTORY "${_matcore_runtime}" SKIP_RETURN_CODE 77 TIMEOUT 60
        ENVIRONMENT "PXR_PLUGINPATH_NAME=${_matcore_output}/usd"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_matcore_runtime}")
endforeach()
