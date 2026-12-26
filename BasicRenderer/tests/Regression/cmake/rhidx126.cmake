# Review 2026-12-26, round 6, area rhidx12. rhi_dx12.h is an internal header, so the target links the same spdlog as BasicRHI.
set(_rhidx126_dir "${BR_REGRESSION_ROOT}/BasicRHI")

add_executable(Regression_rhidx126_Findings "${_rhidx126_dir}/tests/Regression/rhidx126_Findings.cpp")
target_compile_features(Regression_rhidx126_Findings PRIVATE cxx_std_20)
target_include_directories(Regression_rhidx126_Findings PRIVATE "${_rhidx126_dir}")
target_link_libraries(Regression_rhidx126_Findings PRIVATE BasicRHI::BasicRHI ${BASICRHI_SPDLOG_TARGET})
basicrhi_link_test_host(Regression_rhidx126_Findings)
foreach(_rhidx126_id IN ITEMS F1 F2 F3)
    add_test(NAME Regression_rhidx126_${_rhidx126_id} COMMAND Regression_rhidx126_Findings ${_rhidx126_id})
    set_tests_properties(Regression_rhidx126_${_rhidx126_id} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
endforeach()
