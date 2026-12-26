# Tests of the open defect rows, area material. CPU only.
set(_drows_material_br "${BR_REGRESSION_ROOT}")

# The material graph: only the materials module's core.
foreach(_name dw189_interior_needs_a_slab dp2_shared_lazy_branch)
    set(_target "Regression_${_name}")
    add_executable(${_target} "${_drows_material_br}/Plugins/Materials/tests/Regression/${_name}.cpp")
    target_link_libraries(${_target} PRIVATE ORGMaterials::Core)
    add_test(NAME ${_target} COMMAND ${_target})
    set_tests_properties(${_target} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endforeach()

# The importers: as tests/Regression/cmake/matcore6.cmake.
set(_drows_material_output "${CMAKE_BINARY_DIR}/BasicRenderer")
if(BASICRENDERER_OUTPUT_ROOT)
    set(_drows_material_output "${BASICRENDERER_OUTPUT_ROOT}")
endif()
set(_drows_material_runtime "${_drows_material_output}")
if(BASICRENDERER_TEST_RUNTIME_DIR)
    set(_drows_material_runtime "${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
foreach(_name dw235_gltf_thickness_texture d258_usd_headless_material_fields)
    set(_target "Regression_${_name}")
    add_executable(${_target} "${_drows_material_br}/BasicRenderer/tests/Regression/${_name}.cpp")
    target_link_libraries(${_target} PRIVATE BasicRenderer ORGMaterials::Core nlohmann_json::nlohmann_json)
    target_include_directories(${_target} PRIVATE "${_drows_material_br}/BasicRenderer/src" "${_drows_material_br}/BasicRenderer/tests/Regression")
    target_compile_definitions(${_target} PRIVATE _UNICODE UNICODE)
    add_test(NAME ${_target} COMMAND ${_target})
    set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${_drows_material_runtime}" SKIP_RETURN_CODE 77 TIMEOUT 60
        ENVIRONMENT "PXR_PLUGINPATH_NAME=${_drows_material_output}/usd"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_drows_material_runtime}")
endforeach()

foreach(_target Regression_dw189_interior_needs_a_slab Regression_dp2_shared_lazy_branch Regression_dw235_gltf_thickness_texture
    Regression_d258_usd_headless_material_fields)
    target_compile_features(${_target} PRIVATE cxx_std_23)
    target_compile_definitions(${_target} PRIVATE NOMINMAX)
    if(MSVC)
        target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
    endif()
endforeach()
