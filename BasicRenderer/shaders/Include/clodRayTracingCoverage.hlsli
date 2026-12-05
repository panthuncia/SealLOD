#ifndef CLOD_RAY_TRACING_COVERAGE_HLSLI
#define CLOD_RAY_TRACING_COVERAGE_HLSLI

#include "include/reyesPatchCommon.hlsli"
#include "host/clod_material_raster.hlsli"
#include "host/clod_scene.hlsli"

// Draws the ray tracing view can represent with rigid CLAS at their page positions. Everything else keeps
// rasterizing. Must depend only on the draw, so the two views agree: the RT view keeps exactly what raster drops when
// raytraced primary visibility is on.
// Part-library assemblies stay out; merge hierarchy roots (CLOD_MESH_FLAG_PART_PORTAL_ROOT) trace, each portal occurrence
// its own instance.
bool CLodMeshAssemblyTraceable(CLodMeshMetadata clodMeshMetadata)
{
    return clodMeshMetadata.assemblyInstanceCount == 0u || (clodMeshMetadata.meshFlags & CLOD_MESH_FLAG_PART_PORTAL_ROOT) != 0u;
}

bool CLodDrawIsRayTracingCovered(ClodMeshRecord perMesh, CLodMeshMetadata clodMeshMetadata)
{
    if ((perMesh.vertexFlags & VERTEX_SKINNED) != 0u || !CLodMeshAssemblyTraceable(clodMeshMetadata))
    {
        return false;
    }
    return !ClodHostHasMeaningfulDisplacement(ClodHostRasterMaterialFromMesh(perMesh));
}

// Path tracing has no raster to agree with: displaced materials trace their base mesh rather than disappear.
bool CLodDrawIsPathTraced(ClodMeshRecord perMesh, CLodMeshMetadata clodMeshMetadata)
{
    return (perMesh.vertexFlags & VERTEX_SKINNED) == 0u && CLodMeshAssemblyTraceable(clodMeshMetadata);
}

#endif // CLOD_RAY_TRACING_COVERAGE_HLSLI
