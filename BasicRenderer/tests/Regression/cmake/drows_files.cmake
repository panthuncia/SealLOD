# Tests of defect rows of the texture, upload and import files. CPU only: no device is made.
# Modelled on tests/Regression/cmake/{light,rev}.cmake.

if(NOT TARGET nlohmann_json::nlohmann_json)
    find_package(nlohmann_json CONFIG REQUIRED)
endif()

# _regression_drows_files_test(<name> <libraries...>): tests/Regression/<name>.cpp
function(_regression_drows_files_test name)
    set(_target "Regression_${name}")
    set(_root "${BR_REGRESSION_ROOT}/BasicRenderer")
    add_executable(${_target} "${_root}/tests/Regression/${name}.cpp")
    target_link_libraries(${_target} PRIVATE ${ARGN})
    target_compile_features(${_target} PRIVATE cxx_std_23)
    target_compile_definitions(${_target} PRIVATE NOMINMAX _UNICODE UNICODE)
    set(_libraries ${ARGN})
    if("BasicRenderer" IN_LIST _libraries)
        # Renderer-private headers: the library's own include directories.
        target_include_directories(${_target} PRIVATE "${_root}/src" "${_root}/tests/Regression"
            $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
    endif()
    if(MSVC)
        target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj /utf-8)
    endif()
    add_test(NAME ${_target} COMMAND ${_target})
    set(_dlls "${BASICRENDERER_OUTPUT_ROOT}")
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set(_dlls "${BASICRENDERER_TEST_RUNTIME_DIR}")
        set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
    # USD's plugin descriptions, as Regression_rev_*.
    set_tests_properties(${_target} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60
        ENVIRONMENT "PXR_PLUGINPATH_NAME=${BASICRENDERER_OUTPUT_ROOT}/usd;TRACY_ONLY_LOCALHOST=1"
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_dlls}")
endfunction()

_regression_drows_files_test(d241_texture_clamp_mode BasicRenderer nlohmann_json::nlohmann_json)
_regression_drows_files_test(d259_load_only_coverage BasicRenderer)
_regression_drows_files_test(d278_upload_pitch BasicRHI::BasicRHI)
_regression_drows_files_test(d282_environment_caches BasicRenderer)
_regression_drows_files_test(d283_texture_cache_check BasicRenderer)
