// What a ray at an angle keeps through a row of the material coverage table, for film_shadow_ray.cpp: production ClodHostRayThrough
// (include/materials/clodHostRayMaterial.hlsli), with the row handed to it instead of loaded from the table.
#define ResourceDescriptorIndex(name) 0u
#define OptionalResourceDescriptorIndex(name) 0u
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/materials/clodHostCoverage.hlsli"

struct RayCase
{
    float4 rayTransmission;
    float4 rayAbsorption;
    uint rasterFlags;
    float factor;
    float facing; // the ray's cosine to the surface
    float unused;
};

struct RayResult
{
    float3 through; // what a shadow ray keeps (clodRayTracingHits.hlsli CLodRtTranslucencyThrough)
    uint thick;
};

StructuredBuffer<RayCase> cases : register(t0);
RWStructuredBuffer<RayResult> results : register(u0);

MaterialCoverageInfo FilmTestLoadCoverage(uint rasterMaterial)
{
    const RayCase k = cases[rasterMaterial];
    MaterialCoverageInfo row = (MaterialCoverageInfo)0;
    row.rasterFlags = k.rasterFlags;
    row.factor = k.factor;
    row.cutoff = 0.5f;
    row.rayTransmission = k.rayTransmission;
    row.rayAbsorption = k.rayAbsorption;
    return row;
}
#define ClodHostLoadCoverage FilmTestLoadCoverage
#include "include/materials/clodHostRayMaterial.hlsli"

[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    CLodRasterSample hit = (CLodRasterSample)0;
    hit.rasterMaterial = id.x;
    bool translucent;
    CLodRtTranslucency translucency;
    const bool transparent = ClodHostRayThrough(hit, 0.0f, cases[id.x].facing, false, translucent, translucency);
    RayResult result = (RayResult)0;
    result.through = transparent ? 1.0f.xxx : 0.0f.xxx;
    if (translucent)
    {
        result.through = (1.0f - translucency.opacity).xxx + translucency.opacity * translucency.transmission;
    }
    result.thick = translucent && translucency.thick ? 1u : 0u;
    results[id.x] = result;
}
