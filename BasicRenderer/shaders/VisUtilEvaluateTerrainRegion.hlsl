#define TERRAIN_REGION_GROUPSHARED_WEIGHTS 1
#define TERRAIN_REGION_KNOWN_REGION 1
// Terrain region evaluation writes the surface through the materials module (Materials_Module_Plan.md MM7): BasicRenderer's
// pixel resolve (MaterialsHost/materials_evaluation.hlsli) and the module's surface write. It reads neither the resolved
// texture table nor binding spans.
#define MATERIALS_HOST_NO_EVALUATION_DEFAULTS 1
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/visUtilCommon.hlsli"
#include "MaterialsShaders/include/materialEvaluation.hlsli"

[shader("compute")]
[numthreads(MATERIAL_EXECUTION_GROUP_SIZE, 1, 1)]
void EvaluateTerrainRegionMaterialGroupCS(
    uint3 dispatchThreadId : SV_DispatchThreadID,
    uint groupIndex : SV_GroupIndex)
{
    uint terrainSetIndex = IndirectCommandSignatureRootConstant0;
    uint regionIndex = IndirectCommandSignatureRootConstant1;
    uint baseOffset = IndirectCommandSignatureRootConstant2;
    uint count = IndirectCommandSignatureRootConstant3;
    uint dispatchXDimension = IndirectCommandSignatureRootConstant4;

    StructuredBuffer<TerrainSetInfo> terrainSets = ResourceDescriptorHeap[ResourceDescriptorIndex(Terrain::Sets)];
    StructuredBuffer<TerrainRegionInfo> terrainRegions = ResourceDescriptorHeap[ResourceDescriptorIndex(Terrain::Regions)];
    StructuredBuffer<uint> terrainWeightBlocks = ResourceDescriptorHeap[ResourceDescriptorIndex(Terrain::WeightBlocks)];
    TerrainLoadRegionWeightBlocksToShared(terrainSets, terrainRegions, terrainWeightBlocks, terrainSetIndex, regionIndex, groupIndex);

    uint idx = dispatchThreadId.y * dispatchXDimension + dispatchThreadId.x;
    if (idx >= count)
    {
        return;
    }

    StructuredBuffer<PixelRef> pixelList = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionPixelListBuffer)];
    PixelRef ref = pixelList[baseOffset + idx];

    const uint2 pixel = MaterialPixelRefPixel(ref);
    Texture2D<uint64_t> visibilityTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    MaterialEvaluatePixel(pixel, visibilityTexture[pixel]);
}
