#ifndef HAIR_MESH_FIELD_HLSLI
#define HAIR_MESH_FIELD_HLSLI

// Queries of a mesh collider's signed distance field (step S8a; HairMeshColliderGPU, HairMeshFieldShared.h): the trilinear
// distance and its gradient at a point of the collider entity's mesh space, the frame before's field lerped in by the
// substep's frame share, and the motion of the proxy's surface under a point in mesh space (skinning only: the entity's
// own motion is the simulate pass's pose path). The simulate pass (its colliders) and the evaluate pass (the strand
// clearance metric) include it, and the field pass for HairMeshFieldShared.h alone (an in-memory compile reaches a shared
// header only through a file in HairShaders/). The including file defines HAIR_MESH_FIELDS (StructuredBuffer<uint2>), and for
// HairMeshSurfaceStep HAIR_MESH_SKINNED (StructuredBuffer<float4>) and HAIR_MESH_TRIANGLES (StructuredBuffer<HairMeshTriangleGPU>).

#include "Hair/HairMeshFieldShared.h"

#ifdef HAIR_MESH_FIELDS // (the field pass includes this file for the shared header alone)

// The field at mesh-space point `p` (mesh units), lerped from the frame before's by `frameShare`; `gradient` its trilinear
// gradient (unnormalized; outward), `nearestCell` the cell whose centre is nearest (HAIR_INVALID_INDEX outside). Outside the
// box: HAIR_MESH_FAR, gradient up.
float HairMeshFieldDistance(HairMeshColliderGPU field, float3 p, float frameShare, out float3 gradient, out uint nearestCell)
{
    gradient = float3(0.0f, 1.0f, 0.0f);
    nearestCell = HAIR_INVALID_INDEX;
    const uint3 resolution = uint3(field.resolutionX, field.resolutionY, field.resolutionZ);
    const float3 cellSpace = (p - field.origin) / field.voxel - 0.5f;
    const float3 last = float3(resolution) - 1.0f;
    if ((field.flags & HAIR_MESH_COLLIDER_FLAG_READY) == 0u || any(cellSpace < -0.5f) || any(cellSpace > last + 0.5f))
    {
        return HAIR_MESH_FAR;
    }
    StructuredBuffer<uint2> cells = ResourceDescriptorHeap[HAIR_MESH_FIELDS];
    const float3 clamped = clamp(cellSpace, 0.0f, last);
    const int3 base = min(int3(floor(clamped)), int3(resolution) - 2);
    const float3 f = clamped - float3(base);
    const bool blend = field.previousFieldBase != field.fieldBase && frameShare < 1.0f;
    float value = 0.0f;
    float3 slope = float3(0.0f, 0.0f, 0.0f);
    [unroll]
    for (uint corner = 0u; corner < 8u; ++corner)
    {
        const uint cell = HairMeshCell(base.x + (int)(corner & 1u), base.y + (int)((corner >> 1u) & 1u), base.z + (int)((corner >> 2u) & 1u),
            resolution.x, resolution.y, resolution.z);
        float d = asfloat(cells[field.fieldBase + cell].x);
        if (blend)
        {
            d = lerp(asfloat(cells[field.previousFieldBase + cell].x), d, frameShare);
        }
        value += HairMeshCornerWeight(f.x, f.y, f.z, corner) * d;
        const float3 s = float3((corner & 1u) != 0u ? 1.0f : -1.0f, (corner & 2u) != 0u ? 1.0f : -1.0f, (corner & 4u) != 0u ? 1.0f : -1.0f);
        const float3 w = float3((corner & 1u) != 0u ? f.x : 1.0f - f.x, (corner & 2u) != 0u ? f.y : 1.0f - f.y, (corner & 4u) != 0u ? f.z : 1.0f - f.z);
        slope += float3(s.x * w.y * w.z, w.x * s.y * w.z, w.x * w.y * s.z) * d;
    }
    const int3 nearest = int3(round(clamped));
    nearestCell = HairMeshCell(nearest.x, nearest.y, nearest.z, resolution.x, resolution.y, resolution.z);
    gradient = slope / field.voxel;
    return value;
}

#ifdef HAIR_MESH_SKINNED
// How far the proxy's surface under mesh-space point `p` moved in mesh space over one substep (`substepDivisor` of them make
// the frame; step S10a: a float, for a guarded part): the
// material point on the nearest cell's triangle (its closest point now, by barycentrics) from where the frame before's
// skinning had it. Zero when the field was not built again this frame (the entity's skin did not move).
float3 HairMeshSurfaceStep(HairMeshColliderGPU field, float3 p, uint nearestCell, float substepDivisor)
{
    if (field.previousSkinnedBase == field.skinnedBase || nearestCell == HAIR_INVALID_INDEX)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    StructuredBuffer<uint2> cells = ResourceDescriptorHeap[HAIR_MESH_FIELDS];
    StructuredBuffer<float4> skinned = ResourceDescriptorHeap[HAIR_MESH_SKINNED];
    StructuredBuffer<HairMeshTriangleGPU> triangles = ResourceDescriptorHeap[HAIR_MESH_TRIANGLES];
    const uint triangleIndex = cells[field.fieldBase + nearestCell].y;
    if (triangleIndex >= field.triangleCount)
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    const HairMeshTriangleGPU t = triangles[field.triangleBase + triangleIndex];
    const float3 a = skinned[field.skinnedBase + t.a].xyz;
    const float3 b = skinned[field.skinnedBase + t.b].xyz;
    const float3 c = skinned[field.skinnedBase + t.c].xyz;
    uint feature;
    const float3 q = HairMeshClosestPoint(p, a, b, c, feature);
    // Barycentrics of q (Ericson 3.4).
    const float3 v0 = b - a;
    const float3 v1 = c - a;
    const float3 v2 = q - a;
    const float d00 = dot(v0, v0);
    const float d01 = dot(v0, v1);
    const float d11 = dot(v1, v1);
    const float d20 = dot(v2, v0);
    const float d21 = dot(v2, v1);
    const float denominator = d00 * d11 - d01 * d01;
    if (!(abs(denominator) > 1.0e-20f))
    {
        return float3(0.0f, 0.0f, 0.0f);
    }
    const float v = (d11 * d20 - d01 * d21) / denominator;
    const float w = (d00 * d21 - d01 * d20) / denominator;
    const float3 before = skinned[field.previousSkinnedBase + t.a].xyz * (1.0f - v - w) +
        skinned[field.previousSkinnedBase + t.b].xyz * v + skinned[field.previousSkinnedBase + t.c].xyz * w;
    return (q - before) / substepDivisor;
}
#endif // HAIR_MESH_SKINNED

#endif // HAIR_MESH_FIELDS

#endif // HAIR_MESH_FIELD_HLSLI
