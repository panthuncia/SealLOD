#ifndef HOST_MATERIALS_CLASSIFY_HLSLI
#define HOST_MATERIALS_CLASSIFY_HLSLI

// BasicRenderer's pixels for the module's material classification (MaterialsShaders/materialClassify.hlsl): the primary
// camera's visibility buffer at render resolution, binned by CLod's material slot and geometry features through the host's
// ClodHostMaterialBin (CLodHost/clod_material.hlsli). SARP grass pixels are shaded by its own pass and are not listed.
//
// Root constants (the CLod fetch's, set by the host's half of the pass, Integrations/Materials/Evaluation): the visible
// clusters, the Reyes dice queue and patch index base, the palette side band; and the host's own (materialsHostRootConstants.h):
// the voxel bin, the rows of the program bindings and the reflection hits.
//
// Compose lists (OP7.6; MaterialsShaders/materialClassify.hlsl, MATERIALS_HOST_CLASSIFY_COMPOSE): a primary triangle pixel whose
// material row's record has its compose word (an object drawing the row opted into a Field source) is listed for the compose
// pass. Reflection hits, Reyes patches and voxels are not (Materials_Cutover.md W60, W63).

#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/instanceDrawRecordHelpers.hlsli"
#include "PerPassRootConstants/visUtilRootConstants.h"
#include "include/visibilityPacking.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/materialFlags.hlsli"
#include "CLodHost/clod_material.hlsli"
#include "MaterialsHost/materials_program_binding.hlsli"

// The program binding of a material table row (its row record's binding, materialRowRecord.hlsli): instance row + 1 (0: not bound), the program's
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
    binding = MaterialsHostLoadProgramBinding(materialDataIndex);
    return binding.x != 0u;
}

// The bin a bound material's Reyes patch or voxel pixel lists under: its program's host geometry variant for that
// representation, once built. The program table makes the variants at bind, for programs whose material has that geometry
// (BrMaterialPrograms.h; docs/material/Materials_Cutover.md stage 5b). Until one is live the pixel keeps its fixed-path
// variant's bin.
uint MaterialsHostProgramGeometryVariantBin(uint variantBinOfGeometry, uint fallbackBin)
{
    return variantBinOfGeometry != 0xFFFFFFFFu ? variantBinOfGeometry : fallbackBin;
}

// The material evaluation bin of a visibility pixel's cluster. CLod resolves the cluster's material slot and geometry
// features (Reyes patch, voxel); ClodHostMaterialBin turns them into a bin. A material bound to a compiled program
// (Materials_Program_Bins.md) is evaluated in its program's bin, or in its program's Reyes patch or voxel geometry variant
// bin (OP5 stage 3f).
uint MaterialsHostClusterBin(uint clusterIndex, out bool compose)
{
    compose = false;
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
        return MaterialsHostProgramGeometryVariantBin(voxelBinding.w, voxelBin);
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
    if (!isReyesPatch && MATERIALS_HOST_PROGRAM_BINDING_ROWS != 0u)
    {
        const uint materialDataIndex = ClodHostMaterialDataIndex(materialSlot);
        compose = materialDataIndex < MATERIALS_HOST_PROGRAM_BINDING_ROWS && BrLoadMaterialRowRecord(materialDataIndex).compose != 0u;
    }
    uint4 binding;
    if (!MaterialsHostProgramBinding(materialSlot, binding))
    {
        return variantBin;
    }
    return isReyesPatch ? MaterialsHostProgramGeometryVariantBin(binding.z, variantBin) : binding.y;
}

// The hit classification (stage 7; docs/material/Materials_Cutover.md): with MATERIALS_HOST_RAY_HITS a sample is a reflection
// ray's hit at a pixel (RayTracedReflectionsPass.h's hit buffer, MATERIALS_HOST_RAY_HITS_BUFFER), listed under its program's bin while its
// material row is live on a program whose ray hit variant is built (its row record's rayHitBin). Other hits are the fixed
// hit shade's.
#if defined(MATERIALS_HOST_RAY_HITS)
#include "include/reflections/rayTracedReflectionHitRecord.hlsli"
#endif

uint2 MaterialsHostClassifyExtent()
{
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    return uint2(perFrame.screenResX, perFrame.screenResY);
}

#define MATERIALS_HOST_CLASSIFY_COMPOSE 1

bool MaterialsHostClassifyPixel(uint2 pixel, out uint bin, out uint64_t visibility, out bool compose)
{
    bin = 0u;
    compose = false;
#if defined(MATERIALS_HOST_RAY_HITS)
    visibility = 0u;
    ConstantBuffer<PerFrameBuffer> perFrame = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::PerFrameBuffer)];
    StructuredBuffer<CLodRtReflectionHit> hits = ResourceDescriptorHeap[MATERIALS_HOST_RAY_HITS_BUFFER];
    const CLodRtReflectionHit hit = hits[pixel.y * perFrame.screenResX + pixel.x];
    if (hit.drawRecord == CLOD_RT_REFLECTION_NO_HIT)
    {
        return false;
    }
    bin = CLodRtReflectionHitBin(hit);
    return bin != 0xFFFFFFFFu;
#else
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
    bin = MaterialsHostClusterBin(clusterIndex, compose);
    return true;
#endif
}

bool MaterialsHostClassifyPixel(uint2 pixel, out uint bin, out uint64_t visibility)
{
    bool compose;
    return MaterialsHostClassifyPixel(pixel, bin, visibility, compose);
}

#endif // HOST_MATERIALS_CLASSIFY_HLSLI
