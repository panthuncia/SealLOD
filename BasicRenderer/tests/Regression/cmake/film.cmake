# A thin film with no base: what goes straight through it, for shadow rays (film_shadow_ray, modelled on rt8.cmake) and beside its lobe
# (film_split, modelled on slab8.cmake). GPU tests on WARP; unset BR_GPU_TESTS_WARP to run them on the hardware adapter. No ray tracing
# object is made.
if(WIN32)
    set(_film_br "${BR_REGRESSION_ROOT}")
    set(_film_tests "${_film_br}/BasicRenderer/tests/Regression")
    set(_film_output "${CMAKE_BINARY_DIR}/BasicRenderer")
    # The shared headers the shaders include under the "ORGModuleServices/" prefix.
    set(_film_stage "${CMAKE_BINARY_DIR}/film_shaders")
    file(COPY "${_film_br}/ORGModuleServices/shaders/Modules" DESTINATION "${_film_stage}/ORGModuleServices")
    foreach(_name film_shadow_ray film_split)
        set(_target "Regression_${_name}")
        add_executable(${_target} "${_film_tests}/${_name}.cpp")
        target_link_libraries(${_target} PRIVATE ORGMaterials::Core Microsoft::DirectX-Headers d3d12 dxgi)
        target_include_directories(${_target} PRIVATE "${_film_br}/BasicRenderer/tests" "${_film_br}/BasicRenderer/include")
        target_compile_features(${_target} PRIVATE cxx_std_23)
        target_compile_definitions(${_target} PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN
            "FILM_SHADOW_RAY_SHADER=L\"${_film_tests}/film_shadow_ray.hlsl\""
            "FILM_SPLIT_SHADER=L\"${_film_tests}/film_split.hlsl\""
            "FILM_BR_SHADERS_DIR=L\"${_film_br}/BasicRenderer/shaders\""
            "FILM_STAGE_DIR=L\"${_film_stage}\""
            "GPU_TEST_INCLUDE_DIR=L\"${_film_output}\"")
        if(MSVC)
            target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj)
        endif()
        # The staged module shaders are made when BasicRenderer builds.
        add_dependencies(${_target} BasicRenderer)
        add_test(NAME ${_target} COMMAND ${_target})
        set_tests_properties(${_target} PROPERTIES LABELS GPU ENVIRONMENT "BR_GPU_TESTS_WARP=1" SKIP_RETURN_CODE 77 TIMEOUT 30)
        # dxcompiler.dll is in the renderer's runtime directory.
        if(BASICRENDERER_TEST_RUNTIME_DIR)
            set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
                ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
        else()
            set_tests_properties(${_target} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${_film_output}")
        endif()
    endforeach()
endif()
