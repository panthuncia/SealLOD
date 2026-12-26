# Regression tests of the 2026-12-26 review, area rhivk (BasicRHI: the Vulkan backend, the SPIR-V lowering and the allocator).
# Modelled on BasicRenderer/BasicRHI/CMakeLists.txt: BasicRHIAllocatorDefragmentSmoke (the allocator tests) and
# BasicRHIPresentationLayerSmoke (the present test, which plays Streamline through its own exports).
# Include it after BasicRHI. All of these make a Vulkan device; only the present test submits anything.

set(_regression_rhivk_dir "${BR_REGRESSION_ROOT}/BasicRHI/tests/Regression")

add_executable(Regression_rhivk_Allocator "${_regression_rhivk_dir}/rhivk_Allocator.cpp")
target_link_libraries(Regression_rhivk_Allocator PRIVATE BasicRHI::BasicRHI)
# As basicrhi_link_test_host.
if(TARGET BasicRHIStreamlineStubs)
    target_link_libraries(Regression_rhivk_Allocator PRIVATE BasicRHI::StreamlineStubs)
endif()
set(_regression_rhivk_targets Regression_rhivk_Allocator)

foreach(_finding F2 F3 F4 F5 F6 F7 F11 F12)
    add_test(NAME Regression_rhivk_${_finding} COMMAND Regression_rhivk_Allocator ${_finding})
    set_tests_properties(Regression_rhivk_${_finding} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endforeach()

# sl.h and slShutdown (which the executable exports) come from the stubs library.
if(TARGET BasicRHIStreamlineStubs)
    add_executable(Regression_rhivk_PresentAfterFailedAcquire "${_regression_rhivk_dir}/rhivk_PresentAfterFailedAcquire.cpp")
    target_link_libraries(Regression_rhivk_PresentAfterFailedAcquire PRIVATE BasicRHI::BasicRHI BasicRHI::StreamlineStubs)
    add_test(NAME Regression_rhivk_F1 COMMAND Regression_rhivk_PresentAfterFailedAcquire)
    set_tests_properties(Regression_rhivk_F1 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    list(APPEND _regression_rhivk_targets Regression_rhivk_PresentAfterFailedAcquire)
else()
    message(WARNING "Regression_rhivk_F1 is not built: BasicRHI has no Streamline headers here")
endif()

foreach(_target ${_regression_rhivk_targets})
    target_compile_features(${_target} PRIVATE cxx_std_20)
endforeach()

# F8 needs a compute shader: BasicRHIPipelineCacheSmoke's empty one, compiled as BasicRHI/CMakeLists.txt compiles it.
include("${BR_REGRESSION_ROOT}/BasicRHI/cmake/BasicRHIShaderFlags.cmake")
set(_regression_rhivk_spirv "${CMAKE_CURRENT_BINARY_DIR}/regression_rhivk_spirv")
basicrhi_compile_spirv(OUTPUT "${_regression_rhivk_spirv}/CSMain.spv"
    SOURCE "${BR_REGRESSION_ROOT}/BasicRHI/tests/pipeline_cache/PipelineCacheSmoke.hlsl"
    ENTRY CSMain PROFILE cs_6_6 DEFINES THREADS=1)
add_executable(Regression_rhivk_DispatchIndirectCount "${_regression_rhivk_dir}/rhivk_DispatchIndirectCount.cpp" "${_regression_rhivk_spirv}/CSMain.spv")
target_link_libraries(Regression_rhivk_DispatchIndirectCount PRIVATE BasicRHI::BasicRHI)
if(TARGET BasicRHIStreamlineStubs)
    target_link_libraries(Regression_rhivk_DispatchIndirectCount PRIVATE BasicRHI::StreamlineStubs)
endif()
target_compile_definitions(Regression_rhivk_DispatchIndirectCount PRIVATE REGRESSION_RHIVK_SPIRV_DIR="${_regression_rhivk_spirv}")
target_compile_features(Regression_rhivk_DispatchIndirectCount PRIVATE cxx_std_20)
add_test(NAME Regression_rhivk_F8 COMMAND Regression_rhivk_DispatchIndirectCount)
set_tests_properties(Regression_rhivk_F8 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
