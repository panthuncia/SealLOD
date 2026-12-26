# Regression tests of the 2026-12-26 review, area oms (ORGModuleServices).
# Modelled on ORGModuleServices/CMakeLists.txt (ORGProgramServiceTests, ORGShaderSlotsTests, ORGFxValuesTests),
# ORGModuleServices/tests/ShaderStore/CMakeLists.txt and tests/Async/CMakeLists.txt (ORGSchedulerTaskServiceTests), with the runtime
# directory handling of BasicRenderer/BasicRenderer/CMakeLists.txt ("BASICRENDERER_TEST_RUNTIME_DIR"). CPU only.
set(_regression_oms_br "${BR_REGRESSION_ROOT}")
set(_regression_oms_dir "${_regression_oms_br}/ORGModuleServices/tests/Regression")
set(_regression_oms_tests)
find_package(Threads REQUIRED)

# One program, and one ctest case for each finding id. No id: the program has one finding and takes no argument.
function(_regression_oms_program name)
    add_executable(Regression_oms_${name} "${_regression_oms_dir}/oms_${name}.cpp")
    target_compile_features(Regression_oms_${name} PRIVATE cxx_std_23)
    target_compile_definitions(Regression_oms_${name} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(Regression_oms_${name} PRIVATE Threads::Threads ${ARGN})
endfunction()

_regression_oms_program(store ORGModuleServices::ShaderStore)
foreach(_regression_id F1 F6)
    add_test(NAME Regression_oms_${_regression_id} COMMAND Regression_oms_store ${_regression_id})
    list(APPEND _regression_oms_tests Regression_oms_${_regression_id})
endforeach()

# The task service's source is compiled here, as ORGSchedulerTaskServiceTests does: it needs only one OpenRenderGraph header.
_regression_oms_program(async ORGModuleServices::AsyncScheduler)
target_sources(Regression_oms_async PRIVATE "${_regression_oms_br}/ORGModuleServices/src/Async/SchedulerTaskService.cpp")
target_include_directories(Regression_oms_async PRIVATE "${_regression_oms_br}/OpenRenderGraph/include")
foreach(_regression_id F2 F3 F7 F8)
    add_test(NAME Regression_oms_${_regression_id} COMMAND Regression_oms_async ${_regression_id})
    list(APPEND _regression_oms_tests Regression_oms_${_regression_id})
endforeach()

_regression_oms_program(programs ORGModuleServices::ORGModuleServices)
if(TARGET BasicRHI::StreamlineStubs)
    target_link_libraries(Regression_oms_programs PRIVATE BasicRHI::StreamlineStubs)
endif()
if(WIN32)
    find_library(REGRESSION_OMS_PIX_RUNTIME NAMES WinPixEventRuntime HINTS "${_regression_oms_br}/BasicRenderer")
    if(REGRESSION_OMS_PIX_RUNTIME)
        target_link_libraries(Regression_oms_programs PRIVATE "${REGRESSION_OMS_PIX_RUNTIME}")
    endif()
endif()
add_test(NAME Regression_oms_F4 COMMAND Regression_oms_programs)
list(APPEND _regression_oms_tests Regression_oms_F4)

if(TARGET ORGModuleServices::ShaderSlots)
    _regression_oms_program(slots ORGModuleServices::ShaderSlots)
    add_test(NAME Regression_oms_F5 COMMAND Regression_oms_slots)
    list(APPEND _regression_oms_tests Regression_oms_F5)
endif()

# BasicRenderer may be configured without the .fx library (ORG_MODULE_SERVICES_FX).
if(TARGET ORGModuleServices::Fx)
    _regression_oms_program(fx ORGModuleServices::Fx)
    foreach(_regression_id F9 F10 F11 F12 F13 F14)
        add_test(NAME Regression_oms_${_regression_id} COMMAND Regression_oms_fx ${_regression_id})
        list(APPEND _regression_oms_tests Regression_oms_${_regression_id})
    endforeach()
else()
    message(STATUS "Regression_oms_fx left out: ORG_MODULE_SERVICES_FX is off")
endif()

set_tests_properties(${_regression_oms_tests} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
if(WIN32 AND BASICRENDERER_TEST_RUNTIME_DIR)
    # tbb12.dll and WinPixEventRuntime.dll.
    set_tests_properties(${_regression_oms_tests} PROPERTIES
        ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
endif()
