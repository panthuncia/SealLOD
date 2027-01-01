# Review 2026-12-26, round 6, area screen.
# Modelled on BasicRenderer/BasicRenderer/tests/Regression/cmake/orgres.cmake (Regression_orgres_warp).
if(WIN32)
    set(_screen6_wind "${BR_REGRESSION_ROOT}/Plugins/ProceduralWind")
    find_library(REGRESSION_SCREEN_PIX_RUNTIME NAMES WinPixEventRuntime HINTS "${BR_REGRESSION_ROOT}/BasicRenderer")

    # The test includes src/ProceduralWindExtension.cpp, whose own object the linker then leaves in the module's library.
    add_executable(Regression_screen6_WindField "${_screen6_wind}/tests/Regression/screen6_WindField.cpp")
    target_compile_features(Regression_screen6_WindField PRIVATE cxx_std_23)
    target_compile_definitions(Regression_screen6_WindField PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_include_directories(Regression_screen6_WindField PRIVATE "${_screen6_wind}/src")
    if(MSVC)
        target_compile_options(Regression_screen6_WindField PRIVATE /utf-8)
    endif()
    target_link_libraries(Regression_screen6_WindField PRIVATE ProceduralWind::Module BasicRHI::BasicRHI d3d12 dxgi)
    if(TARGET BasicRHI::StreamlineStubs)
        target_link_libraries(Regression_screen6_WindField PRIVATE BasicRHI::StreamlineStubs)
    endif()
    if(REGRESSION_SCREEN_PIX_RUNTIME)
        target_link_libraries(Regression_screen6_WindField PRIVATE "${REGRESSION_SCREEN_PIX_RUNTIME}")
    endif()
    set(_screen6_pix_dll "${BR_REGRESSION_ROOT}/BasicRenderer/WinPixEventRuntime.dll")
    if(EXISTS "${_screen6_pix_dll}")
        add_custom_command(TARGET Regression_screen6_WindField POST_BUILD
            COMMAND ${CMAKE_COMMAND} "-DTO=$<TARGET_FILE_DIR:Regression_screen6_WindField>"
                -P "${BR_REGRESSION_ROOT}/ORGModuleServices/cmake/StageFiles.cmake" "${_screen6_pix_dll}" VERBATIM)
    endif()
    foreach(_screen6_id IN ITEMS 3 4)
        add_test(NAME Regression_screen6_${_screen6_id} COMMAND Regression_screen6_WindField screen-${_screen6_id})
        set_tests_properties(Regression_screen6_${_screen6_id} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    endforeach()
    add_test(NAME Regression_wind_first_frame COMMAND Regression_screen6_WindField first-frame)
    set_tests_properties(Regression_wind_first_frame PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    add_test(NAME Regression_wind_growth COMMAND Regression_screen6_WindField growth)
    set_tests_properties(Regression_wind_growth PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
    add_test(NAME Regression_wind_reach COMMAND Regression_screen6_WindField reach) # CPU only
    set_tests_properties(Regression_wind_reach PROPERTIES TIMEOUT 30)
endif()
