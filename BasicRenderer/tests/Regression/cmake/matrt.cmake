# Regression tests of the 2026-12-26 review, area matrt (the materials module's runtime and shaders).
# Modelled on BasicRenderer/Plugins/Materials/CMakeLists.txt, "foreach(_test MaterialBindingSpanTests ProgramRuntimeTests ...)".
# No device in any of them. ORGMaterials::Core is the module's alias target.

set(_regression_matrt_dir "${BR_REGRESSION_ROOT}/Plugins/Materials/tests/Regression")

add_executable(Regression_matrt_ComposeList "${_regression_matrt_dir}/matrt_ComposeList.cpp")
# The shader file under test, included as it is, and the shared header it includes under the hosts' "ORGModuleServices/" prefix.
set(_regression_matrt_shaders "${CMAKE_CURRENT_BINARY_DIR}/regression_matrt_shaders")
configure_file("${BR_REGRESSION_ROOT}/ORGModuleServices/shaders/Modules/orgDispatch.hlsli"
    "${_regression_matrt_shaders}/ORGModuleServices/Modules/orgDispatch.hlsli" COPYONLY)
target_include_directories(Regression_matrt_ComposeList PRIVATE "${BR_REGRESSION_ROOT}/Plugins/Materials/shaders/include"
    "${_regression_matrt_shaders}")

add_executable(Regression_matrt_Runtime "${_regression_matrt_dir}/matrt_Runtime.cpp")
target_link_libraries(Regression_matrt_Runtime PRIVATE ORGMaterials::Core)

foreach(_target Regression_matrt_ComposeList Regression_matrt_Runtime)
    set_target_properties(${_target} PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
    target_compile_definitions(${_target} PRIVATE NOMINMAX)
    if(MSVC)
        target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc)
    endif()
endforeach()

add_test(NAME Regression_matrt_F1_ComposeGroupLimit COMMAND Regression_matrt_ComposeList F1)
add_test(NAME Regression_matrt_F3_RestoreOverlayDispatch COMMAND Regression_matrt_Runtime F3)
add_test(NAME Regression_matrt_F5_ComposeListSlot COMMAND Regression_matrt_ComposeList F5)
add_test(NAME Regression_matrt_F6_CopyInstanceGates COMMAND Regression_matrt_Runtime F6)
set_tests_properties(Regression_matrt_F1_ComposeGroupLimit Regression_matrt_F3_RestoreOverlayDispatch Regression_matrt_F5_ComposeListSlot
    Regression_matrt_F6_CopyInstanceGates PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
