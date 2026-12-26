# Tests of the 2026-12-26 review, round 7, area rhivk. Include from the SARP root CMakeLists.txt after add_subdirectory(BasicRenderer).
# Modelled on BasicRenderer/BasicRenderer/tests/Regression/cmake/rhivk.cmake (F8). Makes two Vulkan devices; submits nothing.
set(_regression_rhivk7_rhi "${BR_REGRESSION_ROOT}/BasicRHI")
include("${_regression_rhivk7_rhi}/cmake/BasicRHIShaderFlags.cmake")
set(_regression_rhivk7_spirv "${CMAKE_CURRENT_BINARY_DIR}/regression_rhivk7_spirv")
basicrhi_compile_spirv(OUTPUT "${_regression_rhivk7_spirv}/CSMain.spv"
    SOURCE "${_regression_rhivk7_rhi}/tests/pipeline_cache/PipelineCacheSmoke.hlsl"
    ENTRY CSMain PROFILE cs_6_6 DEFINES THREADS=1)
add_executable(Regression_rhivk7_ModuleIdentifierStore
    "${_regression_rhivk7_rhi}/tests/Regression/rhivk7_ModuleIdentifierStore.cpp" "${_regression_rhivk7_spirv}/CSMain.spv")
target_compile_features(Regression_rhivk7_ModuleIdentifierStore PRIVATE cxx_std_20)
target_compile_definitions(Regression_rhivk7_ModuleIdentifierStore PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
    REGRESSION7_RHIVK_SPIRV_DIR="${_regression_rhivk7_spirv}")
target_link_libraries(Regression_rhivk7_ModuleIdentifierStore PRIVATE BasicRHI::BasicRHI)
# As basicrhi_link_test_host.
if(TARGET BasicRHIStreamlineStubs)
    target_link_libraries(Regression_rhivk7_ModuleIdentifierStore PRIVATE BasicRHI::StreamlineStubs)
endif()
add_test(NAME Regression_rhivk7_F1 COMMAND Regression_rhivk7_ModuleIdentifierStore)
set_tests_properties(Regression_rhivk7_F1 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)

# The CLod work graph settings on a device without work graphs. CPU only; built as tests/Regression/cmake/seq.cmake builds its tests.
set(_regression_rhivk7_br "${BR_REGRESSION_ROOT}/BasicRenderer")
add_executable(Regression_rhivk7_work_graphs_refused "${_regression_rhivk7_br}/tests/Regression/rhivk7_work_graphs_refused.cpp")
target_link_libraries(Regression_rhivk7_work_graphs_refused PRIVATE BasicRenderer)
target_compile_features(Regression_rhivk7_work_graphs_refused PRIVATE cxx_std_23)
target_compile_definitions(Regression_rhivk7_work_graphs_refused PRIVATE NOMINMAX)
target_include_directories(Regression_rhivk7_work_graphs_refused PRIVATE "${_regression_rhivk7_br}/src" "${_regression_rhivk7_br}/tests/Regression"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
add_test(NAME Regression_rhivk7_A2 COMMAND Regression_rhivk7_work_graphs_refused)
set_tests_properties(Regression_rhivk7_A2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
