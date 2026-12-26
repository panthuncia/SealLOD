# Tests of the open defect rows, area core.
find_package(Threads REQUIRED)
find_package(spdlog CONFIG REQUIRED)

# CPU: the async state graph alone.
if(TARGET ORGModuleServices::AsyncStateGraph)
    add_executable(Regression_d284_cycle_wakes "${BR_REGRESSION_ROOT}/ORGModuleServices/tests/Regression/d284_cycle_wakes.cpp")
    target_compile_features(Regression_d284_cycle_wakes PRIVATE cxx_std_23)
    target_compile_definitions(Regression_d284_cycle_wakes PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(Regression_d284_cycle_wakes PRIVATE Threads::Threads ORGModuleServices::AsyncStateGraph spdlog::spdlog)
    add_test(NAME Regression_d284_cycle_wakes COMMAND Regression_d284_cycle_wakes)
    set_tests_properties(Regression_d284_cycle_wakes PROPERTIES TIMEOUT 30)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_d284_cycle_wakes PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    elseif(WIN32)
        set_tests_properties(Regression_d284_cycle_wakes PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
    endif()
endif()

# CPU: the renderer's task scheduler.
if(TARGET BasicRenderer)
    add_executable(Regression_d277_blocking_io_shutdown "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/d277_blocking_io_shutdown.cpp")
    target_compile_features(Regression_d277_blocking_io_shutdown PRIVATE cxx_std_23)
    target_compile_definitions(Regression_d277_blocking_io_shutdown PRIVATE NOMINMAX)
    target_link_libraries(Regression_d277_blocking_io_shutdown PRIVATE BasicRenderer)
    add_test(NAME Regression_d277_blocking_io_shutdown COMMAND Regression_d277_blocking_io_shutdown)
    set_tests_properties(Regression_d277_blocking_io_shutdown PROPERTIES TIMEOUT 45)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(Regression_d277_blocking_io_shutdown PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    elseif(WIN32)
        set_tests_properties(Regression_d277_blocking_io_shutdown PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
    endif()
endif()

# GPU (WARP): the graph host.
if(WIN32)
    find_library(REGRESSION_ORGRES_PIX_RUNTIME NAMES WinPixEventRuntime HINTS "${BR_REGRESSION_ROOT}/BasicRenderer")
    add_executable(Regression_d285_failed_build_lookup "${BR_REGRESSION_ROOT}/OpenRenderGraph/tests/Regression/d285_failed_build_lookup.cpp")
    target_compile_features(Regression_d285_failed_build_lookup PRIVATE cxx_std_23)
    target_compile_definitions(Regression_d285_failed_build_lookup PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_include_directories(Regression_d285_failed_build_lookup PRIVATE "${BR_REGRESSION_ROOT}/OpenRenderGraph/src/include")
    if(MSVC)
        target_compile_options(Regression_d285_failed_build_lookup PRIVATE /utf-8)
    endif()
    target_link_libraries(Regression_d285_failed_build_lookup PRIVATE OpenRenderGraph BasicRHI::BasicRHI d3d12 dxgi)
    if(TARGET BasicRHI::StreamlineStubs)
        target_link_libraries(Regression_d285_failed_build_lookup PRIVATE BasicRHI::StreamlineStubs)
    endif()
    if(REGRESSION_ORGRES_PIX_RUNTIME)
        target_link_libraries(Regression_d285_failed_build_lookup PRIVATE "${REGRESSION_ORGRES_PIX_RUNTIME}")
    endif()
    if(EXISTS "${BR_REGRESSION_ROOT}/BasicRenderer/WinPixEventRuntime.dll")
        add_custom_command(TARGET Regression_d285_failed_build_lookup POST_BUILD
            COMMAND ${CMAKE_COMMAND} "-DTO=$<TARGET_FILE_DIR:Regression_d285_failed_build_lookup>"
                -P "${BR_REGRESSION_ROOT}/ORGModuleServices/cmake/StageFiles.cmake" "${BR_REGRESSION_ROOT}/BasicRenderer/WinPixEventRuntime.dll" VERBATIM)
    endif()
    add_test(NAME Regression_d285_failed_build_lookup COMMAND Regression_d285_failed_build_lookup)
    set_tests_properties(Regression_d285_failed_build_lookup PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
endif()
