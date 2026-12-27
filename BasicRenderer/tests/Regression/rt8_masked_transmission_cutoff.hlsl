// What a ray hit lets through on a row of the material coverage table, for rt8_masked_transmission_cutoff.cpp: production
// ClodHostRayThrough (include/materials/clodHostRayMaterial.hlsli), with the row handed to it instead of loaded from the table.
#define ResourceDescriptorIndex(name) 0u
#define OptionalResourceDescriptorIndex(name) 0u
#include "include/cbuffers.hlsli"
#include "include/structs.hlsli"
#include "include/materials/clodHostCoverage.hlsli"

struct RayThroughCase
{
    uint rasterFlags;
    float factor;
    float cutoff;
    uint ommIdentity;
};

struct RayThroughResult
{
    uint transparent; // ClodHostRayThrough's return: the ray goes on as if nothing was there
    uint translucent;
    float opacity;
    uint ommIdentity; // ClodHostOmmIdentity: the micromaps that may answer for the row
};

StructuredBuffer<RayThroughCase> cases : register(t0);
RWStructuredBuffer<RayThroughResult> results : register(u0);

// The row: a constant coverage (reads 0, so no texture is read), and a surface that transmits when the flags say so.
MaterialCoverageInfo RtTestLoadCoverage(uint rasterMaterial)
{
    const RayThroughCase k = cases[rasterMaterial];
    MaterialCoverageInfo row = (MaterialCoverageInfo)0;
    row.rasterFlags = k.rasterFlags;
    row.reads = 0u;
    row.factor = k.factor;
    row.cutoff = k.cutoff;
    row.ommIdentity = k.ommIdentity;
    row.uvTransformLinearDelta = float4(0.0f, 0.0f, 0.0f, 0.0f);
    row.rayTransmission = float4(0.9f, 0.9f, 0.9f, 0.0f);
    return row;
}
#define ClodHostLoadCoverage RtTestLoadCoverage
#include "include/materials/clodHostRayMaterial.hlsli"

[numthreads(1, 1, 1)]
void CSMain(uint3 id : SV_DispatchThreadID)
{
    CLodRasterSample hit = (CLodRasterSample)0;
    hit.rasterMaterial = id.x;
    bool translucent;
    CLodRtTranslucency translucency;
    const bool transparent = ClodHostRayThrough(hit, 0.0f, 1.0f, false, translucent, translucency);
    RayThroughResult result = (RayThroughResult)0;
    result.transparent = transparent ? 1u : 0u;
    result.translucent = translucent ? 1u : 0u;
    result.opacity = translucency.opacity;
    result.ommIdentity = ClodHostOmmIdentity(id.x);
    results[id.x] = result;
}
