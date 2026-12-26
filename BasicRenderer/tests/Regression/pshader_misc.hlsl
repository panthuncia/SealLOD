// Review 2026-12-26, round 4 (pshader): the lens's pupil and wavelength samplers, the subsurface samplers and profiles, the hair fibre's
// scattering and the tone curves, for pshader_misc.cpp. PSHADER_PART picks the headers: each family has a compile of its own.
#define ResourceDescriptorIndex(name) 0u
#define OptionalResourceDescriptorIndex(name) 0u
#if PSHADER_PART == 0
#include "include/cbuffers.hlsli"
#include "include/lens/lensCamera.hlsli"
#elif PSHADER_PART == 1
// As Lighting/screenSpaceSubsurface.hlsl includes them.
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "MaterialsShaders/include/surfaceHeader.hlsli"
#ifndef SLAB_TABLE_GGX
#define SLAB_TABLE_GGX(i) (0.0f).xx
#define SLAB_TABLE_FON(i) (0.0f)
#define SLAB_TABLE_FUZZ(i) (0.0f).xxxx
#endif
#include "MaterialsShaders/include/slabSurface.hlsli"
#include "MaterialsShaders/include/slabSubsurfaceHybrid.hlsli"
#include "include/screenSpaceSubsurface.hlsli"
#elif PSHADER_PART == 2
#include "ORGHair/HairBsdfShared.h"
#else
#include "PostProcessing/tonemapping.hlsl"
#endif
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
#if PSHADER_PART == 0
	case 1u:
	{
		float area;
		r.a.xy = asuint(LensSamplePupilRegion(k.op.y, k.a, k.b, k.c.xy, area));
		r.a.z = asuint(area);
		break;
	}
	case 2u:
	{
		float3 weight;
		r.a.x = asuint(LensSampleWavelength(k.a.x, weight));
		r.b.xyz = asuint(weight);
		break;
	}
#elif PSHADER_PART == 1
	case 1u:
		r.a.x = asuint(SlabSubsurfaceSampleRadius(k.a.x, k.a.yz));
		break;
	case 2u:
		r.a.xyz = asuint(SlabSubsurfaceBurleyArea(k.a.x, k.b.xyz));
		r.b.xyz = asuint(ScreenSpaceSubsurfaceTransmittance(k.a.x, k.b.xyz));
		break;
	case 3u:
		r.a.xyz = asuint(SlabSubsurfaceSampleHg(k.a.xyz, k.a.w, k.b.xy));
		break;
	case 4u:
	{
		const float3 p = SlabSubsurfaceChannelProbabilities(k.a.xyz);
		r.a.xyz = asuint(p);
		r.a.w = asuint(SlabSubsurfaceFlight(k.b.xyz, p, k.c.xy));
		break;
	}
	case 5u:
	{
		const SlabSubsurfaceProfile p = SlabSubsurfaceMultipleProfile(k.a.xyz, k.b.xyz, k.a.w);
		r.a.xyz = asuint(p.d);
		r.b.xyz = asuint(p.energy);
		break;
	}
#elif PSHADER_PART == 2
	case 1u:
	{
		HairBsdfMaterial material;
		material.sigmaA = k.d.xyz;
		material.betaM = k.a.w;
		material.betaN = k.b.w;
		material.alpha = k.c.w;
		material.eta = k.d.w;
		const HairBsdfLobes lobes = HairBsdfForView(HairBsdfMakeLobes(material), k.a.xyz, k.b.xyz);
		r.a.xyz = asuint(HairBsdfEvaluate(lobes, k.a.xyz, k.b.xyz, k.c.xyz, 7u));
		float3 direction;
		r.b.xyz = asuint(HairBsdfEnvironmentSample(lobes, k.a.xyz, k.b.xyz, k.op.y & 3u, direction));
		r.a.w = asuint(direction.x + direction.y + direction.z);
		break;
	}
#else
	case 1u:
		r.a.xyz = asuint(reinhardJodie(k.a.xyz));
		break;
	case 2u:
		r.a.xyz = asuint(toneMap_KhronosPbrNeutral(k.a.xyz));
		break;
	case 3u:
		r.a.xyz = asuint(toneMapACES_Hill(k.a.xyz));
		break;
	case 4u:
		r.a.xyz = asuint(LinearToSRGB(k.a.xyz));
		break;
#endif
	default:
		break;
	}
	g_pshaderResults[id.x] = r;
}
