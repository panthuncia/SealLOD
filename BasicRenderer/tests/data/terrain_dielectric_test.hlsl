// The terrain's dielectric F0 for RenderingModuleGpuTests terrain-dielectric: production's direct evaluation, its per-layer samples and
// its page encoder. A slot name is its heap index, as in terrain_rvt_frame_test.hlsl; the order is the test's DielectricSlot.
//   TERRAIN_DIELECTRIC_DECODE=0   evaluates case i at the middle of region i % regions and encodes a block of varied colours with the
//                                 surface's F0 in its alpha, and again with the constant 255
//   TERRAIN_DIELECTRIC_DECODE=1   reads the first blocks back through a BC7 texture
#define ResourceDescriptorIndex(name) (name)
#define OptionalResourceDescriptorIndex(name) (name)
namespace Terrain
{
    enum Slot : uint
    {
        Sets, Frame, Layers, LayerRefs, Regions, StochasticLayers, WeightBlocks, TestResults, TestBlocks, TestAtlas,
        // Named by functions the test does not run; 16 and up are the test's textures.
        RvtInfo = 32, RvtClipInfos, RvtPageTable, RvtPageKeys, RvtPhysicalPageOwner, RvtPhysicalPageAtlas, RvtRequestMasks, RvtCounters,
        RvtStats, RvtAlbedoAtlas, RvtHeightAtlas, RvtMaterialAtlas, RvtNormalAtlas, RvtEncodeDispatchArgs, RvtGenerateDispatchArgs,
        RvtGenerationList, RvtHeightResidentCache, RvtRequestList, RvtScratchAlbedo, RvtScratchMaterial, RvtScratchNormal
    };
}
#define TERRAIN_RVT_GENERATION 1
#include "TerrainShaders/include/terrain.hlsli"
#include "TerrainShaders/include/terrainBc7Mode6.hlsli"

struct DielectricResult
{
    float albedo;       // the direct evaluation's
    float metallic;
    float dielectricF0;
    float layerF0;      // the F0 of TerrainSampleLayer's layers (terrain_land.mtlx's), blended by weight
    uint4 constantBlock;
    float pageMin;      // the block's 16 texels, decoded
    float pageMax;
};

[numthreads(64, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    const uint index = id.x;
    RWStructuredBuffer<DielectricResult> results = ResourceDescriptorHeap[Terrain::TestResults];
#if TERRAIN_DIELECTRIC_DECODE
    Texture2D<float4> atlas = ResourceDescriptorHeap[Terrain::TestAtlas];
    float low = 1.0f;
    float high = 0.0f;
    for (uint i = 0u; i < 16u; ++i)
    {
        const float f0 = TerrainRvtDecodeDielectricF0(atlas.Load(int3(index * 4u + (i & 3u), i >> 2u, 0)).a);
        low = min(low, f0);
        high = max(high, f0);
    }
    results[index].pageMin = low;
    results[index].pageMax = high;
#else
    StructuredBuffer<TerrainSetInfo> sets = ResourceDescriptorHeap[Terrain::Sets];
    const TerrainSetInfo terrain = sets[0];
    const float x = (float(index % terrain.regionCountX) + 0.5f) * terrain.regionSizeWorld;
    const float3 position = float3(x, 0.0f, -0.5f * terrain.regionSizeWorld);
    const float3 dpdx = float3(0.25f, 0.0f, 0.0f);
    const float3 dpdy = float3(0.0f, 0.0f, -0.25f);
    const float3 up = float3(0.0f, 1.0f, 0.0f);

    TerrainSurface surface = (TerrainSurface)0;
    TerrainEvaluateSurface(TERRAIN_SAMPLE_GEOMETRIC_DISPLACEMENT, 0u, position, dpdx, dpdy, up, 1.0f.xxx, surface);

    float layerF0 = 0.0f;
    float weights = 0.0f;
    TerrainLayerContext ctx;
    if (TerrainBuildLayerContext(TERRAIN_SAMPLE_GEOMETRIC_DISPLACEMENT, 0u, position, dpdx, dpdy, up, ctx))
    {
        TerrainHostFeedback feedback = (TerrainHostFeedback)0;
        for (uint slot = 0u; slot < ctx.region.layerRefCount; ++slot)
        {
            TerrainLayerSample layer;
            if (TerrainSampleLayer(ctx, slot, feedback, layer))
            {
                layerF0 += layer.weight * lerp(layer.dielectricF0, layer.baseColor.x, layer.metallic);
                weights += layer.weight;
            }
        }
    }

    // Colours that differ from case to case along two directions, so both of the encoder's low bits are chosen.
    float4 texels[16];
    float4 constantTexels[16];
    for (uint i = 0u; i < 16u; ++i)
    {
        const float3 base = frac(float3(index, index, index) * float3(0.137f, 0.311f, 0.573f)) * 0.7f;
        const float3 along = frac(float3(index, index, index) * float3(0.719f, 0.417f, 0.233f)) * 0.3f;
        const float3 color = base + along * (float(i) / 15.0f) + float3(0.0f, 0.02f, 0.0f) * float(i & 3u);
        texels[i] = TerrainRvtUnpackUnorm4x8Bytes(TerrainRvtPackUnorm4x8(float4(color, TerrainRvtEncodeDielectricF0(surface.dielectricF0))));
        constantTexels[i] = float4(texels[i].rgb, 255.0f);
    }
    RWStructuredBuffer<uint4> blocks = ResourceDescriptorHeap[Terrain::TestBlocks];
    blocks[index] = EncodeMode6Samples(texels).words;

    DielectricResult r = (DielectricResult)0;
    r.albedo = surface.albedo.x;
    r.metallic = surface.metallic;
    r.dielectricF0 = surface.dielectricF0;
    r.layerF0 = weights > 0.0f ? layerF0 / weights : -1.0f;
    r.constantBlock = EncodeMode6Samples(constantTexels).words;
    results[index] = r;
#endif
}
