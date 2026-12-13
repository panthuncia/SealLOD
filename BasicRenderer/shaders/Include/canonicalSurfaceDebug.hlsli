#ifndef CANONICAL_SURFACE_DEBUG_HLSLI
#define CANONICAL_SURFACE_DEBUG_HLSLI

// The debug views of a terrain pixel (BasicRenderer output types other than OUTPUT_COLOR): the terrain surface node writes them
// from its sample and surface when its program evaluates a pixel (MaterialsHost/terrain_surface_node.hlsli). The geometry views
// read the sample's visible cluster (a Reyes patch's source cluster); the terrain's own views its TerrainSurface. Requires
// CLod's fetch (ClodGeometrySample) and the visibility root constants (visUtilRootConstants.h).

#include "include/materials/materialDebugViews.hlsli"
#include "include/debugPayload.hlsli"
#include "include/outputTypes.hlsli"
#include "include/clodStructs.hlsli"
#include "include/visibleClusterPacking.hlsli"
#include "include/materials/terrainMaterial.hlsli"

bool CLodAssemblyPartDebugColor(uint visClusterIndex, out float3 debugColor)
{
    debugColor = 0.0f.xxx;

    if (VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX == 0xFFFFFFFFu)
    {
        return false;
    }

    StructuredBuffer<uint2> visibleClusterTransformIndices =
        ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX];
    const uint assemblyTransformIndex = visibleClusterTransformIndices[visClusterIndex].x;

    ByteAddressBuffer visibleClusterBuffer = ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX];
    const uint4 packedCluster = CLodLoadVisibleClusterPacked(visibleClusterBuffer, visClusterIndex);
    const uint instanceIndex = CLodVisibleClusterInstanceID(packedCluster);
    const uint localGroupId = CLodVisibleClusterGroupID(packedCluster);

    const uint clodMeshMetadataIndex = ClodLoadMeshMetadataIndexForDraw(instanceIndex);
    StructuredBuffer<CLodMeshMetadata> metadataBuffer =
        ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::MeshMetadata)];
    const CLodMeshMetadata metadata = metadataBuffer[clodMeshMetadataIndex];

    StructuredBuffer<ClusterLODGroup> groups =
        ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::Groups)];
    const ClusterLODGroup group = groups[localGroupId];

    if ((group.flags & CLOD_GROUP_FLAG_IS_ASSEMBLY_VOXEL) != 0u)
    {
        // Parent assembly LOD selected: this voxel payload represents collapsed child instances.
        debugColor = float3(1.0f, 0.58f, 0.08f);
    }
    else if (assemblyTransformIndex != CLOD_ASSEMBLY_TRANSFORM_SENTINEL)
    {
        // Traversal crossed an instance root and is rendering the child part.
        debugColor = max(HashToColor(assemblyTransformIndex + 17u), 0.18f.xxx);
    }
    else if ((group.flags & CLOD_GROUP_FLAG_IS_ASSEMBLY_PROXY) != 0u)
    {
        debugColor = float3(0.82f, 0.18f, 1.0f);
    }
    else
    {
        // Ordinary/root-space CLod, kept deliberately muted.
        debugColor = float3(0.08f, 0.10f, 0.12f);
    }

    return true;
}

bool CLodAssemblyDirectPartId(uint visClusterIndex, out uint directPartId)
{
    directPartId = 0u;

    if (VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX == 0xFFFFFFFFu)
    {
        return false;
    }

    ByteAddressBuffer visibleClusterBuffer = ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTERS_BUFFER_DESCRIPTOR_INDEX];
    const uint4 packedCluster = CLodLoadVisibleClusterPacked(visibleClusterBuffer, visClusterIndex);
    const uint instanceIndex = CLodVisibleClusterInstanceID(packedCluster);
    const uint localGroupId = CLodVisibleClusterGroupID(packedCluster);

    const uint clodMeshMetadataIndex = ClodLoadMeshMetadataIndexForDraw(instanceIndex);
    StructuredBuffer<CLodMeshMetadata> metadataBuffer =
        ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::MeshMetadata)];
    const CLodMeshMetadata metadata = metadataBuffer[clodMeshMetadataIndex];

    StructuredBuffer<ClusterLODGroup> groups =
        ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::Groups)];
    const ClusterLODGroup group = groups[localGroupId];

    if ((group.flags & CLOD_GROUP_FLAG_IS_ASSEMBLY_VOXEL) != 0u)
    {
        directPartId = 0x40000000u ^ localGroupId;
        return true;
    }

    StructuredBuffer<uint2> visibleClusterTransformIndices =
        ResourceDescriptorHeap[VISBUF_VISIBLE_CLUSTER_TRANSFORM_INDICES_DESCRIPTOR_INDEX];
    const uint assemblyTransformIndex = visibleClusterTransformIndices[visClusterIndex].x;
    directPartId = assemblyTransformIndex == CLOD_ASSEMBLY_TRANSFORM_SENTINEL
        ? 1u
        : (0x80000000u + assemblyTransformIndex);
    return true;
}

// The evaluation's own material views (MaterialWriteDebugView, materialDebug.hlsli) for the terrain's own surface. The surface
// views come from the stored surface (MaterialsDebugViewFromSurface), as for every writer.
bool BrTerrainWriteDebugView(uint2 pixel, uint view, TerrainSurface surface)
{
    switch (view)
    {
    case MATERIALS_DEBUG_VIEW_GEOMETRIC_HEIGHT:
        BrWriteMaterialDebugValue(pixel, surface.geometricHeightDebug.xxx);
        return true;
    case MATERIALS_DEBUG_VIEW_SELECTED_MIP:
        if (surface.hostFeedback.selectedMaterialMipLevel != MATERIAL_DEBUG_INVALID_MIP_LEVEL)
        {
            BrWriteMaterialDebugMip(pixel, surface.hostFeedback.selectedMaterialMipLevel, surface.hostFeedback.selectedMaterialMipMaxLevel);
        }
        return true;
    case MATERIALS_DEBUG_VIEW_PARALLAX_PIXELS:
        BrWriteMaterialDebugValue(pixel, surface.parallaxApplied != 0u ? 1.0f.xxx : 0.0f.xxx);
        return true;
    default:
        return false;
    }
}

// A terrain pixel's debug view for outputType, from its geometry sample and surface. Terrain has no UV set, so the material UV
// views stay empty; it is never a voxel's material.
void BrTerrainWriteSurfaceDebugPixel(uint2 pixel, uint outputType, ClodGeometrySample geo, TerrainSurface terrain)
{
    const bool isReyesPatch = (geo.featureFlags & CLOD_GEOMETRY_FEATURE_REYES_PATCH) != 0u;
    const bool isVoxelPath = (geo.featureFlags & CLOD_GEOMETRY_FEATURE_VOXEL) != 0u;

    // The evaluation's own views (materialDebug.hlsli) from the terrain's surface; the geometry and terrain views are the host's.
    if (BrTerrainWriteDebugView(pixel, BrMaterialDebugView(), terrain))
    {
        return;
    }

    RWTexture2D<uint2> debugVisTex = ResourceDescriptorHeap[ResourceDescriptorIndex(Builtin::DebugVisualization)];
    uint2 payload = uint2(DEBUG_SENTINEL, DEBUG_SENTINEL);
    switch (outputType) {
        case OUTPUT_MESHLETS:
            payload = PackDebugUint(geo.meshletIndex);
            break;
        case OUTPUT_GEOMETRY_GROUP:
            payload = PackDebugUint(geo.geometryGroupIndex);
            break;
        case OUTPUT_CLOD_ASSEMBLY_VOXEL_INHERITANCE:
        {
            float3 assemblyPartDebugColor;
            if (CLodAssemblyPartDebugColor(geo.visibleClusterIndex, assemblyPartDebugColor))
            {
                payload = PackDebugFloat3(assemblyPartDebugColor);
            }
            break;
        }
        case OUTPUT_CLOD_ASSEMBLY_PARTS:
        {
            uint directPartId;
            if (CLodAssemblyDirectPartId(geo.visibleClusterIndex, directPartId))
            {
                payload = PackDebugUint(directPartId);
            }
            break;
        }
        case OUTPUT_MODEL_NORMALS:
            payload = PackDebugFloat3(geo.normalOS * 0.5 + 0.5);
            break;
        case OUTPUT_MOTION_VECTORS:
            payload = PackDebugFloat3(float3(geo.motionVector * 0.5 + 0.5, 0.5));
            break;
        case OUTPUT_MATERIAL_UV:
        case OUTPUT_MATERIAL_UV_DERIVATIVE:
        case OUTPUT_VOXEL_UV_DENSITY:
            payload = PackDebugFloat3(0.0f.xxx);
            break;
        case OUTPUT_REYES_SOURCE_BARYCENTRICS:
            payload = PackDebugFloat3(saturate(geo.bary.m_lambda));
            break;
        case OUTPUT_MATERIAL_EVAL_FEATURES:
        {
            // Red was the material's base colour texture flag, which terrain does not set.
            const float runtimeBaseColorTexture = 0.0f;
            // Green was the compiled base colour texture variant; evaluation variants are programs since stage 14f.
            const float compiledBaseColorTexture = 0.0f;
#if defined(PSO_CLOD_REYES_PATCH)
            const float reyesPatchVariant = 1.0f;
#else
            const float reyesPatchVariant = 0.0f;
#endif
            payload = PackDebugFloat3(float3(runtimeBaseColorTexture, compiledBaseColorTexture, reyesPatchVariant));
            break;
        }
        case OUTPUT_REYES_GEOMETRY_PATH:
            payload = PackDebugFloat3(isReyesPatch ? float3(0.10, 0.95, 0.20) : float3(0.95, 0.15, 0.15));
            break;
        case OUTPUT_VOXEL_GEOMETRY_PATH:
            payload = PackDebugFloat3(isVoxelPath ? float3(0.95, 0.15, 0.15) : float3(0.10, 0.95, 0.20));
            break;
        case OUTPUT_TERRAIN_RVT_HIT:
            payload = PackDebugFloat3(
                (terrain.rvtDebugFlags & 0x2u) != 0u ? float3(0.10f, 0.95f, 0.20f) :
                ((terrain.rvtDebugFlags & 0x1u) != 0u ? float3(0.95f, 0.15f, 0.10f) : 0.0f.xxx));
            break;
        case OUTPUT_TERRAIN_RVT_REQUESTED_MIP:
            if (terrain.rvtRequestedMip != MATERIAL_DEBUG_INVALID_MIP_LEVEL)
            {
                payload = PackDebugUint2(terrain.rvtRequestedMip, 15u);
            }
            break;
        case OUTPUT_TERRAIN_RVT_RESIDENT_MIP:
            if (terrain.rvtResidentMip != MATERIAL_DEBUG_INVALID_MIP_LEVEL)
            {
                payload = PackDebugUint2(terrain.rvtResidentMip, 15u);
            }
            break;
        case OUTPUT_TERRAIN_RVT_VIRTUAL_PAGE:
            if (terrain.rvtPageTableIndex != 0xffffffffu)
            {
                payload = PackDebugUint(terrain.rvtPageTableIndex);
            }
            break;
        case OUTPUT_TERRAIN_RVT_PHYSICAL_PAGE:
            if (terrain.rvtPhysicalPageIndex != 0xffffffffu)
            {
                payload = PackDebugUint(terrain.rvtPhysicalPageIndex);
            }
            break;
        case OUTPUT_TERRAIN_RVT_PAGE_UV:
            if (terrain.rvtPageTableIndex != 0xffffffffu)
            {
                payload = PackDebugFloat3(float3(terrain.rvtPageUv, 0.0f));
            }
            break;
        case OUTPUT_TERRAIN_RVT_ATLAS_POOL:
            if (terrain.rvtAtlasPoolIndex != 0xffffffffu)
            {
                payload = PackDebugUint(terrain.rvtAtlasPoolIndex);
            }
            break;
        case OUTPUT_TERRAIN_RVT_ATLAS_UV:
            if (terrain.rvtPageTableIndex != 0xffffffffu)
            {
                payload = PackDebugFloat3(terrain.rvtAtlasUv);
            }
            break;
        case OUTPUT_TERRAIN_RVT_SAMPLED_ALBEDO:
            if ((terrain.rvtDebugFlags & 0x2u) != 0u)
            {
                payload = PackDebugFloat3(terrain.rvtSampleAlbedo);
            }
            break;
        case OUTPUT_TERRAIN_RVT_FALLBACK_REASON:
            payload = PackDebugUint(terrain.rvtFallbackReason);
            break;
        case OUTPUT_TERRAIN_RVT_OWNER_PAGE:
            if (terrain.rvtOwnerPageTableIndex != 0xffffffffu)
            {
                payload = PackDebugUint(terrain.rvtOwnerPageTableIndex);
            }
            break;
        case OUTPUT_TERRAIN_RVT_PAGE_DELTA:
            if (terrain.rvtPageTableIndex != 0xffffffffu)
            {
                payload = PackDebugUint(terrain.rvtPageTableIndex ^ terrain.rvtOwnerPageTableIndex);
            }
            break;
        case OUTPUT_TERRAIN_RVT_PHYSICAL_TILE_UV:
            if (terrain.rvtPageTableIndex != 0xffffffffu)
            {
                payload = PackDebugFloat3(float3(terrain.rvtPhysicalTileUv, 0.0f));
            }
            break;
        case OUTPUT_TERRAIN_RVT_SAMPLED_NORMAL:
            if ((terrain.rvtDebugFlags & 0x2u) != 0u)
            {
                payload = PackDebugFloat3(terrain.rvtSampleNormal * 0.5f + 0.5f);
            }
            break;
        case OUTPUT_TERRAIN_RVT_SAMPLED_MATERIAL:
            if ((terrain.rvtDebugFlags & 0x2u) != 0u)
            {
                payload = PackDebugFloat3(terrain.rvtSampleMaterial);
            }
            break;
        case OUTPUT_TERRAIN_RVT_SAMPLED_ALBEDO_POINT:
            if ((terrain.rvtDebugFlags & 0x2u) != 0u)
            {
                payload = PackDebugFloat3(terrain.rvtSampleAlbedoPoint);
            }
            break;
        case OUTPUT_TERRAIN_RVT_HEIGHT_SCALE:
            if ((terrain.rvtDebugFlags & 0x2u) != 0u)
            {
                payload = PackDebugFloat3(terrain.rvtHeightScale.xxx);
            }
            break;
    }
    if (payload.x != DEBUG_SENTINEL) {
        WriteDebugPixel(debugVisTex, pixel, payload);
    }
}

#endif // CANONICAL_SURFACE_DEBUG_HLSLI
