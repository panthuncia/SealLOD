# Regression tests, area orgres (OpenRenderGraph's resources, managers, host and contributor ABI).
# Modelled on OpenRenderGraph/CMakeLists.txt: OpenRenderGraphContributorRegistryTests (CPU), OpenRenderGraphCopyQueueUploadTests and
# OpenRenderGraphContributorModuleTests (WARP), with _org_provide_backend_runtime written out.
set(_regression_orgres_org "${BR_REGRESSION_ROOT}/OpenRenderGraph")

find_library(REGRESSION_ORGRES_PIX_RUNTIME NAMES WinPixEventRuntime HINTS "${BR_REGRESSION_ROOT}/BasicRenderer")

foreach(_regression_name registry warp late)
    set(_regression_target Regression_orgres_${_regression_name})
    add_executable(${_regression_target} "${_regression_orgres_org}/tests/Regression/orgres_${_regression_name}.cpp")
    target_compile_features(${_regression_target} PRIVATE cxx_std_23)
    target_compile_definitions(${_regression_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_include_directories(${_regression_target} PRIVATE "${_regression_orgres_org}/src/include")
    if(MSVC)
        target_compile_options(${_regression_target} PRIVATE /utf-8)
    endif()
    target_link_libraries(${_regression_target} PRIVATE OpenRenderGraph BasicRHI::BasicRHI d3d12 dxgi)
    if(TARGET BasicRHI::StreamlineStubs)
        target_link_libraries(${_regression_target} PRIVATE BasicRHI::StreamlineStubs)
    endif()
    if(REGRESSION_ORGRES_PIX_RUNTIME)
        target_link_libraries(${_regression_target} PRIVATE "${REGRESSION_ORGRES_PIX_RUNTIME}")
    endif()
endforeach()

# LateRecorder.h is a private header beside its source.
target_include_directories(Regression_orgres_late PRIVATE "${_regression_orgres_org}/src")

# The PIX runtime beside the tests, copied once.
set(_regression_orgres_pix_dll "${BR_REGRESSION_ROOT}/BasicRenderer/WinPixEventRuntime.dll")
if(EXISTS "${_regression_orgres_pix_dll}")
    add_custom_command(TARGET Regression_orgres_registry POST_BUILD
        COMMAND ${CMAKE_COMMAND} "-DTO=$<TARGET_FILE_DIR:Regression_orgres_registry>"
            -P "${BR_REGRESSION_ROOT}/ORGModuleServices/cmake/StageFiles.cmake" "${_regression_orgres_pix_dll}" VERBATIM)
    add_dependencies(Regression_orgres_warp Regression_orgres_registry)
    add_dependencies(Regression_orgres_late Regression_orgres_registry)
endif()

add_test(NAME Regression_orgres_F2 COMMAND Regression_orgres_registry)
set_tests_properties(Regression_orgres_F2 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
add_test(NAME Regression_orgres_F6 COMMAND Regression_orgres_late)
set_tests_properties(Regression_orgres_F6 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
foreach(_regression_finding F1 F3 F4 F5)
    add_test(NAME Regression_orgres_${_regression_finding} COMMAND Regression_orgres_warp ${_regression_finding})
    set_tests_properties(Regression_orgres_${_regression_finding} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endforeach()
