# Round 8 of the 2026-12-26 review, area import (assets from file to renderer objects). CPU only: no device is made. Include it where SARP's
# targets exist (the end of SARP's CMakeLists.txt). Modelled on BasicRenderer/BasicRenderer/tests/Regression/cmake/asset.cmake, whose test
# support the BasicRenderer tests share.
if(WIN32 AND TARGET BasicRenderer)
    set(_import8_br "${BR_REGRESSION_ROOT}")
    if(BASICRENDERER_OUTPUT_ROOT)
        set(_import8_output "${BASICRENDERER_OUTPUT_ROOT}")
    else()
        set(_import8_output "${CMAKE_BINARY_DIR}/BasicRenderer")
    endif()

    # _import8_test(<name> [cases...]): one program, one test per case (or one without an argument).
    function(_import8_test name)
        set(_target "Regression_import8_${name}")
        add_executable(${_target} "${_import8_br}/BasicRenderer/tests/Regression/import8_${name}.cpp")
        target_link_libraries(${_target} PRIVATE BasicRenderer nlohmann_json::nlohmann_json)
        if(TARGET Microsoft::DirectXTex)
            target_link_libraries(${_target} PRIVATE Microsoft::DirectXTex)
        endif()
        # Renderer-private headers: the library's own include directories.
        target_include_directories(${_target} PRIVATE "${_import8_br}/BasicRenderer/src" "${_import8_br}/BasicRenderer/tests/Regression"
            $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
        target_compile_features(${_target} PRIVATE cxx_std_23)
        target_compile_definitions(${_target} PRIVATE NOMINMAX _UNICODE UNICODE)
        if(MSVC)
            target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
        endif()
        set(_tests "${_target}")
        if(ARGN)
            set(_tests)
            foreach(_case IN LISTS ARGN)
                add_test(NAME "${_target}_${_case}" COMMAND ${_target} ${_case})
                list(APPEND _tests "${_target}_${_case}")
            endforeach()
        else()
            add_test(NAME ${_target} COMMAND ${_target})
        endif()
        set(_dlls "${_import8_output}")
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set(_dlls "${BASICRENDERER_TEST_RUNTIME_DIR}")
            set_tests_properties(${_tests} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
        endif()
        # USD's plugin descriptions.
        set_tests_properties(${_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30
            ENVIRONMENT "PXR_PLUGINPATH_NAME=${_import8_output}/usd;TRACY_ONLY_LOCALHOST=1"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_dlls}")
    endfunction()

    _import8_test(usd_stage instancer_placement instancer_visibility scenegraph_instances mesh_variant uncovered_faces no_points same_content)
    _import8_test(usd_skeleton_animation assembly joint_order stage_time inherited_source default_values rest_pose)
    _import8_test(gltf_channel_lengths)
    _import8_test(glb_meshopt_fallback)
    _import8_test(gray_base_color)
endif()
