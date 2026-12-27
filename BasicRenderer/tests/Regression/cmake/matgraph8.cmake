# Round 8 of the 2026-12-26 review, area matgraph. CPU only. Include from the end of the SARP root CMakeLists.txt.
# The material graph: only the materials module's core (the tests read their provider library's text themselves, tests/TestLibraryText.h).
set(_matgraph8_br "${BR_REGRESSION_ROOT}")
add_executable(Regression_matgraph8_fold_extensions "${_matgraph8_br}/Plugins/Materials/tests/Regression/matgraph8_fold_extensions.cpp")
target_link_libraries(Regression_matgraph8_fold_extensions PRIVATE ORGMaterials::Core)
target_compile_features(Regression_matgraph8_fold_extensions PRIVATE cxx_std_23)
target_compile_definitions(Regression_matgraph8_fold_extensions PRIVATE NOMINMAX)
if(MSVC)
    target_compile_options(Regression_matgraph8_fold_extensions PRIVATE /Zc:preprocessor /EHsc /bigobj /utf-8)
endif()
add_test(NAME Regression_matgraph8_F1_fold_glint_record COMMAND Regression_matgraph8_fold_extensions record)
add_test(NAME Regression_matgraph8_F2_extension_over_fold COMMAND Regression_matgraph8_fold_extensions extension)
add_test(NAME Regression_matgraph8_A1_generated_record COMMAND Regression_matgraph8_fold_extensions generated)
add_test(NAME Regression_matgraph8_F3_provided_signature COMMAND Regression_matgraph8_fold_extensions provided)
set_tests_properties(Regression_matgraph8_F1_fold_glint_record Regression_matgraph8_F2_extension_over_fold Regression_matgraph8_A1_generated_record
    Regression_matgraph8_F3_provided_signature PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 30)
