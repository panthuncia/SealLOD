# Review round 6, area hair (BasicRenderer/Plugins/Hair). CPU tests.

set(_regression_hair6_module "${BR_REGRESSION_ROOT}/Plugins/Hair")
set(_regression_hair6_dir "${_regression_hair6_module}/tests/Regression")

# The cooperative stretch solve of the team and split kernels, as C++ headers made from the shaders' text.
set(_regression_hair6_text "${CMAKE_BINARY_DIR}/Regression_hair6_text")
file(MAKE_DIRECTORY "${_regression_hair6_text}")
set(_regression_hair6_headers)
foreach(_kernel "team;hairSimulateTeam" "split;hairSimulateSplit")
    list(GET _kernel 0 _name)
    list(GET _kernel 1 _shader)
    set(_header "${_regression_hair6_text}/hair6_${_name}_kernel_text.h")
    add_custom_command(OUTPUT "${_header}"
        COMMAND "${CMAKE_COMMAND}"
            "-DTEAM=${_regression_hair6_module}/shaders/hairSimulateTeam.hlsli"
            "-DROD=${_regression_hair6_module}/shaders/hairRod.hlsli"
            "-DKERNEL=${_regression_hair6_module}/shaders/${_shader}.hlsli"
            "-DNAMESPACE=${_name}_text"
            "-DOUT=${_header}"
            -P "${_regression_hair6_dir}/hair6_kernel_text.cmake"
        DEPENDS "${_regression_hair6_dir}/hair6_kernel_text.cmake" "${_regression_hair6_module}/shaders/hairSimulateTeam.hlsli"
            "${_regression_hair6_module}/shaders/hairRod.hlsli" "${_regression_hair6_module}/shaders/${_shader}.hlsli"
        VERBATIM)
    list(APPEND _regression_hair6_headers "${_header}")
endforeach()
add_executable(Regression_hair6_CooperativeStretch "${_regression_hair6_dir}/hair6_cooperative_stretch_test.cpp" ${_regression_hair6_headers})
target_include_directories(Regression_hair6_CooperativeStretch PRIVATE "${_regression_hair6_text}")
target_compile_features(Regression_hair6_CooperativeStretch PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(Regression_hair6_CooperativeStretch PRIVATE /utf-8 /EHsc)
endif()
add_test(NAME Regression_hair6_F1_CooperativeStretch COMMAND Regression_hair6_CooperativeStretch)
set_tests_properties(Regression_hair6_F1_CooperativeStretch PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS Hair)

if(WIN32 AND TARGET HairModule AND TARGET ORGModuleServices::ModulePipelines)
    if(NOT TARGET nlohmann_json::nlohmann_json)
        find_package(nlohmann_json CONFIG REQUIRED)
    endif()
    add_executable(Regression_hair6_MetricFile "${_regression_hair6_dir}/hair6_metric_file_test.cpp")
    target_compile_features(Regression_hair6_MetricFile PRIVATE cxx_std_20)
    target_compile_definitions(Regression_hair6_MetricFile PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(Regression_hair6_MetricFile PRIVATE /utf-8 /bigobj)
    endif()
    target_link_libraries(Regression_hair6_MetricFile PRIVATE
        HairModule
        ORGModuleServices::ModulePipelines
        ORGModuleServices::ORGModuleServices
        OpenRenderGraph::OpenRenderGraph
        BasicRHI::BasicRHI
        nlohmann_json::nlohmann_json)
    org_module_device_executable(Regression_hair6_MetricFile)
    add_test(NAME Regression_hair6_MetricFile COMMAND Regression_hair6_MetricFile)
    set_tests_properties(Regression_hair6_MetricFile PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS Hair)
endif()
