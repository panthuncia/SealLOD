#ifndef HOST_MATERIALS_CLASSIFY_HLSLI
#define HOST_MATERIALS_CLASSIFY_HLSLI

// BasicRenderer's pixels for the module's material classification (MaterialsShaders/materialClassify.hlsl): the primary
// camera's visibility buffer at render resolution, binned by CLod's material slot and geometry features through the host's
// ClodHostMaterialBin (CLodHost/clod_material.hlsli). SARP grass pixels are shaded by its own pass and are not listed.
//
// Root constants (the CLod fetch's, set by the host's half of the pass, Integrations/Materials/Evaluation): the visible
// clusters, the Reyes dice queue and patch index base, the palette side band and the voxel bin; and the rows of the program
// bindings (Materials::Programs::Bindings, 0 when no material is bound to a compiled program).

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/instanceDrawRecordHelpers.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"
#include "include/visibilityPacking.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/materialFlags.hlsli"
#include "CLodHost/clod_material.hlsli"

// BrMaterialPrograms.h kProgramBindingRowsConstant.
#define MATERIALS_HOST_PROGRAM_BINDING_ROWS UintRootConstant18

// The material evaluation bin of a visibility pixel's cluster. CLod resolves the cluster's material slot and geometry
// features (Reyes patch, voxel); ClodHostMaterialBin turns them into a bin.
uint MaterialsHostClusterBin(uint clusterIndex)
{
    bool isReyesPatch = false;
    if (clusterIndex >= VISBUF_REYES_PATCH_INDEX_BASE && VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<CLodReyesDiceQueueEntry> diceQueue = ResourceDescriptorHeap[VISBUF_REYES_DICE_QUEUE_DESCRIPTOR_INDEX];
        clusterIndex = diceQueue[clusterIndex - VISBUF_REYES_PATCH_INDEX_BASE].visibleClusterIndex;
        isReyesPatch = true;
    }

    ByteAddressBuffer visibleClusterBuffer = ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX];
    const uint4 packedCluster = CLodLoadVisibleClusterPacked(visibleClusterBuffer, clusterIndex);
    if (CLodVisibleClusterIsVoxel(packedCluster))
    {
        return ClodHostMaterialBin(CLOD_MATERIAL_SLOT_INVALID, CLOD_GEOMETRY_FEATURE_VOXEL);
    }

    const uint drawRecordIndex = CLodVisibleClusterInstanceID(packedCluster);
    PerMeshInstanceBuffer instanceData = LoadMeshTemplateForDraw(drawRecordIndex);
    uint paletteIndex = 0u;
    if (CLodTemplateHasPalette(instanceData) && VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<uint2> sideBand = ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX];
        paletteIndex = sideBand[clusterIndex].y;
    }
    const uint materialSlot = CLodResolveMaterialSlot(instanceData, paletteIndex);
    // A material bound to a compiled program (Materials_Program_Bins.md) is evaluated in its program's bin. Reyes patches keep
    // their variant's bin: the program host fetches no displaced patch.
    if (MATERIALS_HOST_PROGRAM_BINDING_ROWS != 0u && !isReyesPatch)
    {
        const uint materialDataIndex = ClodHostMaterialDataIndex(materialSlot);
        if (materialDataIndex < MATERIALS_HOST_PROGRAM_BINDING_ROWS)
        {
            StructuredBuffer<uint2> bindings = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Bindings)];
            const uint2 binding = bindings[materialDataIndex];
            if (binding.x != 0u)
            {
                return binding.y;
            }
        }
    }
    return ClodHostMaterialBin(materialSlot, isReyesPatch ? CLOD_GEOMETRY_FEATURE_REYES_PATCH : 0u);
}

uint2 MaterialsHostClassifyExtent()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return uint2(perFrame.screenResX, perFrame.screenResY);
}

bool MaterialsHostClassifyPixel(uint2 pixel, out uint bin, out uint64_t visibility)
{
    bin = 0u;
    Texture2D<uint64_t> visibilityTexture = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PrimaryCamera::VisibilityTexture)];
    visibility = visibilityTexture[pixel];
    if (visibility == 0xFFFFFFFFFFFFFFFF)
    {
        return false; // no cluster visible
    }
    float depth;
    uint clusterIndex;
    uint primitive;
    UnpackVisKey(visibility, depth, clusterIndex, primitive);
    if (ClodVisKeyIsExternal(clusterIndex))
    {
        return false; // SARP grass
    }
    bin = MaterialsHostClusterBin(clusterIndex);
    return true;
}

#endif // HOST_MATERIALS_CLASSIFY_HLSLI
