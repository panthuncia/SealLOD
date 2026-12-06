#ifndef CLOD_RAY_TRACING_COVERAGE_HLSLI
#define CLOD_RAY_TRACING_COVERAGE_HLSLI

#include "include/clodStructs.hlsli"
#include "CLodShaders/include/vertexFlags.hlsli"
#include "host/clod_material_raster.hlsli"
#include "host/clod_scene.hlsli"
#include "CLodShaders/include/clodDrawMesh.hlsli"

// Draws the ray tracing view can represent with rigid CLAS at their page positions. Everything else keeps
// rasterizing. Must depend only on the draw, so the two views agree: the RT view keeps exactly what raster drops when
// raytraced primary visibility is on.
// Part-library assemblies stay out; merge hierarchy roots (CLOD_MESH_FLAG_PART_PORTAL_ROOT) trace, each portal occurrence
// its own instance.
bool CLodMeshAssemblyTraceable(CLodMeshMetadata clodMeshMetadata)
{
    return clodMeshMetadata.assemblyInstanceCount == 0u || (clodMeshMetadata.meshFlags & CLOD_MESH_FLAG_PART_PORTAL_ROOT) != 0u;
}

bool CLodDrawIsRayTracingCovered(ClodMeshTemplate meshTemplate, CLodMeshMetadata clodMeshMetadata)
{
    if ((clodMeshMetadata.vertexFlags & VERTEX_SKINNED) != 0u || !CLodMeshAssemblyTraceable(clodMeshMetadata))
    {
        return false;
    }
    return !ClodHostHasMeaningfulDisplacement(CLodTemplateMeshRasterMaterial(meshTemplate));
}

// Path tracing has no raster to agree with: displaced materials trace their base mesh rather than disappear.
bool CLodDrawIsPathTraced(CLodMeshMetadata clodMeshMetadata)
{
    return (clodMeshMetadata.vertexFlags & VERTEX_SKINNED) == 0u && CLodMeshAssemblyTraceable(clodMeshMetadata);
}

#endif // CLOD_RAY_TRACING_COVERAGE_HLSLI
