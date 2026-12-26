# Review round 5, area hhost. Include after BasicRenderer and SARPRendererHostCore are defined (SARP: at the end of CMakeLists.txt).
if(NOT DEFINED BR_REGRESSION_ROOT)
    set(BR_REGRESSION_ROOT "${CMAKE_SOURCE_DIR}/BasicRenderer")
endif()

function(_regression_hhost_program name source)
    set(_target Regression_hhost_${name})
    add_executable(${_target} "${source}")
    target_compile_features(${_target} PRIVATE cxx_std_23)
    target_compile_definitions(${_target} PRIVATE NOMINMAX _UNICODE UNICODE)
    target_link_libraries(${_target} PRIVATE ${ARGN})
    if(MSVC)
        target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj /utf-8)
    endif()
    add_test(NAME ${_target} COMMAND ${_target})
    set_tests_properties(${_target} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    elseif(BASICRENDERER_OUTPUT_ROOT)
        set_tests_properties(${_target} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    else()
        set_tests_properties(${_target} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
    endif()
endfunction()

if(TARGET BasicRenderer AND NOT TARGET Regression_hhost_recipe_pack_kept)
    _regression_hhost_program(recipe_pack_kept
        "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/hhost_recipe_pack_kept.cpp" BasicRenderer)
endif()

if(TARGET SARPRendererHostCore AND NOT TARGET Regression_hhost_archive_order)
    # The resolver's own headers (<SARP root>/src) come with SARPRendererHostCore, as for GameFileVersionTests.
    _regression_hhost_program(archive_order "${BR_REGRESSION_ROOT}/../tests/Regression/hhost_archive_order.cpp"
        SARPRendererHostCore lz4::lz4 ZLIB::ZLIB)
endif()
