// Review 2026-12-26, round 4 (pshader): the stochastic lighting module's samplers and packing, for pshader_stochastic.cpp.
#define ResourceDescriptorIndex(name) 0u
#define OptionalResourceDescriptorIndex(name) 0u
#include "StochasticShaders/include/stochasticCommon.hlsli"
#include "StochasticShaders/include/stochasticSplit.hlsli"
#include "pshader_case.hlsli"

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
	if (id.x >= SLAB_GPU_TEST_CASE_COUNT(PshaderCase))
	{
		return;
	}
	const PshaderCase k = g_pshaderCases[id.x];
	PshaderResult r = (PshaderResult)0;
	switch (k.op.x)
	{
	case 0u:
		r = PshaderEcho(k);
		break;
	case 1u:
	{
		StochasticLightShape shape = (StochasticLightShape)0;
		shape.kind = k.op.y;
		shape.position = k.a.xyz;
		shape.sourceRadius = k.a.w;
		shape.direction = k.b.xyz;
		shape.halfAngle = k.b.w;
		RayDesc ray;
		r.b.y = StochasticLightShadowRayFrom(shape, k.c.xyz, k.d.xy, ray) ? 1u : 0u;
		r.a.xyz = asuint(ray.Direction);
		r.a.w = asuint(ray.TMax);
		r.b.x = asuint(ray.TMin);
		break;
	}
	case 2u:
	{
		float2 u = k.a.xy;
		uint quadrant;
		r.a.z = asuint(StochasticSampleQuadrant(k.op.y, u, quadrant));
		r.a.xy = asuint(u);
		r.a.w = quadrant;
		r.b.x = StochasticQuadrantOf(u);
		break;
	}
	case 3u:
	{
		const uint entry = StochasticPackEntry(k.op.y, k.op.z, k.op.w);
		r.a.x = entry;
		r.a.y = entry & STOCHASTIC_ENTRY_INDEX_MASK;
		const uint packed = StochasticPackRayPixel(k.op.yz, k.op.w & 3u);
		r.a.zw = StochasticRayPixel(packed);
		r.b.x = StochasticRaySlot(packed);
		break;
	}
	case 4u:
		// Beside the pixel word's other fields, all set.
		r.a.x = asuint(StochasticDecodeBound(StochasticEncodeBound(k.a.x) | ~(STOCHASTIC_PIXEL_BOUND_MASK << STOCHASTIC_PIXEL_BOUND_SHIFT)));
		r.a.y = StochasticEncodeBound(k.a.x) & ~(STOCHASTIC_PIXEL_BOUND_MASK << STOCHASTIC_PIXEL_BOUND_SHIFT);
		break;
	case 5u:
		r.a.xyz = asuint(StochasticUnpackRgb9e5(StochasticPackRgb9e5(k.a.xyz, k.a.w)));
		break;
	case 6u:
	{
		StochasticRng rng = StochasticRngCreate(k.op.yz, k.op.w, uint(k.a.x));
		r.a.xy = asuint(StochasticRngNext2(rng));
		r.a.z = asuint(StochasticRngNext(rng));
		r.a.w = asuint(StochasticTemporalSequence(k.op.yz, k.op.w, uint(k.a.x)));
		break;
	}
	default:
		break;
	}
	g_pshaderResults[id.x] = r;
}
