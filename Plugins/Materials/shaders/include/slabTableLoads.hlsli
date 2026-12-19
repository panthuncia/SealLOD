#ifndef SLAB_TABLE_LOADS_HLSLI
#define SLAB_TABLE_LOADS_HLSLI

// The closure lookup tables as the lighting passes read them: the textures a host registers from materials::LookupTables()
// (Materials/Materials.h) under the module's names, and the SLAB_TABLE_* hooks slabSurface.hlsli evaluates closures through.
// Only passes that declare the Materials::Slab tables may include it (before slabSurface.hlsli).

// materials::LookupTables()' layout: mu across; roughness (GGX), sigma (FON) or fuzz roughness (fuzz) down; the moments one row
// across roughness.
#define SLAB_TABLE_ROUGHNESS 64
#define SLAB_TABLE_SIGMA 16
#define SLAB_TABLE_MU 128
#define SLAB_TABLE_FUZZ_SIZE 32

float2 SlabLightingLoadGgx(uint i)
{
    Texture2D<float2> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::GgxAlbedo)];
    return table.Load(int3(i % SLAB_TABLE_MU, i / SLAB_TABLE_MU, 0));
}

// GgxAlbedo's z: the F82 term (OP10.2; the texture is R32G32B32A32, a, b, c, 0).
float SlabLightingLoadGgxF82(uint i)
{
    Texture2D<float4> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::GgxAlbedo)];
    return table.Load(int3(i % SLAB_TABLE_MU, i / SLAB_TABLE_MU, 0)).z;
}

float SlabLightingLoadFon(uint i)
{
    Texture2D<float> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::FonAlbedo)];
    return table.Load(int3(i % SLAB_TABLE_MU, i / SLAB_TABLE_MU, 0));
}

float2 SlabLightingLoadAverage(uint i)
{
    Texture2D<float2> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::SpecularMoments)];
    return table.Load(int3(i, 0, 0));
}

float4 SlabLightingLoadFuzz(uint i)
{
    Texture2D<float4> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::FuzzTable)];
    return table.Load(int3(i % SLAB_TABLE_FUZZ_SIZE, i / SLAB_TABLE_FUZZ_SIZE, 0));
}

// OP10.9: the rough dielectric's (E_R, E_T): mu across (SLAB_DIELECTRIC_MU), [side][ior][roughness] rows down (slabDielectric.hlsli).
float2 SlabLightingLoadDielectric(uint i)
{
#if defined(SLAB_TABLE_DIELECTRIC_DESCRIPTOR)
    // A pass at its limit of named resources passes the table's descriptor itself (the path tracer: PathTracePass.h).
    Texture2D<float2> table = ResourceDescriptorHeap[SLAB_TABLE_DIELECTRIC_DESCRIPTOR];
#else
    Texture2D<float2> table = ResourceDescriptorHeap[ResourceDescriptorIndex(Materials::Slab::DielectricAlbedo)];
#endif
    return table.Load(int3(i % 32u, i / 32u, 0));
}

#define SLAB_TABLE_GGX(i) SlabLightingLoadGgx(i)
#define SLAB_TABLE_GGX_F82(i) SlabLightingLoadGgxF82(i)
#define SLAB_TABLE_FON(i) SlabLightingLoadFon(i)
#define SLAB_TABLE_AVERAGE(i) SlabLightingLoadAverage(i)
#define SLAB_TABLE_FUZZ(i) SlabLightingLoadFuzz(i)
#define SLAB_TABLE_DIELECTRIC(i) SlabLightingLoadDielectric(i)

#endif // SLAB_TABLE_LOADS_HLSLI
