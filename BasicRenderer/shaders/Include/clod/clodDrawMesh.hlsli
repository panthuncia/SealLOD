#ifndef CLOD_DRAW_MESH_HLSLI
#define CLOD_DRAW_MESH_HLSLI

// A draw's mesh as CLod reads it: its geometry (vertex layout flags, vertex size and count) from the mesh's CLod metadata,
// and the material of its own mesh record through the host material interface. CLod reads no host mesh record itself.

#include "host/clod_scene.hlsli"
#include "host/clod_material.hlsli"
#include "include/clodStructs.hlsli"
#include "include/clod/clodMaterialSlot.hlsli"

CLodMeshMetadata CLodLoadMeshMetadata(uint metadataIndex)
{
    StructuredBuffer<CLodMeshMetadata> metadata = ResourceDescriptorHeap[ResourceDescriptorIndex(CLod::MeshMetadata)];
    return metadata[metadataIndex];
}

// The metadata of the mesh a draw record draws (its CLod::Offsets row).
CLodMeshMetadata CLodLoadDrawMeshMetadata(ClodDrawRecord record)
{
    return CLodLoadMeshMetadata(LoadCLodOffsetsForDrawRecord(record).clodMeshMetadataIndex);
}

CLodMeshMetadata CLodLoadDrawMeshMetadataForDraw(uint drawRecordIndex)
{
    return CLodLoadDrawMeshMetadata(ClodHostLoadDrawRecord(drawRecordIndex));
}

// The raster material of a template's first slot (a hierarchy root's first palette row), whatever its palette: what ray
// tracing coverage and Reyes take a draw's material to be.
uint CLodTemplateMeshRasterMaterial(ClodMeshTemplate meshTemplate)
{
    return ClodHostRasterMaterial(meshTemplate.materialSlotBase);
}

#endif // CLOD_DRAW_MESH_HLSLI
