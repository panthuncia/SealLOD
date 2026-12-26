// Review 2026-12-26, round 6 (stoter): the terrain RVT's clip selection and height lookup, for stoter6_gpu.cpp. A slot name is its heap
// index, as in tests/data/terrain_rvt_frame_test.hlsl; the test fills the first three.
#define ResourceDescriptorIndex(name) (name)
#define OptionalResourceDescriptorIndex(name) (name)
namespace Terrain
{
	enum Slot : uint
	{
		RvtHeightResidentCache, RvtPhysicalPageAtlas, RvtHeightAtlas,
		// Named by functions the test does not run.
		RvtInfo, RvtClipInfos, RvtPageTable, RvtPageKeys, RvtPhysicalPageOwner, RvtRequestMasks, RvtCounters, RvtStats, Sets, Frame,
		LayerRefs, Layers, Regions, StochasticLayers, WeightBlocks, RvtAlbedoAtlas, RvtMaterialAtlas, RvtNormalAtlas,
		RvtEncodeDispatchArgs, RvtGenerateDispatchArgs, RvtGenerationList, RvtRequestList, RvtScratchAlbedo, RvtScratchMaterial,
		RvtScratchNormal
	};
}
#include "TerrainShaders/include/terrainRvtCommon.hlsli"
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

	TerrainRvtInfo info = (TerrainRvtInfo)0;
	TerrainSetInfo terrain = (TerrainSetInfo)0;
	info.pageSize = 128u;
	info.physicalTileTexelSide = 136u;
	info.borderTexels = 4u;
	info.physicalAtlasPagesWide = 1u;
	info.physicalAtlasPagesHigh = 1u;
	info.physicalAtlasPoolCount = 1u;
	info.maxPhysicalPages = 1u;
	info.maxTerrainSets = 1u;

#if defined(STOTER_CLIP)
	// a: footprint, page world size, mip offset. op.y: clip levels.
	info.maxClipLevels = k.op.y;
	info.mipCount = k.op.y;
	info.pageTableResolution = 128u;
	info.maxVirtualPageTableEntries = 128u * 128u * k.op.y;
	info.basePageWorldSize = k.a.y;
	info.mipOffset = k.a.z;
	r.a.x = TerrainRvtSelectClipForFootprintWorld(info, terrain, k.op.y, k.a.x);
#else
	// One clip of a 16 x 16 page terrain, a world unit a page; the 4 x 4 table's window starts at page (4, 4).
	// a.xy, a.zw, b.xy: three points of the terrain plane.
	info.maxClipLevels = 1u;
	info.mipCount = 1u;
	info.pageTableResolution = 4u;
	info.maxVirtualPageTableEntries = 16u;
	info.basePageWorldSize = 1.0f;
	terrain.regionCountX = 16u;
	terrain.regionCountY = 16u;
	terrain.regionCount = 256u;
	terrain.regionSizeWorld = 1.0f;

	TerrainRvtSampleContext ctx = (TerrainRvtSampleContext)0;
	ctx.info = info;
	ctx.terrain = terrain;
	ctx.terrainSize = 16.0f.xx;
	ctx.terrainClipCount = 1u;
	ctx.valid = 1u;

	TerrainRvtClipInfo clip = (TerrainRvtClipInfo)0;
	clip.tableResolution = 4u;
	clip.originPage = uint2(4u, 4u);
	clip.terrainPageCount = uint2(16u, 16u);
	clip.pageWorldSize = 1.0f;
	clip.invPageWorldSize = 1.0f;
	clip.valid = 1u;
	clip.terrainClipCount = 1u;

	bool hit0, hit1, hit2;
	float height0, height1, height2;
	// The terrain plane's y is -z in the world.
	TerrainRvtTrySampleHeightContextAtClipInfo3(ctx, clip, float3(k.a.x, 0.0f, -k.a.y), float3(k.a.z, 0.0f, -k.a.w), float3(k.b.x, 0.0f, -k.b.y),
		false, hit0, hit1, hit2, height0, height1, height2);
	r.a = uint4(hit0 ? 1u : 0u, hit1 ? 1u : 0u, hit2 ? 1u : 0u, 1u);
	r.b.xyz = asuint(float3(height0, height1, height2));
#endif
	g_pshaderResults[id.x] = r;
}
