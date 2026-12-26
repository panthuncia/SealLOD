# Tests of the 2026-12-26 review, round 2, area parity (BasicRHI's two backends against each other). Include it after BasicRHI, as the
# round 1 fragments (BasicRenderer/BasicRenderer/tests/Regression/cmake/rhivk.cmake). It makes a Vulkan device and submits nothing.
set(_parity_dir "${BR_REGRESSION_ROOT}/BasicRHI/tests/Regression")

add_executable(Regression_parity_VulkanDrawBarrierStages "${_parity_dir}/parity_vulkan_draw_barrier_stages.cpp")
target_link_libraries(Regression_parity_VulkanDrawBarrierStages PRIVATE BasicRHI::BasicRHI)
if(TARGET BasicRHIStreamlineStubs)
    target_link_libraries(Regression_parity_VulkanDrawBarrierStages PRIVATE BasicRHI::StreamlineStubs)
endif()
target_compile_features(Regression_parity_VulkanDrawBarrierStages PRIVATE cxx_std_20)
add_test(NAME Regression_parity_1 COMMAND Regression_parity_VulkanDrawBarrierStages)
set_tests_properties(Regression_parity_1 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
