# Regression tests of the 2026-12-26 review, area bruse (BasicRenderer's use of OpenRenderGraph, BasicRHI and ORGModuleServices).
# Modelled on BasicRenderer/BasicRenderer/CMakeLists.txt: "add_executable(ModulePublicationTests ...)" (~1039), its add_test and the
# WIN32 runtime test properties at the end of that file. Every executable links the renderer library, whose target is BasicRenderer.

set(_regression_bruse_dir "${BR_REGRESSION_ROOT}/BasicRenderer/tests/Regression")
set(_regression_bruse_src "${BR_REGRESSION_ROOT}/BasicRenderer/src")

foreach(_test PipelineContentHash ModulePublicationReady SpecularIblRevision FsrHistoryReset)
    add_executable(Regression_bruse_${_test} "${_regression_bruse_dir}/bruse_${_test}.cpp")
    target_link_libraries(Regression_bruse_${_test} PRIVATE BasicRenderer)
    target_compile_features(Regression_bruse_${_test} PRIVATE cxx_std_23)
    target_compile_definitions(Regression_bruse_${_test} PRIVATE NOMINMAX)
    target_include_directories(Regression_bruse_${_test} PRIVATE "${_regression_bruse_src}" "${_regression_bruse_dir}")
endforeach()

# These two include renderer-private headers that no other test includes: they take the library's own include directories.
foreach(_test SpecularIblRevision FsrHistoryReset)
    target_include_directories(Regression_bruse_${_test} PRIVATE $<TARGET_PROPERTY:BasicRenderer,INCLUDE_DIRECTORIES>)
endforeach()
target_link_libraries(Regression_bruse_SpecularIblRevision PRIVATE ORGCORTAO::CORTAO ORGMaterials::Org)
if(TARGET Streamline::headers)
    target_link_libraries(Regression_bruse_FsrHistoryReset PRIVATE Streamline::headers)
endif()

# The fake FidelityFX module, beside the FSR test in a folder of its own: no other program may load it.
add_library(Regression_bruse_FakeFfxModule SHARED "${_regression_bruse_dir}/bruse_FakeFfxModule.cpp")
target_include_directories(Regression_bruse_FakeFfxModule PRIVATE "${BR_REGRESSION_ROOT}/BasicRenderer/include")
target_compile_features(Regression_bruse_FakeFfxModule PRIVATE cxx_std_20)
set_target_properties(Regression_bruse_FakeFfxModule PROPERTIES OUTPUT_NAME amd_fidelityfx_dx12 PREFIX "")
set_target_properties(Regression_bruse_FakeFfxModule Regression_bruse_FsrHistoryReset PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/regression_bruse_fsr/$<CONFIG>")
add_dependencies(Regression_bruse_FsrHistoryReset Regression_bruse_FakeFfxModule)

add_test(NAME Regression_bruse_F1_FsrHistoryReset COMMAND Regression_bruse_FsrHistoryReset)          # GPU: a device, nothing submitted
add_test(NAME Regression_bruse_F2_SpecularIblRevision COMMAND Regression_bruse_SpecularIblRevision)
add_test(NAME Regression_bruse_F4_PipelineContentHash COMMAND Regression_bruse_PipelineContentHash)
add_test(NAME Regression_bruse_F5_ModulePublicationReady COMMAND Regression_bruse_ModulePublicationReady)
set(_regression_bruse_tests Regression_bruse_F1_FsrHistoryReset Regression_bruse_F2_SpecularIblRevision Regression_bruse_F4_PipelineContentHash
    Regression_bruse_F5_ModulePublicationReady)
set_tests_properties(${_regression_bruse_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32)
    # The renderer's DLLs: its output folder, as BASICRENDERER_OUTPUT_ROOT there.
    set_tests_properties(${_regression_bruse_tests} PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_regression_bruse_tests} PROPERTIES
            WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    endif()
endif()
# The vcpkg DLLs beside the other tests, since this program has a folder of its own.
set_tests_properties(Regression_bruse_F1_FsrHistoryReset PROPERTIES
    ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT};PATH=path_list_prepend:${CMAKE_BINARY_DIR}/RelWithDebInfo")
