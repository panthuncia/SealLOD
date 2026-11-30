// The local air field's sampling (stage 4 M2; docs/hair.md, "Local airflow (M2)"), for the air passes (hairAir.hlsl) and the
// simulate pass's gather (hairSimulate.hlsl). The field holds the disturbance of the free air (the air is the free air plus it),
// on a staggered grid in the collective grid's cells (HairAirShared.h):
// component `axis` of cell (x, y, z) sits on the cell's lower face along that axis, at origin + voxel * ((x, y, z) + 0.5 - 0.5 e_axis).

#include "Hair/HairAirShared.h"

// Where a point is among the faces holding component `axis`: the lower corner face's cell and the trilinear fractions. False
// when a corner is outside the grid (the point is then in the far field, and takes the free air).
bool HairAirFacePlace(float3 position, float3 origin, float voxel, uint axis, uint resolution, out int3 base, out float3 fraction)
{
    float3 g = (position - origin) / voxel - 0.5f;
    g += float3(axis == 0u ? 0.5f : 0.0f, axis == 1u ? 0.5f : 0.0f, axis == 2u ? 0.5f : 0.0f);
    const float3 lower = floor(g);
    base = (int3)lower;
    fraction = g - lower;
    return all(base >= 0) && all(base < (int)resolution - 1);
}

uint HairAirCellIndex(int3 cell, uint resolution)
{
    return ((uint)cell.z * resolution + (uint)cell.y) * resolution + (uint)cell.x;
}

int3 HairAirCellOf(uint cell, uint resolution)
{
    return int3((int)(cell % resolution), (int)((cell / resolution) % resolution), (int)(cell / (resolution * resolution)));
}

// The air's velocity at a point: the free air there, `free`, plus the field's disturbance of it, from Hair.SimGrid's fluid
// channels (cells from `cellBase`, written at `origin`; none outside the cells).
float3 HairAirFieldVelocity(StructuredBuffer<uint> grid, uint cellBase, float3 origin, float voxel, uint resolution, float3 position, float3 free)
{
    float3 velocity = free;
    [unroll]
    for (uint axis = 0u; axis < 3u; ++axis)
    {
        int3 base;
        float3 fraction;
        if (!HairAirFacePlace(position, origin, voxel, axis, resolution, base, fraction))
        {
            continue;
        }
        float sum = 0.0f;
        for (uint corner = 0u; corner < 8u; ++corner)
        {
            const int3 at = base + int3(corner & 1u, (corner >> 1u) & 1u, (corner >> 2u) & 1u);
            sum += HairVolumeCornerWeight(fraction.x, fraction.y, fraction.z, corner) *
                asfloat(grid[(cellBase + HairAirCellIndex(at, resolution)) * HAIR_GRID_CHANNELS + HAIR_GRID_FLUID + axis]);
        }
        velocity[axis] = free[axis] + sum;
    }
    return velocity;
}
