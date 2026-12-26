# Regression tests of the 2026-12-26 review, area rhidx.12. Include from the SARP root list file after add_subdirectory(BasicRenderer) and after its
# find_package(spdlog) (CMakeLists.txt:1418). Modelled on BasicRHID3D12PushIndexSmoke, BasicRenderer/BasicRHI/CMakeLists.txt:558.
set(_rhidx12_dir "${BR_REGRESSION_ROOT}/BasicRHI")
set(_rhidx12_tests "${_rhidx12_dir}/tests/Regression")

add_executable(Regression_rhidx12_Findings "${_rhidx12_tests}/rhidx12_Findings.cpp")
target_compile_features(Regression_rhidx12_Findings PRIVATE cxx_std_20)
target_include_directories(Regression_rhidx12_Findings PRIVATE "${_rhidx12_dir}")
target_link_libraries(Regression_rhidx12_Findings PRIVATE BasicRHI::BasicRHI d3dcompiler)
basicrhi_link_test_host(Regression_rhidx12_Findings)
foreach(_rhidx12_id IN ITEMS F2 F3 F3a F4 F5 F6 F7 F8 F9)
    add_test(NAME Regression_rhidx12_${_rhidx12_id} COMMAND Regression_rhidx12_Findings ${_rhidx12_id})
    set_tests_properties(Regression_rhidx12_${_rhidx12_id} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endforeach()

# Reads the counts through spdlog's default logger, so it links the same spdlog as BasicRHI.
add_executable(Regression_rhidx12_TimelineHistoryRace "${_rhidx12_tests}/rhidx12_TimelineHistoryRace.cpp")
target_compile_features(Regression_rhidx12_TimelineHistoryRace PRIVATE cxx_std_20)
target_include_directories(Regression_rhidx12_TimelineHistoryRace PRIVATE "${_rhidx12_dir}")
target_link_libraries(Regression_rhidx12_TimelineHistoryRace PRIVATE BasicRHI::BasicRHI ${BASICRHI_SPDLOG_TARGET})
basicrhi_link_test_host(Regression_rhidx12_TimelineHistoryRace)
add_test(NAME Regression_rhidx12_F1 COMMAND Regression_rhidx12_TimelineHistoryRace)
set_tests_properties(Regression_rhidx12_F1 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
