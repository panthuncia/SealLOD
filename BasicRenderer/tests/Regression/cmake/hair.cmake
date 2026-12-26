# Regression tests of the 2026-12-26 review, area hair (BasicRenderer/Plugins/Hair).

set(_regression_hair_module "${BR_REGRESSION_ROOT}/Plugins/Hair")
set(_regression_hair_dir "${_regression_hair_module}/tests/Regression")

# CPU. Modelled on BasicRenderer/Plugins/Hair/CMakeLists.txt, "add_executable(HairCoreTests ...)".
add_executable(Regression_hair_ImportBuild "${_regression_hair_dir}/hair_import_build_test.cpp")
target_link_libraries(Regression_hair_ImportBuild PRIVATE HairCore)
target_compile_features(Regression_hair_ImportBuild PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(Regression_hair_ImportBuild PRIVATE /utf-8 /EHsc)
endif()
set(_regression_hair_tests)
foreach(_case "F3_DuplicatePoints" "F4_FreeTieMembers" "F5_HugeStrandCount" "F6_UnrepresentablePath" "F7_FailedBuildLeavesGroom")
    string(SUBSTRING "${_case}" 0 2 _id)
    add_test(NAME Regression_hair_${_case} COMMAND Regression_hair_ImportBuild hair-${_id})
    list(APPEND _regression_hair_tests Regression_hair_${_case})
endforeach()

# GPU (D3D12, mesh shaders, DXC; it compiles hair's shaders on its first run). Modelled on
# BasicRenderer/Plugins/Hair/samples/PlainOrgHost/CMakeLists.txt, whose main.cpp the test includes.
if(WIN32 AND TARGET HairModule AND TARGET ORGModuleServices::ModulePipelines)
    if(NOT TARGET nlohmann_json::nlohmann_json)
        find_package(nlohmann_json CONFIG REQUIRED)
    endif()
    add_executable(Regression_hair_KeptRecordings "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression/hair_kept_recordings_test.cpp")
    set_target_properties(Regression_hair_KeptRecordings PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Regression_hair_KeptRecordings/$<CONFIG>")
    target_compile_features(Regression_hair_KeptRecordings PRIVATE cxx_std_20)
    target_compile_definitions(Regression_hair_KeptRecordings PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(Regression_hair_KeptRecordings PRIVATE /utf-8 /bigobj)
    endif()
    target_link_libraries(Regression_hair_KeptRecordings PRIVATE
        HairModule
        ORGModuleServices::ModulePipelines
        ORGModuleServices::ORGModuleServices
        OpenRenderGraph::OpenRenderGraph
        BasicRHI::BasicRHI
        nlohmann_json::nlohmann_json)
    org_module_device_executable(Regression_hair_KeptRecordings)
    if(ORG_MODULE_AGILITY_SDK_Regression_hair_KeptRecordings)
        target_compile_definitions(Regression_hair_KeptRecordings PRIVATE HAIR_PLAIN_ORG_HOST_AGILITY_SDK=1)
    endif()
    hair_stage_module_shaders(Regression_hair_KeptRecordings "$<TARGET_FILE_DIR:Regression_hair_KeptRecordings>/HairShaders")
    add_custom_command(TARGET Regression_hair_KeptRecordings POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory "$<TARGET_FILE_DIR:Regression_hair_KeptRecordings>/PlainOrgHostShaders"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_regression_hair_module}/samples/PlainOrgHost/shaders/plainOrgHost.hlsl"
            "$<TARGET_FILE_DIR:Regression_hair_KeptRecordings>/PlainOrgHostShaders"
        VERBATIM)
    foreach(_case "F1_PlanFieldsNotInRevision" "F2_PunctualLightsNotInRevision")
        string(SUBSTRING "${_case}" 0 2 _id)
        add_test(NAME Regression_hair_${_case} COMMAND Regression_hair_KeptRecordings hair-${_id})
        list(APPEND _regression_hair_gpu_tests Regression_hair_${_case})
    endforeach()
    # Both write the same shader cache beside the executable: one at a time. The first run compiles.
    set_tests_properties(${_regression_hair_gpu_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600 RESOURCE_LOCK Regression_hair_gpu LABELS "Hair;GPU")
endif()

set_tests_properties(${_regression_hair_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60 LABELS Hair)
