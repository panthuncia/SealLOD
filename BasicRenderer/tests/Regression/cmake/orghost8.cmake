# Review round 8, area orghost (OpenRenderGraph's host, contributors and relocation; ORGModuleServices' versioned buffers). Include from
# the SARP root CMakeLists.txt after add_subdirectory(BasicRenderer). Modelled on round7/orgres.cmake and, for the CPU test, on
# ORGBufferBuildTests in ORGModuleServices/tests/Buffers/CMakeLists.txt.
if(WIN32)
    set(_regression8_orghost_br "${BR_REGRESSION_ROOT}")
    set(_regression8_orghost_org "${_regression8_orghost_br}/OpenRenderGraph")
    set(_regression8_orghost_oms "${_regression8_orghost_br}/ORGModuleServices")
    find_library(REVIEW8_ORGHOST_PIX_RUNTIME NAMES WinPixEventRuntime HINTS "${_regression8_orghost_br}/BasicRenderer")

    add_executable(Regression_orghost8_host "${_regression8_orghost_org}/tests/Regression/orghost8_host.cpp")
    target_include_directories(Regression_orghost8_host PRIVATE "${_regression8_orghost_org}/src/include")

    # The pool and the build are compiled here with the stand-in for BackingPoolBinding.cpp, which would look into the backings' buffers:
    # the test's are only pointers. So it links OpenRenderGraph for its headers, and not ORGModuleServices.
    add_executable(Regression_orghost8_buffer_uploads
        "${_regression8_orghost_oms}/tests/Regression/orghost8_buffer_uploads.cpp"
        "${_regression8_orghost_oms}/tests/Buffers/NoBufferBinding.cpp"
        "${_regression8_orghost_oms}/src/BackingPool.cpp"
        "${_regression8_orghost_oms}/src/BufferImage.cpp"
        "${_regression8_orghost_oms}/src/BufferJournal.cpp"
        "${_regression8_orghost_oms}/src/VersionedBufferBuild.cpp")
    target_include_directories(Regression_orghost8_buffer_uploads PRIVATE "${_regression8_orghost_oms}/include")

    foreach(_regression8_orghost_target IN ITEMS Regression_orghost8_host Regression_orghost8_buffer_uploads)
        target_compile_features(${_regression8_orghost_target} PRIVATE cxx_std_23)
        target_compile_definitions(${_regression8_orghost_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
        if(MSVC)
            target_compile_options(${_regression8_orghost_target} PRIVATE /utf-8)
        endif()
        target_link_libraries(${_regression8_orghost_target} PRIVATE OpenRenderGraph BasicRHI::BasicRHI d3d12 dxgi)
        if(TARGET BasicRHI::StreamlineStubs)
            target_link_libraries(${_regression8_orghost_target} PRIVATE BasicRHI::StreamlineStubs)
        endif()
        if(REVIEW8_ORGHOST_PIX_RUNTIME)
            target_link_libraries(${_regression8_orghost_target} PRIVATE "${REVIEW8_ORGHOST_PIX_RUNTIME}")
        endif()
        if(EXISTS "${_regression8_orghost_br}/BasicRenderer/WinPixEventRuntime.dll")
            add_custom_command(TARGET ${_regression8_orghost_target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_regression8_orghost_br}/BasicRenderer/WinPixEventRuntime.dll"
                    "$<TARGET_FILE_DIR:${_regression8_orghost_target}>" VERBATIM)
        endif()
    endforeach()

    # F1 kept_recording, F4 export, F5 extents, F6 foreign_order. All need WARP (GPU).
    foreach(_regression8_orghost_case IN ITEMS kept_recording export extents foreign_order)
        add_test(NAME Regression_orghost8_${_regression8_orghost_case} COMMAND Regression_orghost8_host ${_regression8_orghost_case})
        set_tests_properties(Regression_orghost8_${_regression8_orghost_case} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    endforeach()
    # F7, CPU only.
    add_test(NAME Regression_orghost8_buffer_uploads COMMAND Regression_orghost8_buffer_uploads)
    set_tests_properties(Regression_orghost8_buffer_uploads PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
endif()
