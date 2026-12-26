# Test of the 2026-12-26 review, round 2, area access (what a pass declares against what it does). Include as the round 1
# fragments (BasicRenderer/BasicRenderer/tests/Regression/cmake), after hair's: it uses the same device lock.
# GPU (D3D12, mesh shaders, DXC; it compiles hair's shaders on its first run). As Regression_hair_KeptRecordings.
if(WIN32 AND TARGET HairModule AND TARGET ORGModuleServices::ModulePipelines)
    if(NOT TARGET nlohmann_json::nlohmann_json)
        find_package(nlohmann_json CONFIG REQUIRED)
    endif()
    set(_access_hair_module "${BR_REGRESSION_ROOT}/Plugins/Hair")
    add_executable(Regression_access_HairTargetsSync "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/access_hair_targets_sync_test.cpp")
    set_target_properties(Regression_access_HairTargetsSync PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Regression_access_HairTargetsSync/$<CONFIG>")
    target_compile_features(Regression_access_HairTargetsSync PRIVATE cxx_std_20)
    target_compile_definitions(Regression_access_HairTargetsSync PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(Regression_access_HairTargetsSync PRIVATE /utf-8 /bigobj)
    endif()
    target_link_libraries(Regression_access_HairTargetsSync PRIVATE
        HairModule
        ORGModuleServices::ModulePipelines
        ORGModuleServices::ORGModuleServices
        OpenRenderGraph::OpenRenderGraph
        BasicRHI::BasicRHI
        nlohmann_json::nlohmann_json)
    org_module_device_executable(Regression_access_HairTargetsSync)
    if(ORG_MODULE_AGILITY_SDK_Regression_access_HairTargetsSync)
        target_compile_definitions(Regression_access_HairTargetsSync PRIVATE HAIR_PLAIN_ORG_HOST_AGILITY_SDK=1)
    endif()
    hair_stage_module_shaders(Regression_access_HairTargetsSync "$<TARGET_FILE_DIR:Regression_access_HairTargetsSync>/HairShaders")
    add_custom_command(TARGET Regression_access_HairTargetsSync POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:Regression_access_HairTargetsSync>/PlainOrgHostShaders"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_access_hair_module}/samples/PlainOrgHost/shaders/plainOrgHost.hlsl"
            "$<TARGET_FILE_DIR:Regression_access_HairTargetsSync>/PlainOrgHostShaders"
        VERBATIM)
    add_test(NAME Regression_access_1_HairTargetsWaitForCompute COMMAND Regression_access_HairTargetsSync)
    set_tests_properties(Regression_access_1_HairTargetsWaitForCompute PROPERTIES
        SKIP_RETURN_CODE 77 TIMEOUT 600 RESOURCE_LOCK Regression_hair_gpu LABELS "Hair;GPU")
endif()
