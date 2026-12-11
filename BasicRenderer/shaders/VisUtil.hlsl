// Terrain region classification (TerrainRegionMaterialEvaluationPasses.h): the terrain pixels of the material list
// (materials::evaluation, MaterialsShaders/materialClassify.hlsl) binned again by terrain region.
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/instanceDrawRecordHelpers.hlsli"
#include "include/waveIntrinsicsHelpers.hlsli"
#include "include/visUtilCommon.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"
#include "include/visibilityPacking.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/materialFlags.hlsli"
#include "TerrainShaders/include/TerrainGpuTypes.h"

static const uint TERRAIN_REGION_BIN_COUNT = 65536u;
static const uint TERRAIN_INVALID_REGION_BIN = 0xffffffffu;

uint TerrainRegionBinFromPosition(uint terrainSetIndex, float3 positionWS)
{
    StructuredBuffer<TerrainSetInfo> terrainSets = ResourceDescriptorHeap[ResourceDescriptorIndex(Terrain::Sets)];
    TerrainSetInfo terrain = terrainSets[terrainSetIndex];
    if (terrain.regionSizeWorld <= 0.0f || terrain.regionCountX == 0u || terrain.regionCountY == 0u)
    {
        return TERRAIN_INVALID_REGION_BIN;
    }

    float2 skyrimXY = float2(positionWS.x, -positionWS.z);
    int2 regionCoord = int2(floor(skyrimXY / terrain.regionSizeWorld));
    if (regionCoord.x < terrain.minRegionX || regionCoord.y < terrain.minRegionY)
    {
        return TERRAIN_INVALID_REGION_BIN;
    }

    uint2 localRegion;
    localRegion.x = (uint)(regionCoord.x - terrain.minRegionX);
    localRegion.y = (uint)(regionCoord.y - terrain.minRegionY);
    if (localRegion.x >= terrain.regionCountX || localRegion.y >= terrain.regionCountY)
    {
        return TERRAIN_INVALID_REGION_BIN;
    }

    uint regionIndex = terrain.regionBase + localRegion.y * terrain.regionCountX + localRegion.x;
    if (regionIndex >= terrain.regionBase + terrain.regionCount)
    {
        return TERRAIN_INVALID_REGION_BIN;
    }
    return regionIndex < TERRAIN_REGION_BIN_COUNT ? regionIndex : TERRAIN_INVALID_REGION_BIN;
}

struct TerrainRegionMaterialEvaluationIndirectArgs {
    uint terrainSetIndex;
    uint regionIndex;
    uint baseOffset;
    uint count;
    uint dispatchXDimension;
    uint dispatchX;
    uint dispatchY;
    uint dispatchZ;
};

struct DispatchIndirectArgs {
    uint dispatchX;
    uint dispatchY;
    uint dispatchZ;
};

float3 ReconstructWorldPositionFromVisibilityDepth(uint2 pixel, float linearDepth)
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<Camera> cameras = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::CameraBuffer)];
    Camera cam = cameras[perFrame.mainCameraIndex];
    float2 winSize = float2(perFrame.screenResX, perFrame.screenResY);
    float2 pixelUv = (float2(pixel) + 0.5f) / winSize;
    float2 ndc = float2(pixelUv.x * 2.0f - 1.0f, 1.0f - pixelUv.y * 2.0f);
    float4 viewFar = mul(float4(ndc, 1.0f, 1.0f), cam.projectionInverse);
    viewFar.xyz /= max(abs(viewFar.w), 1.0e-6f);
    float viewScale = linearDepth / max(abs(viewFar.z), 1.0e-6f);
    float3 viewPosition = viewFar.xyz * viewScale;
    float4 worldPosition = mul(float4(viewPosition, 1.0f), cam.viewInverse);
    return worldPosition.xyz / max(abs(worldPosition.w), 1.0e-6f);
}

[shader("compute")]
[numthreads(1, 1, 1)]
void BuildTerrainRegionCommandBuildDispatchArgsCS(uint3 tid : SV_DispatchThreadID)
{
    StructuredBuffer<uint> activeCountBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionActiveCountBuffer)];
    RWStructuredBuffer<DispatchIndirectArgs> outArgs = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::IndirectCommandBuffers::TerrainRegionMaterialEvaluationCommandBuildDispatchArgsBuffer)];

    uint activeRegionCount = activeCountBuffer[0];
    DispatchIndirectArgs args;
    args.dispatchX = max(1u, (activeRegionCount + 63u) / 64u);
    args.dispatchY = 1u;
    args.dispatchZ = 1u;
    outArgs[0] = args;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void ClearTerrainRegionCountersCS(uint3 tid : SV_DispatchThreadID)
{
    uint regionCount = MATERIALS_TERRAIN_REGION_COUNT;
    RWStructuredBuffer<uint> counts = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionPixelCountBuffer)];
    RWStructuredBuffer<uint> cursors = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionWriteCursorBuffer)];
    RWStructuredBuffer<uint> activeCount = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionActiveCountBuffer)];

    if (tid.x < regionCount)
    {
        counts[tid.x] = 0u;
        cursors[tid.x] = 0u;
    }
    if (tid.x == 0u)
    {
        activeCount[0] = 0u;
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void TerrainRegionHistogramFromMaterialRangeCS(uint3 tid : SV_DispatchThreadID)
{
    uint baseOffset = IndirectCommandSignatureRootConstant1;
    uint count = IndirectCommandSignatureRootConstant2;
    uint dispatchXDimension = IndirectCommandSignatureRootConstant3;
    uint terrainSetIndex = MATERIALS_TERRAIN_REGION_RANGE_SET;
    uint idx = tid.y * dispatchXDimension + tid.x;
    if (idx >= count)
    {
        return;
    }

    StructuredBuffer<PixelRef> pixelList = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::PixelList)];
    Texture2D<uint64_t> visibility = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    RWStructuredBuffer<uint> regionCounts = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionPixelCountBuffer)];
    RWStructuredBuffer<uint> activeRegions = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionActiveListBuffer)];
    RWStructuredBuffer<uint> activeCount = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionActiveCountBuffer)];

    PixelRef ref = pixelList[baseOffset + idx];
    uint2 pixel = uint2(ref.pixelXY & 0xFFFFu, ref.pixelXY >> 16);
    uint64_t vis = (uint64_t(ref.visibilityKey.y) << 32) | ref.visibilityKey.x;
    if (vis == 0xFFFFFFFFFFFFFFFF)
    {
        return;
    }

    float depth;
    uint clusterIndex;
    uint primID;
    UnpackVisKey(vis, depth, clusterIndex, primID);
    uint regionIndex = TerrainRegionBinFromPosition(terrainSetIndex, ReconstructWorldPositionFromVisibilityDepth(pixel, depth));
    if (regionIndex == TERRAIN_INVALID_REGION_BIN)
    {
        return;
    }

    uint4 groupMask = WaveMatch(regionIndex);
    uint groupSize = CountBits128(groupMask);
    uint lane = WaveGetLaneIndex();
    uint leaderLane = GetWaveGroupLeaderLane(groupMask);

    uint oldCount = 0u;
    if (lane == leaderLane)
    {
        InterlockedAdd(regionCounts[regionIndex], groupSize, oldCount);
        if (oldCount == 0u)
        {
            uint activeSlot = 0u;
            InterlockedAdd(activeCount[0], 1u, activeSlot);
            if (activeSlot < TERRAIN_REGION_BIN_COUNT)
            {
                activeRegions[activeSlot] = regionIndex;
            }
        }
    }
}

[shader("compute")]
[numthreads(64, 1, 1)]
void TerrainRegionListFromMaterialRangeCS(uint3 tid : SV_DispatchThreadID)
{
    uint baseOffset = IndirectCommandSignatureRootConstant1;
    uint count = IndirectCommandSignatureRootConstant2;
    uint dispatchXDimension = IndirectCommandSignatureRootConstant3;
    uint terrainSetIndex = MATERIALS_TERRAIN_REGION_RANGE_SET;
    uint idx = tid.y * dispatchXDimension + tid.x;
    if (idx >= count)
    {
        return;
    }

    StructuredBuffer<PixelRef> pixelList = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Evaluation::PixelList)];
    Texture2D<uint64_t> visibility = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    StructuredBuffer<uint> regionOffsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionOffsetBuffer)];
    RWStructuredBuffer<uint> regionCursors = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionWriteCursorBuffer)];
    RWStructuredBuffer<PixelRef> terrainPixelList = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionPixelListBuffer)];

    PixelRef ref = pixelList[baseOffset + idx];
    uint2 pixel = uint2(ref.pixelXY & 0xFFFFu, ref.pixelXY >> 16);
    uint64_t vis = visibility[pixel];
    if (vis == 0xFFFFFFFFFFFFFFFF)
    {
        return;
    }

    float depth;
    uint clusterIndex;
    uint primID;
    UnpackVisKey(vis, depth, clusterIndex, primID);
    uint regionIndex = TerrainRegionBinFromPosition(terrainSetIndex, ReconstructWorldPositionFromVisibilityDepth(pixel, depth));
    if (regionIndex == TERRAIN_INVALID_REGION_BIN)
    {
        return;
    }

    uint4 groupMask = WaveMatch(regionIndex);
    uint groupSize = CountBits128(groupMask);
    uint lane = WaveGetLaneIndex();
    uint leaderLane = GetWaveGroupLeaderLane(groupMask);

    uint groupBase = 0u;
    if (lane == leaderLane)
    {
        InterlockedAdd(regionCursors[regionIndex], groupSize, groupBase);
    }
    groupBase = WaveReadLaneAt(groupBase, leaderLane);

    uint rankInGroup = GetLaneRankInGroup(groupMask, lane);
    terrainPixelList[regionOffsets[regionIndex] + groupBase + rankInGroup] = ref;
}

[shader("compute")]
[numthreads(64, 1, 1)]
void BuildTerrainRegionEvaluateIndirectArgsCS(uint3 tid : SV_DispatchThreadID)
{
    uint maxRegionCommands = MATERIALS_TERRAIN_REGION_COUNT;
    uint terrainSetIndex = MATERIALS_TERRAIN_REGION_COMMAND_SET;
    if (tid.x >= maxRegionCommands)
    {
        return;
    }

    StructuredBuffer<uint> activeCountBuffer = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionActiveCountBuffer)];
    StructuredBuffer<uint> activeRegions = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionActiveListBuffer)];
    StructuredBuffer<uint> counts = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionPixelCountBuffer)];
    StructuredBuffer<uint> offsets = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::VisUtil::TerrainRegionOffsetBuffer)];
    RWStructuredBuffer<TerrainRegionMaterialEvaluationIndirectArgs> outArgs = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::IndirectCommandBuffers::TerrainRegionMaterialEvaluationCommandBuffer)];

    uint activeRegionCount = activeCountBuffer[0];
    if (tid.x >= activeRegionCount)
    {
        outArgs[tid.x] = (TerrainRegionMaterialEvaluationIndirectArgs)0;
        return;
    }

    uint regionIndex = activeRegions[tid.x];
    uint count = counts[regionIndex];
    TerrainRegionMaterialEvaluationIndirectArgs args = (TerrainRegionMaterialEvaluationIndirectArgs)0;
    if (count != 0u)
    {
        uint groupsNeeded = (count + MATERIAL_EXECUTION_GROUP_SIZE - 1u) / MATERIAL_EXECUTION_GROUP_SIZE;
        const uint kMaxDim = 65535u;
        uint dispatchX = min((uint)ceil(sqrt((float)groupsNeeded)), kMaxDim);
        dispatchX = max(dispatchX, 1u);
        uint dispatchY = min((groupsNeeded + dispatchX - 1u) / dispatchX, kMaxDim);
        args.terrainSetIndex = terrainSetIndex;
        args.regionIndex = regionIndex;
        args.baseOffset = offsets[regionIndex];
        args.count = count;
        args.dispatchXDimension = dispatchX * MATERIAL_EXECUTION_GROUP_SIZE;
        args.dispatchX = dispatchX;
        args.dispatchY = dispatchY;
        args.dispatchZ = 1u;
    }
    outArgs[tid.x] = args;
}

// Build per-material indirect compute args.
// Inputs:
//  - counts[m] = number of pixels for material m
//  - offsets[m] = base offset into PixelListBuffer where this material's pixels start
