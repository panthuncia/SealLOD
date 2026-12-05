#ifndef CLOD_MATERIAL_SLOT_HLSLI
#define CLOD_MATERIAL_SLOT_HLSLI

// CLod's half of the material boundary. CLod resolves which material a cluster draws with as an opaque material slot, and
// what its geometry is as a feature mask, and hands both to the host's host/clod_material.hlsli. It never reads what a slot
// names: material ids, compile flags, evaluation bins and raster buckets are host tables indexed by the slot.
//
// A slot names one of two kinds of host material record:
// - a hierarchy root's palette row (Builtin::CLod::MaterialPalettes), for a template with a palette: the slot is the row;
// - the drawing mesh's own record (its PerMeshBuffer row), for a template without one: CLOD_MATERIAL_SLOT_MESH_RECORD | row.
// Which record applies is CLod's (palettes are its merge-hierarchy mechanism, clodMaterialPalette.hlsli); what the record
// holds is the host's.

static const uint CLOD_MATERIAL_SLOT_MESH_RECORD = 0x80000000u;
static const uint CLOD_MATERIAL_SLOT_INVALID = 0xFFFFFFFFu; // No material: a voxel cluster asking only for its bin.

uint CLodPaletteMaterialSlot(uint paletteRow)
{
    return paletteRow;
}

uint CLodMeshMaterialSlot(uint perMeshBufferIndex)
{
    return CLOD_MATERIAL_SLOT_MESH_RECORD | perMeshBufferIndex;
}

// The geometry feature mask (ClodGeometrySample::featureFlags, and the featureMask host/clod_material.hlsli takes). A caller
// passes the bits it knows; binning passes know only VOXEL and REYES_PATCH, which are per pixel. Per-mesh geometry (skinning,
// vertex colours) is part of the host's per-slot record, since a host interns that record per drawing mesh.
static const uint CLOD_GEOMETRY_FEATURE_SKINNED = 1u << 0u;       // Skinning was applied to the triangle (PSO_CLOD_SKINNING).
static const uint CLOD_GEOMETRY_FEATURE_VERTEX_COLOR = 1u << 1u;  // vertexColor was decoded rather than defaulted to white.
static const uint CLOD_GEOMETRY_FEATURE_TANGENT_FRAME = 1u << 2u; // tangentWS was decoded from the page.
static const uint CLOD_GEOMETRY_FEATURE_VOXEL = 1u << 3u;
static const uint CLOD_GEOMETRY_FEATURE_REYES_PATCH = 1u << 4u;
static const uint CLOD_GEOMETRY_FEATURE_TERRAIN = 1u << 5u;       // The terrain variant (PSO_TERRAIN) fetched it.

// A raster material is the opaque per-cluster handle the host gives a slot for raster-time questions
// (ClodHostRasterMaterial in host/clod_material.hlsli). CLod carries it from cluster setup to its pixels, its Reyes queues and
// its ray hits without reading it. The raster flags (ClodHostRasterFlags) are what CLod itself decides by: which faces it
// keeps, whether it alpha tests, which hit group a ray tracing instance takes.
static const uint CLOD_RASTER_FLAG_ALPHA_TEST = 1u << 0u;   // Coverage comes from ClodHostAlphaTest*.
static const uint CLOD_RASTER_FLAG_DOUBLE_SIDED = 1u << 1u; // Back faces draw.
static const uint CLOD_RASTER_FLAG_TERRAIN = 1u << 2u;      // Terrain surface: ray tracing instances take the terrain hit group.

#endif // CLOD_MATERIAL_SLOT_HLSLI
