# Tests of the 2026-12-26 review, round 6, area matrt.
set(_regression_matrt6_br "${BR_REGRESSION_ROOT}/BasicRenderer")

function(_regression_matrt6_program target source)
    add_executable(${target} "${source}")
    target_compile_features(${target} PRIVATE cxx_std_23)
    target_compile_definitions(${target} PRIVATE NOMINMAX _UNICODE UNICODE)
    target_link_libraries(${target} PRIVATE ${ARGN})
    # The texture pipeline's internal headers (TexturePipelineStages.h, TextureProcessingManager.h).
    target_include_directories(${target} PRIVATE "${_regression_matrt6_br}/src")
    if(MSVC)
        target_compile_options(${target} PRIVATE /Zc:preprocessor /EHsc /bigobj /utf-8)
    endif()
endfunction()

function(_regression_matrt6_test name target)
    add_test(NAME ${name} COMMAND ${target} ${ARGN})
    set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    # The renderer's DLLs.
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${name} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    elseif(BASICRENDERER_OUTPUT_ROOT)
        set_tests_properties(${name} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    else()
        set_tests_properties(${name} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
    endif()
endfunction()

# BasicRenderer finds KTX in its own directory scope, where the imported target is not visible from the root.
if(TARGET BasicRenderer AND NOT TARGET KTX::ktx)
    find_package(Ktx CONFIG QUIET)
endif()
if(TARGET BasicRenderer AND TARGET KTX::ktx)
    _regression_matrt6_program(Regression_matrt6_ktx2_shared_transcode "${_regression_matrt6_br}/tests/Regression/matrt6_ktx2_shared_transcode.cpp"
        BasicRenderer KTX::ktx)
    _regression_matrt6_test(Regression_matrt6_F8_ktx2 Regression_matrt6_ktx2_shared_transcode)
endif()
