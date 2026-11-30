#ifndef BR_HAIR_GRID_SHARED_H
#define BR_HAIR_GRID_SHARED_H

// The arithmetic of the collective grid (step S5; docs/hair.md, "Collective grid (S5)"), written once for C++ and HLSL
// like HairVolumeShared.h: what a guide point adds to the cells around it, and the velocity change the cells give it.
// The grid pass (hairGrid.hlsl) splats with it, the simulate pass (hairSimulate.hlsl, through hairGrid.hlsli) gathers
// with it, and HairCoreTests builds a grid on the CPU with the same functions. The loops over cells are each side's own.
//
// A grid is a cube of resolution^3 cells, world-aligned, its origin on whole voxels, each cell HAIR_GRID_CHANNELS
// signed 32-bit integers (cell-major: cell * HAIR_GRID_CHANNELS + channel), filled with atomic adds. Its amounts are
// fixed point: a mass unit is the groom's (HairInstanceGPU::gridMassScale), a momentum unit a mass unit times
// HAIR_GRID_VELOCITY_UNIT, a fibre volume unit a mass unit over the fibre's density.

#include "Hair/HairVolumeShared.h" // HAIR_SHARED_INLINE, HairVolumeCornerWeight (the render volume's trilinear weight)

#ifdef __cplusplus
#include <cmath>
#include <cstdint>

#define HAIR_GRID_FLOOR(x) std::floor(x)
#define HAIR_GRID_POW(x, y) std::pow(x, y)

namespace br::hair {
#else
#define HAIR_GRID_FLOOR(x) floor(x)
#define HAIR_GRID_POW(x, y) pow(x, y)
#endif

// A cell's channels now (step S5): its mass, its momentum (three; the velocity less one reference velocity for the
// instance, HairGridPointVelocity) and its fibre volume.
// Stage 4 (medium-aware simulation) appends channels after these, so nothing here moves: the orientation tensor Q
// (six: xx, yy, zz, xy, xz, yz: sum V t t^T in fibre volume units, splatted like the mass by the instances with a local air
// field and the porous coupling, stage 4 M3; HairAirFibreTensor) at HAIR_GRID_ORIENTATION, then
// the fluid velocity (three, M2's local air field: float bits, written by the air passes, hairAir.hlsl, never splatted or
// cleared; on a staggered grid, the velocity's x, y and z components on the cell's lower x, y and z faces).
#define HAIR_GRID_MASS 0u
#define HAIR_GRID_MOMENTUM 1u
#define HAIR_GRID_FIBRE_VOLUME 4u
#define HAIR_GRID_ORIENTATION 5u
#define HAIR_GRID_FLUID 11u
#define HAIR_GRID_CHANNELS 14u
// The channels the grid pass clears each frame: the splatted ones and Q. The fluid's persist with the field.
#define HAIR_GRID_CLEARED_CHANNELS HAIR_GRID_FLUID

// A guide point of the groom's mean mass is this many mass units (HairInstanceGPU::gridMassScale is this over the mean
// fibre length a guide point stands for).
#define HAIR_GRID_POINT_UNITS 1024.0f
#define HAIR_GRID_VELOCITY_UNIT 0.01f // m/s: a momentum unit is a mass unit at this speed
// A point's velocity (less the reference) is clamped to this before it is splatted (m/s), so that 200 points of
// the mean mass in one cell cannot overflow its momentum.
#define HAIR_GRID_VELOCITY_LIMIT 20.0f
// A cell holding at least this much mass (units) counts as occupied (HAIR_SIM_METRIC_GRID_CELLS): a quarter of a point.
#define HAIR_GRID_OCCUPIED_UNITS 256u
// The grid pass's cell dispatches: a thread group of 64 threads takes this many cells (HairSimGroup rows).
#define HAIR_GRID_GROUP_CELLS 512u

// Fixed point: the nearest whole unit.
HAIR_SHARED_INLINE int HairGridQuantize(float value)
{
    return (int)HAIR_GRID_FLOOR(value + 0.5f);
}

// A point's place in cell units: the cells' centres are whole numbers, so the point's lower corner cell is the floor of
// this and its trilinear fractions are what is left.
HAIR_SHARED_INLINE float HairGridCellSpace(float position, float origin, float voxel)
{
    return (position - origin) / voxel - 0.5f;
}

// The cell of corner `corner` (bit 0 x, bit 1 y, bit 2 z: set is the upper one) of the point whose lower corner cell is
// (x, y, z), as a cell index within its grid; HAIR_INVALID_INDEX outside the grid (its share is then dropped, on the
// splat and the gather alike).
HAIR_SHARED_INLINE uint HairGridCornerCell(int x, int y, int z, uint corner, uint resolution)
{
    const int cx = x + (int)(corner & 1u);
    const int cy = y + (int)((corner >> 1u) & 1u);
    const int cz = z + (int)((corner >> 2u) & 1u);
    const int last = (int)resolution - 1;
    if (cx < 0 || cy < 0 || cz < 0 || cx > last || cy > last || cz > last) return HAIR_INVALID_INDEX;
    return ((uint)cz * resolution + (uint)cy) * resolution + (uint)cx;
}

// The trilinear weight's derivative along `axis` (0 x, 1 y, 2 z) in cell units, at fractions (fx, fy, fz).
HAIR_SHARED_INLINE float HairGridCornerGradient(float fx, float fy, float fz, uint corner, uint axis)
{
    const float wx = (corner & 1u) != 0u ? fx : 1.0f - fx;
    const float wy = (corner & 2u) != 0u ? fy : 1.0f - fy;
    const float wz = (corner & 4u) != 0u ? fz : 1.0f - fz;
    const float sx = (corner & 1u) != 0u ? 1.0f : -1.0f;
    const float sy = (corner & 2u) != 0u ? 1.0f : -1.0f;
    const float sz = (corner & 4u) != 0u ? 1.0f : -1.0f;
    return axis == 0u ? sx * wy * wz : (axis == 1u ? wx * sy * wz : wx * wy * sz);
}

// What a point of `massUnits` adds to a corner of weight `weight`: its mass, and one component of its momentum at
// velocity `velocity` (m/s, less the instance's reference, already clamped).
HAIR_SHARED_INLINE int HairGridMassAmount(float weight, float massUnits)
{
    return HairGridQuantize(weight * massUnits);
}
HAIR_SHARED_INLINE int HairGridMomentumAmount(float weight, float massUnits, float velocity)
{
    return HairGridQuantize(weight * massUnits * (velocity / HAIR_GRID_VELOCITY_UNIT));
}

// The PIC exchange with one corner, one component (m/s, before the frame's share): toward the velocity of the mass in
// the cell that is not the point's own guide, in proportion to how much of the cell's mass that is, w (Po - Mo u) / M.
// A guide alone in its cells (Mo = Po = 0) gets nothing; a group moving as one (Po = Mo u) gets nothing.
HAIR_SHARED_INLINE float HairGridPicTerm(float weight, int othersMomentum, int othersMass, int totalMass, float velocity)
{
    return totalMass > 0 ? weight * ((float)othersMomentum * HAIR_GRID_VELOCITY_UNIT - (float)othersMass * velocity) / (float)totalMass : 0.0f;
}

// A cell's overpressure: how far its mass is over the threshold, as a share of it; 0 below it (compression only) and
// without a threshold.
HAIR_SHARED_INLINE float HairGridOverpressure(int totalMass, float threshold)
{
    return threshold > 0.0f && (float)totalMass > threshold ? (float)totalMass / threshold - 1.0f : 0.0f;
}

// The pressure's push from one corner, one component, per unit of the frame's pressure step (m/s): down the
// overpressure's gradient in cell units, and only the share of the cell that is other guides' (a guide alone in its
// cells is not pushed by its own density).
HAIR_SHARED_INLINE float HairGridPressureTerm(float gradient, float overpressure, int othersMass, int totalMass)
{
    return totalMass > 0 ? -gradient * overpressure * (float)othersMass / (float)totalMass : 0.0f;
}

// The PIC share a frame of `seconds` takes, from the share `perSixtieth` a frame of 1/60 s does.
HAIR_SHARED_INLINE float HairGridPicShare(float perSixtieth, float seconds)
{
    return perSixtieth > 0.0f ? 1.0f - HAIR_GRID_POW(1.0f - (perSixtieth < 1.0f ? perSixtieth : 1.0f), seconds * 60.0f) : 0.0f;
}

#ifdef __cplusplus
} // namespace br::hair
#endif

#endif // BR_HAIR_GRID_SHARED_H
