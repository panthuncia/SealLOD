# Compiles a shader that must not compile, and checks that the compiler's output holds the expected text and names the shader's
# file (the error is found through the shader). Run as:
#   cmake -DDXC=<dxc.exe> -DSHADER=<file.hlsl> -DINCLUDE_DIR=<dir> -DEXPECT=<text> -P <this file>
# The materials overhaul's OP5c.2 gate uses it: materialProgram.hlsli without MATERIALS_PROGRAM_HOST_FILE fails with its #error
# and the include stack names the shader.

foreach(_required DXC SHADER INCLUDE_DIR EXPECT)
    if(NOT DEFINED ${_required})
        message(FATAL_ERROR "ExpectShaderCompileError: ${_required} is not set")
    endif()
endforeach()

execute_process(
    COMMAND "${DXC}" -T cs_6_6 -E main -HV 2021 -I "${INCLUDE_DIR}" -Fo NUL "${SHADER}"
    RESULT_VARIABLE _result
    OUTPUT_VARIABLE _output
    ERROR_VARIABLE _output)

if(_result EQUAL 0)
    message(FATAL_ERROR "${SHADER} compiled; it must fail. Output:\n${_output}")
endif()
get_filename_component(_shader_name "${SHADER}" NAME)
foreach(_text "${EXPECT}" "${_shader_name}")
    string(FIND "${_output}" "${_text}" _at)
    if(_at EQUAL -1)
        message(FATAL_ERROR "${SHADER} failed without \"${_text}\". Output:\n${_output}")
    endif()
endforeach()
message(STATUS "${SHADER} fails as expected")
