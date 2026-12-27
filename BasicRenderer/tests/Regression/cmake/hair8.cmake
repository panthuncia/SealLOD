# Review round 8, area hair (BasicRenderer/Plugins/Hair). Include after add_subdirectory(BasicRenderer). Modelled on
# BasicRenderer/BasicRenderer/tests/Regression/cmake/hair7.cmake.
set(_regression8_hair_module "${BR_REGRESSION_ROOT}/Plugins/Hair")
set(_regression8_hair_dir "${_regression8_hair_module}/tests/Regression")

# CPU.
if(TARGET HairCore)
    add_executable(Regression_hair8_theta_stamp "${_regression8_hair_dir}/hair8_theta_stamp.cpp")
    target_link_libraries(Regression_hair8_theta_stamp PRIVATE HairCore)
    target_compile_features(Regression_hair8_theta_stamp PRIVATE cxx_std_20)
    if(MSVC)
        target_compile_options(Regression_hair8_theta_stamp PRIVATE /utf-8 /EHsc)
    endif()
    foreach(_id F1 F2 A1)
        add_test(NAME Regression_hair8_theta_stamp_${_id} COMMAND Regression_hair8_theta_stamp ${_id})
        set_tests_properties(Regression_hair8_theta_stamp_${_id} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 LABELS Hair)
    endforeach()
endif()

# A D3D12 device for buffers only: no shaders, nothing submitted. It includes samples/PlainOrgHost/main.cpp for its scene.
if(WIN32 AND TARGET HairModule AND TARGET ORGModuleServices::ModulePipelines)
    if(NOT TARGET nlohmann_json::nlohmann_json)
        find_package(nlohmann_json CONFIG REQUIRED)
    endif()
    add_executable(Regression_hair8_cover_runtime "${_regression8_hair_dir}/hair8_cover_runtime.cpp")
    set_target_properties(Regression_hair8_cover_runtime PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/Regression_hair8_cover_runtime/$<CONFIG>")
    target_compile_features(Regression_hair8_cover_runtime PRIVATE cxx_std_20)
    target_compile_definitions(Regression_hair8_cover_runtime PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    if(MSVC)
        target_compile_options(Regression_hair8_cover_runtime PRIVATE /utf-8 /bigobj)
    endif()
    target_include_directories(Regression_hair8_cover_runtime PRIVATE "${_regression8_hair_module}/samples" "${_regression8_hair_module}/src")
    target_link_libraries(Regression_hair8_cover_runtime PRIVATE
        HairModule
        ORGModuleServices::ModulePipelines
        ORGModuleServices::ORGModuleServices
        OpenRenderGraph::OpenRenderGraph
        BasicRHI::BasicRHI
        nlohmann_json::nlohmann_json)
    org_module_device_executable(Regression_hair8_cover_runtime)
    if(ORG_MODULE_AGILITY_SDK_Regression_hair8_cover_runtime)
        target_compile_definitions(Regression_hair8_cover_runtime PRIVATE HAIR_PLAIN_ORG_HOST_AGILITY_SDK=1)
    endif()
    foreach(_id F1 F3 F4)
        add_test(NAME Regression_hair8_cover_runtime_${_id} COMMAND Regression_hair8_cover_runtime ${_id})
        set_tests_properties(Regression_hair8_cover_runtime_${_id} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30 RESOURCE_LOCK Regression_hair_gpu LABELS "Hair;GPU")
    endforeach()
endif()
