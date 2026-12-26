# Randomized tests of review round 4, area pgraph (the graph planner, OpenRenderGraph's and ORGModuleServices' CPU structures). CPU only.
# Modelled on orggraph.cmake and oms.cmake beside it, and on ORGModuleServices/tests/Buffers/CMakeLists.txt (the journal's sources).
set(_regression_pgraph_org "${BR_REGRESSION_ROOT}/OpenRenderGraph")
set(_regression_pgraph_oms "${BR_REGRESSION_ROOT}/ORGModuleServices")
set(_regression_pgraph_tests)
find_package(Threads REQUIRED)

foreach(_program frames cpu)
    set(_target Regression_pgraph_${_program})
    add_executable(${_target} "${_regression_pgraph_org}/tests/Regression/pgraph_${_program}.cpp")
    target_compile_features(${_target} PRIVATE cxx_std_23)
    target_compile_definitions(${_target} PRIVATE NOMINMAX)
    target_include_directories(${_target} PRIVATE "${_regression_pgraph_org}/include")
    target_link_libraries(${_target} PRIVATE OpenRenderGraph)
    if(COMMAND _org_provide_backend_runtime)
        _org_provide_backend_runtime(${_target})
    endif()
endforeach()
foreach(_mode d3d12 vulkan ownership-ticket ownership-alias reentry)
    add_test(NAME Regression_pgraph_frames_${_mode} COMMAND Regression_pgraph_frames ${_mode})
    list(APPEND _regression_pgraph_tests Regression_pgraph_frames_${_mode})
endforeach()
foreach(_mode upload runslots)
    add_test(NAME Regression_pgraph_cpu_${_mode} COMMAND Regression_pgraph_cpu ${_mode})
    list(APPEND _regression_pgraph_tests Regression_pgraph_cpu_${_mode})
endforeach()

# The journal and the pool it names, without OpenRenderGraph (as ORGBufferPoolTests).
add_executable(Regression_pgraph_containers
    "${_regression_pgraph_oms}/tests/Regression/pgraph_containers.cpp"
    "${_regression_pgraph_oms}/tests/Buffers/NoBufferBinding.cpp"
    "${_regression_pgraph_oms}/src/BackingPool.cpp"
    "${_regression_pgraph_oms}/src/BufferImage.cpp"
    "${_regression_pgraph_oms}/src/BufferJournal.cpp")
target_compile_features(Regression_pgraph_containers PRIVATE cxx_std_23)
target_compile_definitions(Regression_pgraph_containers PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_include_directories(Regression_pgraph_containers PRIVATE "${_regression_pgraph_oms}/include")
target_link_libraries(Regression_pgraph_containers PRIVATE Threads::Threads)
foreach(_mode ranges slots log journal)
    add_test(NAME Regression_pgraph_containers_${_mode} COMMAND Regression_pgraph_containers ${_mode})
    list(APPEND _regression_pgraph_tests Regression_pgraph_containers_${_mode})
endforeach()

find_package(spdlog CONFIG REQUIRED)
if(TARGET ORGModuleServices::AsyncStateGraph)
add_executable(Regression_pgraph_state_graph "${_regression_pgraph_oms}/tests/Regression/pgraph_state_graph.cpp")
target_compile_features(Regression_pgraph_state_graph PRIVATE cxx_std_23)
target_compile_definitions(Regression_pgraph_state_graph PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_link_libraries(Regression_pgraph_state_graph PRIVATE Threads::Threads ORGModuleServices::AsyncStateGraph spdlog::spdlog)
add_test(NAME Regression_pgraph_state_graph COMMAND Regression_pgraph_state_graph)
list(APPEND _regression_pgraph_tests Regression_pgraph_state_graph)
else()
    message(STATUS "Regression_pgraph_state_graph left out: no ORGModuleServices::AsyncStateGraph")
endif()

set_tests_properties(${_regression_pgraph_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32 AND BASICRENDERER_TEST_RUNTIME_DIR)
    set_tests_properties(${_regression_pgraph_tests} PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
