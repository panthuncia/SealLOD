# Round 2 of the 2026-12-26 review, area life (lifetimes and threads). CPU only: no device is made.
# Modelled on tests/Regression/cmake/bruse.cmake. The executable links the renderer library, whose target is BasicRenderer.

set(_regression_life_dir "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression")

add_executable(Regression_life_StaticImportShutdownWaitsForBuilds "${_regression_life_dir}/life_StaticImportShutdownWaitsForBuilds.cpp")
target_link_libraries(Regression_life_StaticImportShutdownWaitsForBuilds PRIVATE BasicRenderer)
target_compile_features(Regression_life_StaticImportShutdownWaitsForBuilds PRIVATE cxx_std_23)
target_compile_definitions(Regression_life_StaticImportShutdownWaitsForBuilds PRIVATE NOMINMAX)
# Renderer-private headers: the library's own include directories.
target_include_directories(Regression_life_StaticImportShutdownWaitsForBuilds PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)

add_test(NAME Regression_life_1_StaticImportShutdownWaitsForBuilds COMMAND Regression_life_StaticImportShutdownWaitsForBuilds)

add_executable(Regression_life_StaticRootsAreLetGo "${_regression_life_dir}/life_StaticRootsAreLetGo.cpp")
target_link_libraries(Regression_life_StaticRootsAreLetGo PRIVATE BasicRenderer)
target_compile_features(Regression_life_StaticRootsAreLetGo PRIVATE cxx_std_23)
target_compile_definitions(Regression_life_StaticRootsAreLetGo PRIVATE NOMINMAX)
target_include_directories(Regression_life_StaticRootsAreLetGo PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
add_test(NAME Regression_life_2_StaticRootsAreLetGo COMMAND Regression_life_StaticRootsAreLetGo)

add_executable(Regression_life_StaticTransactionsAreForgotten "${_regression_life_dir}/life_StaticTransactionsAreForgotten.cpp")
target_link_libraries(Regression_life_StaticTransactionsAreForgotten PRIVATE BasicRenderer)
target_compile_features(Regression_life_StaticTransactionsAreForgotten PRIVATE cxx_std_23)
target_compile_definitions(Regression_life_StaticTransactionsAreForgotten PRIVATE NOMINMAX)
target_include_directories(Regression_life_StaticTransactionsAreForgotten PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
add_test(NAME Regression_life_2b_StaticTransactionsAreForgotten COMMAND Regression_life_StaticTransactionsAreForgotten)

# Compiles its own SkeletonManager.cpp against buffers without a device.
add_executable(Regression_life_SkeletonManagerThreads "${_regression_life_dir}/life_SkeletonManagerThreads.cpp" "${_regression_life_dir}/life_SkeletonManagerFakes.h")
target_link_libraries(Regression_life_SkeletonManagerThreads PRIVATE BasicRenderer)
target_compile_features(Regression_life_SkeletonManagerThreads PRIVATE cxx_std_23)
target_compile_definitions(Regression_life_SkeletonManagerThreads PRIVATE NOMINMAX)
target_include_directories(Regression_life_SkeletonManagerThreads PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
add_test(NAME Regression_life_3_SkeletonManagerThreads COMMAND Regression_life_SkeletonManagerThreads)

# Compiles its own SortedUnsignedIntBuffer.cpp without a device.
add_executable(Regression_life_ActiveListFlush "${_regression_life_dir}/life_ActiveListFlush.cpp")
target_link_libraries(Regression_life_ActiveListFlush PRIVATE BasicRenderer)
target_compile_features(Regression_life_ActiveListFlush PRIVATE cxx_std_23)
target_compile_definitions(Regression_life_ActiveListFlush PRIVATE NOMINMAX)
target_include_directories(Regression_life_ActiveListFlush PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src"
    $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
add_test(NAME Regression_life_4_ActiveListFlush COMMAND Regression_life_ActiveListFlush)

set(_regression_life_tests Regression_life_1_StaticImportShutdownWaitsForBuilds Regression_life_2_StaticRootsAreLetGo Regression_life_3_SkeletonManagerThreads
    Regression_life_4_ActiveListFlush)
set_tests_properties(${_regression_life_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32)
    set_tests_properties(${_regression_life_tests} PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_regression_life_tests} PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
endif()

add_executable(Regression_life_run_allocator "${_regression_life_dir}/life_run_allocator.cpp")
target_compile_features(Regression_life_run_allocator PRIVATE cxx_std_23)
target_compile_definitions(Regression_life_run_allocator PRIVATE NOMINMAX)
target_include_directories(Regression_life_run_allocator PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/src")
add_test(NAME Regression_life_run_allocator COMMAND Regression_life_run_allocator)
