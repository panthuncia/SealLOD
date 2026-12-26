# Review 2026-12-26, round 6, area rhivk.
# Modelled on Regression_rhivk_* (agents/rhivk.cmake). It opens two small windows and presents a few times on a Vulkan device.
if(WIN32)
    add_executable(Regression_rhivk6_PresentationLayerFrameWait
        "${BR_REGRESSION_ROOT}/BasicRHI/tests/Regression/rhivk6_PresentationLayerFrameWait.cpp")
    target_compile_features(Regression_rhivk6_PresentationLayerFrameWait PRIVATE cxx_std_20)
    target_compile_definitions(Regression_rhivk6_PresentationLayerFrameWait PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(Regression_rhivk6_PresentationLayerFrameWait PRIVATE BasicRHI::BasicRHI)
    # As basicrhi_link_test_host.
    if(TARGET BasicRHIStreamlineStubs)
        target_link_libraries(Regression_rhivk6_PresentationLayerFrameWait PRIVATE BasicRHI::StreamlineStubs)
    endif()
    add_test(NAME Regression_rhivk6_F1 COMMAND Regression_rhivk6_PresentationLayerFrameWait)
    set_tests_properties(Regression_rhivk6_F1 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
endif()
