# Review 2026-12-26, round 3, area object (the life of scene objects). CPU only; every executable links the renderer and reads its private
# headers, as Regression_vsm_RemovedCaster does. Include where BasicRenderer/tests/Regression/cmake/*.cmake are.
set(_regression_object_br "${BR_REGRESSION_ROOT}/BasicRenderer")

foreach(_behaviour IN ITEMS animated_bounds_survive_registration material_change_in_still_scene
    replaced_id_is_exported_as_new residency_released_once)
    set(_target "Regression_object_${_behaviour}")
    add_executable(${_target} "${_regression_object_br}/tests/Regression/object_${_behaviour}.cpp")
    target_link_libraries(${_target} PRIVATE BasicRenderer)
    target_include_directories(${_target} PRIVATE "${_regression_object_br}/src")
    target_compile_definitions(${_target} PRIVATE NOMINMAX)
    if(MSVC)
        target_compile_options(${_target} PRIVATE /std:c++latest)
    else()
        set_target_properties(${_target} PROPERTIES CXX_STANDARD 26 CXX_STANDARD_REQUIRED ON)
    endif()
    add_test(NAME ${_target} COMMAND ${_target})
    set_tests_properties(${_target} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
endforeach()
