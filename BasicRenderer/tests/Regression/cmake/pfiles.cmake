# Generated-input tests of review round 4, area pfiles (readers of stored formats on damaged files). CPU only: no device is made.
# Modelled on tests/Regression/cmake/{rev,hair,matcore}.cmake and, for SARP's two programs, on GameFileVersionTests in SARP's CMakeLists.txt.
# Every program is guarded by the target it links and by its own name, so the file can be included beside the other fragments
# (BasicRenderer/CMakeLists.txt) and once more at the end of SARP's CMakeLists.txt, where the SARP targets exist.
if(NOT DEFINED BR_REGRESSION_ROOT)
    set(BR_REGRESSION_ROOT "${CMAKE_SOURCE_DIR}/BasicRenderer")
endif()
set(_regression_pfiles_br "${BR_REGRESSION_ROOT}/BasicRenderer")
set(_regression_pfiles_sarp "${CMAKE_SOURCE_DIR}/tests/Regression")

# _regression_pfiles_program(<name> <standard> <source> <libraries...>)
function(_regression_pfiles_program name standard source)
    set(_target Regression_pfiles_${name})
    add_executable(${_target} "${source}")
    target_compile_features(${_target} PRIVATE cxx_std_${standard})
    target_compile_definitions(${_target} PRIVATE NOMINMAX _UNICODE UNICODE)
    target_include_directories(${_target} PRIVATE "${_regression_pfiles_br}/tests/Regression")
    target_link_libraries(${_target} PRIVATE ${ARGN})
    if(MSVC)
        target_compile_options(${_target} PRIVATE /Zc:preprocessor /EHsc /bigobj /utf-8)
    endif()
    add_test(NAME ${_target} COMMAND ${_target})
    set_tests_properties(${_target} PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 60)
    if(BASICRENDERER_TEST_RUNTIME_DIR)
        set_tests_properties(${_target} PROPERTIES WORKING_DIRECTORY "${BASICRENDERER_TEST_RUNTIME_DIR}"
            ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_TEST_RUNTIME_DIR}")
    elseif(BASICRENDERER_OUTPUT_ROOT)
        set_tests_properties(${_target} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${BASICRENDERER_OUTPUT_ROOT}")
    else()
        set_tests_properties(${_target} PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:${CMAKE_BINARY_DIR}/BasicRenderer")
    endif()
endfunction()

if(TARGET BasicRenderer AND NOT TARGET Regression_pfiles_static_recipes)
    if(NOT TARGET nlohmann_json::nlohmann_json)
        find_package(nlohmann_json CONFIG REQUIRED)
    endif()
    _regression_pfiles_program(static_recipes 23 "${_regression_pfiles_br}/tests/Regression/pfiles_static_recipes.cpp" BasicRenderer)
    _regression_pfiles_program(textures 23 "${_regression_pfiles_br}/tests/Regression/pfiles_textures.cpp" BasicRenderer BasicRHI::BasicRHI)
    _regression_pfiles_program(gltf 23 "${_regression_pfiles_br}/tests/Regression/pfiles_gltf.cpp" BasicRenderer nlohmann_json::nlohmann_json meshoptimizer)
    _regression_pfiles_program(nif_payload 23 "${_regression_pfiles_br}/tests/Regression/pfiles_nif_payload.cpp" BasicRenderer nlohmann_json::nlohmann_json)
    foreach(_regression_pfiles_name static_recipes textures gltf nif_payload)
        target_include_directories(Regression_pfiles_${_regression_pfiles_name} PRIVATE "${_regression_pfiles_br}/src" "${_regression_pfiles_br}/tests/Regression")
    endforeach()
    target_include_directories(Regression_pfiles_gltf PRIVATE "${BR_REGRESSION_ROOT}/ThirdParty/meshoptimizer1.3/src")
    # USD's plugin descriptions, as Regression_rev_*.
    set_tests_properties(Regression_pfiles_nif_payload PROPERTIES ENVIRONMENT "PXR_PLUGINPATH_NAME=${BASICRENDERER_OUTPUT_ROOT}/usd")
endif()

if(TARGET HairCore AND NOT TARGET Regression_pfiles_grooms)
    if(NOT TARGET Alembic::Alembic)
        find_package(Alembic CONFIG REQUIRED)
    endif()
    _regression_pfiles_program(grooms 20 "${BR_REGRESSION_ROOT}/Plugins/Hair/tests/Regression/pfiles_grooms.cpp" HairCore Alembic::Alembic)
endif()

if(TARGET ORGMaterialsMtlx AND NOT TARGET Regression_pfiles_materials)
    # --mtlx-libraries;<folder>;--orgmlib;<folder>
    get_property(_regression_pfiles_args GLOBAL PROPERTY MATERIALS_MTLX_ARGS)
    list(GET _regression_pfiles_args 1 _regression_pfiles_libraries)
    list(GET _regression_pfiles_args 3 _regression_pfiles_orgmlib)
    _regression_pfiles_program(materials 23 "${BR_REGRESSION_ROOT}/Plugins/Materials/tests/Regression/pfiles_materials.cpp" ORGMaterialsMtlx)
    target_compile_definitions(Regression_pfiles_materials PRIVATE
        "PFILES_MTLX_LIBRARIES=\"${_regression_pfiles_libraries}\""
        "PFILES_ORGMLIB=\"${_regression_pfiles_orgmlib}\""
        "PFILES_FIXTURES=\"${BR_REGRESSION_ROOT}/Plugins/Materials/fixtures/mtlx\"")
endif()

if(TARGET ORGModuleServices::ShaderStore AND NOT TARGET Regression_pfiles_shader_store)
    find_package(Threads REQUIRED)
    _regression_pfiles_program(shader_store 20 "${BR_REGRESSION_ROOT}/ORGModuleServices/tests/Regression/pfiles_shader_store.cpp"
        ORGModuleServices::ShaderStore Threads::Threads)
endif()

if(TARGET SARPGameData AND NOT TARGET Regression_pfiles_bsa)
    find_package(lz4 CONFIG REQUIRED)
    find_package(ZLIB REQUIRED)
    _regression_pfiles_program(bsa 23 "${_regression_pfiles_sarp}/pfiles_bsa.cpp" SARPGameData tesworld::vfs lz4::lz4 ZLIB::ZLIB)
endif()

if(TARGET SARPRendererHostCore AND NOT TARGET Regression_pfiles_host)
    _regression_pfiles_program(host 23 "${_regression_pfiles_sarp}/pfiles_host.cpp" SARPRendererHostCore)
endif()
