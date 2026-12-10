#ifndef HOST_MATERIALS_CLASSIFY_HLSLI
#define HOST_MATERIALS_CLASSIFY_HLSLI

// BasicRenderer's pixels for the module's material classification (MaterialsShaders/materialClassify.hlsl): the primary
// camera's visibility buffer at render resolution, binned by CLod's material slot and geometry features through the host's
// ClodHostMaterialBin (CLodHost/clod_material.hlsli). SARP grass pixels are shaded by its own pass and are not listed.
//
// Root constants (the CLod fetch's, set by the host's half of the pass, Integrations/Materials/Evaluation): the visible
// clusters, the Reyes dice queue and patch index base, the palette side band and the voxel bin; and the rows of the program
// bindings (Materials::Programs::Bindings, 0 when no material is bound to a compiled program). Writes the program table's
// geometry variant demand (Materials::Programs::GeometryVariantDemand) for bound Reyes and voxel pixels whose program has no
// such bin yet.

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

// The program binding of a material table row (Materials::Programs::Bindings): instance row + 1 (0: not bound), the program's
// bin, its Reyes bin and its voxel bin (~0: none yet).
bool MaterialsHostProgramBinding(uint materialSlot, out uint4 binding)
{
    binding = uint4(0u, 0u, 0u, 0u);
    if (MATERIALS_HOST_PROGRAM_BINDING_ROWS == 0u)
    {
        return false;
    }
    const uint materialDataIndex = ClodHostMaterialDataIndex(materialSlot);
    if (materialDataIndex >= MATERIALS_HOST_PROGRAM_BINDING_ROWS)
    {
        return false;
    }
    StructuredBuffer<uint4> bindings = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::Bindings)];
    binding = bindings[materialDataIndex];
    return binding.x != 0u;
}

// The bin a bound material's Reyes patch or voxel pixel lists under: its program's host geometry variant for that
// representation, once built. Until then the pixel keeps its fixed-path variant's bin, and the instance's demand word asks for
// the geometry variant (bit 0 Reyes patch, bit 1 voxel), which the program table reads back to build it (BrMaterialPrograms.h).
uint MaterialsHostProgramGeometryVariantBin(uint4 binding, uint variantBinOfGeometry, uint demandBit, uint fallbackBin)
{
    if (variantBinOfGeometry != 0xFFFFFFFFu)
    {
        return variantBinOfGeometry;
    }
    RWStructuredBuffer<uint> demand = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Programs::GeometryVariantDemand)];
    if ((demand[binding.x - 1u] & demandBit) == 0u)
    {
        InterlockedOr(demand[binding.x - 1u], demandBit);
    }
    return fallbackBin;
}

// The material evaluation bin of a visibility pixel's cluster. CLod resolves the cluster's material slot and geometry
// features (Reyes patch, voxel); ClodHostMaterialBin turns them into a bin. A material bound to a compiled program
// (Materials_Program_Bins.md) is evaluated in its program's bin, or in its program's Reyes patch or voxel geometry variant
// bin (OP5 stage 3f).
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
    const uint drawRecordIndex = CLodVisibleClusterInstanceID(packedCluster);
    if (CLodVisibleClusterIsVoxel(packedCluster))
    {
        const uint voxelBin = ClodHostMaterialBin(CLOD_MATERIAL_SLOT_INVALID, CLOD_GEOMETRY_FEATURE_VOXEL);
        // The voxel's material: the root's palette entry in the side band's .y, as ClodFetchVoxel resolves it.
        if (MATERIALS_HOST_PROGRAM_BINDING_ROWS == 0u || VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX == 0xFFFFFFFFu)
        {
            return voxelBin;
        }
        StructuredBuffer<uint2> sideBand = ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX];
        const uint voxelSlot = CLodResolveMaterialSlot(LoadMeshTemplateForDraw(drawRecordIndex), sideBand[clusterIndex].y);
        uint4 voxelBinding;
        if (!MaterialsHostProgramBinding(voxelSlot, voxelBinding))
        {
            return voxelBin;
        }
        return MaterialsHostProgramGeometryVariantBin(voxelBinding, voxelBinding.w, 2u, voxelBin);
    }

    PerMeshInstanceBuffer instanceData = LoadMeshTemplateForDraw(drawRecordIndex);
    uint paletteIndex = 0u;
    if (CLodTemplateHasPalette(instanceData) && VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX != 0xFFFFFFFFu)
    {
        StructuredBuffer<uint2> sideBand = ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX];
        paletteIndex = sideBand[clusterIndex].y;
    }
    const uint materialSlot = CLodResolveMaterialSlot(instanceData, paletteIndex);
    const uint variantBin = ClodHostMaterialBin(materialSlot, isReyesPatch ? CLOD_GEOMETRY_FEATURE_REYES_PATCH : 0u);
    uint4 binding;
    if (!MaterialsHostProgramBinding(materialSlot, binding))
    {
        return variantBin;
    }
    return isReyesPatch ? MaterialsHostProgramGeometryVariantBin(binding, binding.z, 1u, variantBin) : binding.y;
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
