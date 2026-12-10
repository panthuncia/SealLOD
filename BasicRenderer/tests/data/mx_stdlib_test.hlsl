// MaterialsNodeImportGpuTests: each case calls one imported MaterialX function (mxStdlib.hlsli) through the generated
// dispatch on its packed input words and writes a status word and the output words. Layout mirrors
// MaterialsNodeImportGpuTests.cpp: a case is the function index then MX_STDLIB_MAX_IN_WORDS input words; a result is the
// status (1: dispatched) then MX_STDLIB_MAX_OUT_WORDS output words.

#include "MaterialsShaders/include/mxStdlib.hlsli"
#include "MaterialsShaders/include/mxStdlibDispatch.hlsli"

#define CASE_WORDS (1 + MX_STDLIB_MAX_IN_WORDS)
#define RESULT_WORDS (1 + MX_STDLIB_MAX_OUT_WORDS)

#include "slab_gpu_test_count.hlsli"
StructuredBuffer<uint> cases : register(t0);
RWStructuredBuffer<uint> results : register(u0);

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint count = SLAB_GPU_TEST_CASE_COUNT(uint);
    if (id.x >= count / CASE_WORDS)
    {
        return;
    }
    const uint base = id.x * CASE_WORDS;
    uint w[MX_STDLIB_MAX_IN_WORDS];
    for (uint i = 0; i < MX_STDLIB_MAX_IN_WORDS; ++i)
    {
        w[i] = cases[base + 1 + i];
    }
    uint o[MX_STDLIB_MAX_OUT_WORDS];
    const bool dispatched = mx_stdlib_dispatch(cases[base], w, o);
    results[id.x * RESULT_WORDS] = dispatched ? 1u : 0u;
    for (uint k = 0; k < MX_STDLIB_MAX_OUT_WORDS; ++k)
    {
        results[id.x * RESULT_WORDS + 1 + k] = dispatched ? o[k] : 0u;
    }
}
