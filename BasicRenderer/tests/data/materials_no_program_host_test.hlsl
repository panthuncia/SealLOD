// MaterialsProgramHostRequired (cmake/ExpectShaderCompileError.cmake): a shader that includes materialProgram.hlsli without
// naming a program host (MATERIALS_PROGRAM_HOST_FILE) must not compile, and the error must name this shader (OD25).

#include "MaterialsShaders/include/materialProgram.hlsli"

[numthreads(1, 1, 1)]
void main()
{
}
