# Review round 3, area frame. Modelled on BasicRenderer/BasicRenderer/tests/Regression/cmake/rhivk.cmake
# (Regression_rhivk_PresentAfterFailedAcquire, which plays Streamline through its own exports too).
# Include it after BasicRHI. The test makes a Vulkan device and shows a small window for a moment.

# sl.h and slShutdown (which the executable exports) come from the stubs library.
if(TARGET BasicRHIStreamlineStubs)
    add_executable(Regression_frame_MinimizedSwapchain "${BR_REGRESSION_ROOT}/BasicRHI/tests/Regression/frame_MinimizedSwapchain.cpp")
    target_link_libraries(Regression_frame_MinimizedSwapchain PRIVATE BasicRHI::BasicRHI BasicRHI::StreamlineStubs)
    target_compile_features(Regression_frame_MinimizedSwapchain PRIVATE cxx_std_20)
    add_test(NAME Regression_frame_MinimizedSwapchain COMMAND Regression_frame_MinimizedSwapchain)
    set_tests_properties(Regression_frame_MinimizedSwapchain PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
else()
    message(WARNING "Regression_frame_MinimizedSwapchain is not built: BasicRHI has no Streamline headers here")
endif()

# The size of a texture with castable formats, and failed size queries (D3D12, and Vulkan where there is one). No GPU work.
if(WIN32)
    add_executable(Regression_frame_CastableTextureSize "${BR_REGRESSION_ROOT}/BasicRHI/tests/Regression/frame_CastableTextureSize.cpp")
    target_compile_features(Regression_frame_CastableTextureSize PRIVATE cxx_std_20)
    target_include_directories(Regression_frame_CastableTextureSize PRIVATE "${BR_REGRESSION_ROOT}/BasicRHI")
    target_link_libraries(Regression_frame_CastableTextureSize PRIVATE BasicRHI::BasicRHI)
    basicrhi_link_test_host(Regression_frame_CastableTextureSize)
    add_test(NAME Regression_frame_CastableTextureSize COMMAND Regression_frame_CastableTextureSize)
    set_tests_properties(Regression_frame_CastableTextureSize PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endif()

# OpenRenderGraph tests of this area on WARP, one executable each. Modelled on orgres.cmake.
set(_regression_frame_org "${BR_REGRESSION_ROOT}/OpenRenderGraph")
find_library(REGRESSION_FRAME_PIX_RUNTIME NAMES WinPixEventRuntime HINTS "${BR_REGRESSION_ROOT}/BasicRenderer")
foreach(_regression_name IN ITEMS PointOfReplacedGraph ThrowingSubmission OverlappingCopies)
    set(_regression_target Regression_frame_${_regression_name})
    add_executable(${_regression_target} "${_regression_frame_org}/tests/Regression/frame_${_regression_name}.cpp")
    target_compile_features(${_regression_target} PRIVATE cxx_std_23)
    target_compile_definitions(${_regression_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_include_directories(${_regression_target} PRIVATE "${_regression_frame_org}/src/include")
    if(MSVC)
        target_compile_options(${_regression_target} PRIVATE /utf-8)
    endif()
    target_link_libraries(${_regression_target} PRIVATE OpenRenderGraph BasicRHI::BasicRHI d3d12 dxgi)
    if(TARGET BasicRHI::StreamlineStubs)
        target_link_libraries(${_regression_target} PRIVATE BasicRHI::StreamlineStubs)
    endif()
    if(REGRESSION_FRAME_PIX_RUNTIME)
        target_link_libraries(${_regression_target} PRIVATE "${REGRESSION_FRAME_PIX_RUNTIME}")
    endif()
    if(EXISTS "${BR_REGRESSION_ROOT}/BasicRenderer/WinPixEventRuntime.dll")
        add_custom_command(TARGET ${_regression_target} POST_BUILD
            COMMAND ${CMAKE_COMMAND} "-DTO=$<TARGET_FILE_DIR:${_regression_target}>"
                -P "${BR_REGRESSION_ROOT}/ORGModuleServices/cmake/StageFiles.cmake" "${BR_REGRESSION_ROOT}/BasicRenderer/WinPixEventRuntime.dll" VERBATIM)
    endif()
    add_test(NAME ${_regression_target} COMMAND ${_regression_target})
    set_tests_properties(${_regression_target} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endforeach()
