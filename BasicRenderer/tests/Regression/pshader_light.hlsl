// Review 2026-12-26, round 4 (pshader): the lights', froxel grid's and environment's functions, for pshader_light.cpp.
#define ResourceDescriptorIndex(name) 0u
#define OptionalResourceDescriptorIndex(name) 0u
#include "include/cbuffers.hlsli"
#include "include/lightModel.hlsli"
#include "include/lightGrid.hlsli"
#include "include/environmentIrradiance.hlsli"
#include "include/environmentBright.hlsli"
#include "include/pathTracingRandom.hlsli"
#include "include/materialUvTransform.hlsli"
#include "include/screenSpaceSubsurface.hlsli"
#include "pshader_case.hlsli"

StructuredBuffer<EnvironmentSH> g_environments : register(t1);

PerFrameBuffer GridFrame(PshaderCase k)
{
	PerFrameBuffer frame = (PerFrameBuffer)0;
	frame.lightClusterGridSizeX = uint(k.b.x);
	frame.lightClusterGridSizeY = uint(k.b.y);
	frame.lightClusterGridSizeZ = uint(k.b.z);
	frame.lightGridTileSize = uint(k.b.w);
	frame.clusterZSplitDepth = k.a.w;
	return frame;
}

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
		r.a.x = asuint(LightDistanceFalloff(k.a.x, k.a.y, k.a.z));
		break;
	case 2u:
		r.a.x = asuint(LightSpotFalloff(k.a.xyz, k.b.xyz, k.c.x, k.c.y));
		break;
	case 3u:
		r.a.xyz = asuint(LightSampleConeDirection(k.a.xyz, k.a.w, k.b.xy));
		break;
	case 4u:
	{
		float3 t, b;
		LightBuildOrthonormalBasis(k.a.xyz, t, b);
		r.a.xyz = asuint(t);
		r.b.xyz = asuint(b);
		break;
	}
	case 5u:
	{
		const PerFrameBuffer frame = GridFrame(k);
		r.a.x = asuint(LightGridSliceCoordinate(k.a.x, frame, k.a.y, k.a.z));
		const uint slice = LightGridSlice(k.a.x, frame, k.a.y, k.a.z);
		r.a.y = slice;
		r.a.z = asuint(LightGridSliceBoundary(slice, frame, k.a.y, k.a.z));
		r.a.w = asuint(LightGridSliceBoundary(slice + 1u, frame, k.a.y, k.a.z));
		const uint2 tile = LightGridTile(k.op.yz, frame);
		r.b.xy = tile;
		r.b.z = LightGridCellIndex(uint3(tile, slice), frame);
		r.b.w = LightGridCellCount(frame);
		break;
	}
	case 6u:
	{
		const float3 direction = EnvironmentBrightSample(g_environments, k.op.y, k.a.x, k.a.yz);
		r.a.xyz = asuint(direction);
		r.a.w = asuint(EnvironmentBrightPdf(g_environments, k.op.y, direction));
		break;
	}
	case 7u:
	{
		const float4 cone = g_environments[k.op.y].brightCone;
		const float3 direction = EnvironmentBrightCellDirection(cone, k.op.z, k.a.xy);
		uint cell;
		const bool inside = EnvironmentBrightCellOf(cone, direction, cell);
		r.a.xyz = asuint(direction);
		r.a.w = inside ? cell : 0xFFFFFFFFu;
		r.b.x = asuint(EnvironmentBrightCellFraction(k.op.z));
		break;
	}
	case 8u:
		r.a.xyz = asuint(EnvironmentIrradiance(g_environments, k.op.y, k.a.xyz));
		break;
	case 9u:
		r.a.x = asuint(kEnvironmentSHScale[min(k.op.y, 8u)]);
		r.a.y = asuint(EnvironmentSHBasis(k.op.y, k.a.xyz));
		break;
	case 10u:
	{
		PathRng rng = PathRngCreate(k.op.yz, k.op.w, uint(k.a.x));
		const float2 first = PathRngNext2(rng);
		r.a.xy = asuint(first);
		r.a.z = asuint(PathRngNext1(rng));
		r.a.w = asuint(PathRngNext1(rng));
		break;
	}
	case 11u:
		r.a.xy = asuint(ApplyMaterialUvTransformToUv(k.a, k.b.xy, k.b.zw));
		r.a.zw = asuint(ApplyMaterialUvTransformToGradient(k.a, k.c.xy));
		r.b.x = asuint(MaterialUvTransformFootprintScale(k.a));
		break;
	case 12u:
		r.a.xyz = asuint(ScreenSpaceSubsurfaceUnpackUnit(ScreenSpaceSubsurfacePackUnit(k.a.xyz)));
		break;
	case 13u:
	{
		const ScreenSpaceSubsurfaceProfile p = ScreenSpaceSubsurfaceUnpack(ScreenSpaceSubsurfacePack(k.a.xyz, k.b.xyz, k.c.xyz));
		r.a.xyz = asuint(p.energy);
		r.b.xyz = asuint(p.d);
		break;
	}
	case 14u:
	{
		// A light at a, travelling along b, seen from c; d: range, source radius, outer and inner cosine.
		LightInfo light = (LightInfo)0;
		light.type = k.op.y;
		light.posWorldSpace = float4(k.a.xyz, 1.0f);
		light.dirWorldSpace = float4(k.b.xyz, 0.0f);
		light.color = float4(1.0f, 0.5f, 0.25f, k.a.w);
		light.range = k.d.x;
		light.sourceRadius = k.d.y;
		light.outerConeCos = k.d.z;
		light.innerConeCos = k.d.w;
		const LightFragmentData data = EvaluateLightAtPoint(light, k.c.xyz);
		r.a.xyz = asuint(LightIncidentRadiance(data));
		r.a.w = LightInRange(light, data) ? 1u : 0u;
		r.b.xyz = asuint(data.lightToFrag);
		r.b.w = asuint(data.distance);
		break;
	}
	default:
		break;
	}
	g_pshaderResults[id.x] = r;
}
