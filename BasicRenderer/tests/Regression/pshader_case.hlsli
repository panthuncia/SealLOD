#ifndef PSHADER_CASE_HLSLI
#define PSHADER_CASE_HLSLI

// The case and result layout of the pshader_* kernels (pshader_support.h holds the C++ side). op.x picks the production function;
// results are stored as bits, so NaN payloads and packed words come back unchanged.
#include "slab_gpu_test_count.hlsli"

struct PshaderCase
{
	uint4 op;
	float4 a;
	float4 b;
	float4 c;
	float4 d;
};

struct PshaderResult
{
	uint4 a;
	uint4 b;
};

StructuredBuffer<PshaderCase> g_pshaderCases : register(t0);
RWStructuredBuffer<PshaderResult> g_pshaderResults : register(u0);

// Op 0 in every kernel: the control.
PshaderResult PshaderEcho(PshaderCase k)
{
	PshaderResult r;
	r.a = asuint(k.a);
	r.b = asuint(k.b + k.c);
	return r;
}

#endif // PSHADER_CASE_HLSLI
