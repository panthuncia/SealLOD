# Round 7 of the 2026-12-26 review, area rhidx12. As BasicRenderer/BasicRenderer/tests/Regression/cmake/rhidx126.cmake.
if(WIN32)
    set(_regression_rhidx127_dir "${BR_REGRESSION_ROOT}/BasicRHI")

    add_executable(Regression_rhidx127_CaptureTablesResize "${_regression_rhidx127_dir}/tests/Regression/rhidx127_CaptureTablesResize.cpp")
    target_compile_features(Regression_rhidx127_CaptureTablesResize PRIVATE cxx_std_20)
    target_link_libraries(Regression_rhidx127_CaptureTablesResize PRIVATE BasicRHI::BasicRHI)
    basicrhi_link_test_host(Regression_rhidx127_CaptureTablesResize)
    add_test(NAME Regression_rhidx127_F1 COMMAND Regression_rhidx127_CaptureTablesResize)
    set_tests_properties(Regression_rhidx127_F1 PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
endif()
