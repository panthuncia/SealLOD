# Regression tests of the 2026-12-26 review, area orggraph (OpenRenderGraph's graph: compiler, admission ledgers, recording, replay). No device in any test.
# Modelled on BasicRenderer/OpenRenderGraph/CMakeLists.txt, OpenRenderGraphWaitGroupTests (tests/WaitGroupTests.cpp), which includes the
# same headers. _org_provide_backend_runtime is defined there, inside the branch that builds ORG's tests: without ORG's tests the
# StreamlineStubs and PIX libraries have to be linked by hand.

set(_regression_orggraph_dir "${BR_REGRESSION_ROOT}/OpenRenderGraph/tests/Regression")

foreach(_case IN ITEMS "F1:AliasLedgerOrder" "F2:WriteAfterWrite" "F3:FoldAliasedTransition" "F4:ReplayRoundTrip")
    string(REPLACE ":" ";" _parts "${_case}")
    list(GET _parts 0 _id)
    list(GET _parts 1 _name)
    set(_target Regression_orggraph_${_id}_${_name})
    add_executable(${_target} "${_regression_orggraph_dir}/orggraph_${_name}.cpp")
    target_compile_features(${_target} PRIVATE cxx_std_23)
    target_compile_definitions(${_target} PRIVATE NOMINMAX)
    target_include_directories(${_target} PRIVATE "${BR_REGRESSION_ROOT}/OpenRenderGraph/include")
    target_link_libraries(${_target} PRIVATE OpenRenderGraph)
    if(COMMAND _org_provide_backend_runtime)
        _org_provide_backend_runtime(${_target})
    endif()
    add_test(NAME ${_target} COMMAND ${_target})
    set_tests_properties(${_target} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    # As the end of ORG's CMakeLists.txt does for its own tests: the runtime directory holds the DLLs.
    if(WIN32 AND BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_target} PROPERTIES
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
endforeach()
