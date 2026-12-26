# Review round 7, area hair (BasicRenderer/Plugins/Hair). Include after BasicRenderer's subdirectory is added.

set(_regression_hair7_module "${BR_REGRESSION_ROOT}/Plugins/Hair")
set(_regression_hair7_dir "${_regression_hair7_module}/tests/Regression")

# CPU.
if(WIN32)
    add_executable(Regression_hair7_BraidPeriod "${_regression_hair7_dir}/hair7_braid_period_test.cpp")
    target_link_libraries(Regression_hair7_BraidPeriod PRIVATE HairCore)
    target_compile_features(Regression_hair7_BraidPeriod PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(Regression_hair7_BraidPeriod PRIVATE /utf-8 /EHsc)
    endif()
    add_test(NAME Regression_hair7_F2_BraidPeriod COMMAND Regression_hair7_BraidPeriod)
    set_tests_properties(Regression_hair7_F2_BraidPeriod PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS Hair)
endif()

# A D3D12 device for buffers only: no shaders, nothing submitted. It includes samples/PlainOrgHost/main.cpp for its scene.
if(WIN32 AND TARGET HairModule AND TARGET ORGModuleServices::ModulePipelines)
    if(NOT TARGET nlohmann_json::nlohmann_json)
        find_package(nlohmann_json CONFIG REQUIRED)
    endif()
    add_executable(Regression_hair7_ColliderReturn "${_regression_hair7_dir}/hair7_collider_return_test.cpp")
    set_target_properties(Regression_hair7_ColliderReturn PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Regression_hair7_ColliderReturn/$<CONFIG>")
    target_compile_features(Regression_hair7_ColliderReturn PRIVATE cxx_std_20)
    target_compile_definitions(Regression_hair7_ColliderReturn PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(Regression_hair7_ColliderReturn PRIVATE /utf-8 /bigobj)
    endif()
    target_include_directories(Regression_hair7_ColliderReturn PRIVATE "${_regression_hair7_module}/samples" "${_regression_hair7_module}/src")
    target_link_libraries(Regression_hair7_ColliderReturn PRIVATE
        HairModule
        ORGModuleServices::ModulePipelines
        ORGModuleServices::ORGModuleServices
        OpenRenderGraph::OpenRenderGraph
        BasicRHI::BasicRHI
        nlohmann_json::nlohmann_json)
    org_module_device_executable(Regression_hair7_ColliderReturn)
    if(ORG_MODULE_AGILITY_SDK_Regression_hair7_ColliderReturn)
        target_compile_definitions(Regression_hair7_ColliderReturn PRIVATE HAIR_PLAIN_ORG_HOST_AGILITY_SDK=1)
    endif()
    add_test(NAME Regression_hair7_F1_ColliderReturn COMMAND Regression_hair7_ColliderReturn)
    set_tests_properties(Regression_hair7_F1_ColliderReturn PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 RESOURCE_LOCK Review_hair_gpu LABELS "Hair;GPU")

    # The same host, for the shadow invalidations.
    add_executable(Regression_hair7_ShadowRedraw "${_regression_hair7_dir}/hair7_shadow_redraw_test.cpp")
    set_target_properties(Regression_hair7_ShadowRedraw PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Regression_hair7_ShadowRedraw/$<CONFIG>")
    target_compile_features(Regression_hair7_ShadowRedraw PRIVATE cxx_std_20)
    target_compile_definitions(Regression_hair7_ShadowRedraw PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(Regression_hair7_ShadowRedraw PRIVATE /utf-8 /bigobj)
    endif()
    target_include_directories(Regression_hair7_ShadowRedraw PRIVATE "${_regression_hair7_module}/samples" "${_regression_hair7_module}/src")
    target_link_libraries(Regression_hair7_ShadowRedraw PRIVATE
        HairModule
        ORGModuleServices::ModulePipelines
        ORGModuleServices::ORGModuleServices
        OpenRenderGraph::OpenRenderGraph
        BasicRHI::BasicRHI
        nlohmann_json::nlohmann_json)
    org_module_device_executable(Regression_hair7_ShadowRedraw)
    if(ORG_MODULE_AGILITY_SDK_Regression_hair7_ShadowRedraw)
        target_compile_definitions(Regression_hair7_ShadowRedraw PRIVATE HAIR_PLAIN_ORG_HOST_AGILITY_SDK=1)
    endif()
    add_test(NAME Regression_hair7_N1_ShadowRedraw COMMAND Regression_hair7_ShadowRedraw)
    set_tests_properties(Regression_hair7_N1_ShadowRedraw PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 RESOURCE_LOCK Review_hair_gpu LABELS "Hair;GPU")
endif()
