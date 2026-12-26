# Round 6 of the 2026-12-26 review, area bruse (BasicRenderer's use of its libraries). CPU only; the manifest test runs DXC.
set(_bruse_br "${BR_REGRESSION_ROOT}")
set(_bruse_tests "${_bruse_br}/BasicRenderer/tests/Regression")

foreach(_name indirect_root_failure indirect_capacity_window superseded_recompile manifest_replay)
    set(_target Regression_bruse6_${_name})
    add_executable(${_target} "${_bruse_tests}/bruse6_${_name}.cpp")
    target_link_libraries(${_target} PRIVATE BasicRenderer)
    target_compile_features(${_target} PRIVATE cxx_std_23)
    target_compile_definitions(${_target} PRIVATE NOMINMAX)
    # Renderer-private headers: the library's own include directories.
    target_include_directories(${_target} PRIVATE "${_bruse_br}/BasicRenderer/src" "${_bruse_tests}"
        $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
    add_test(NAME ${_target} COMMAND ${_target})
    set_tests_properties(${_target} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    if(WIN32)
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_target} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
        endif()
    endif()
endforeach()
