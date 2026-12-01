#ifndef BR_HAIR_MESH_FIELD_SHARED_H
#define BR_HAIR_MESH_FIELD_SHARED_H

// The arithmetic of the mesh colliders' signed distance fields (step S8a; docs/hair.md, "Mesh collision (S8a)"), written
// once for C++ and HLSL like HairGridShared.h: the closest point on a triangle and which of its features (face, edge,
// vertex) it lies on, the normal that gives a point's sign there, the seed a splatted triangle leaves in a cell, and the
// trilinear weights a query takes, and the crossings that sign the field. The field pass (hairMeshField.hlsl) builds a field with them, the simulate and evaluate
// passes query it, and HairMeshField.cpp builds the same field on the CPU (HairCoreTests checks it against the exact
// distance). The loops over cells and triangles are each side's own.
//
// A field is a box of resolution.x * y * z cells in its entity's mesh space (HairMeshColliderGPU), cell (i, j, k) centred
// at origin + (i + 0.5, j + 0.5, k + 0.5) * voxel, x fastest. Each cell holds the signed distance (mesh units, negative
// inside) from its centre to the proxy's surface and the proxy triangle it is nearest.
//
// The distance is to the nearest triangle (the splat's within its band, the jump flood's beyond); the sign is the winding
// number along z (HairMeshColumnCrossing below).


#ifdef __cplusplus
#include "Hair/HairGPUTypes.h"

#include <cmath>

#ifndef HAIR_SHARED_INLINE
#define HAIR_SHARED_INLINE inline
#endif
#define HAIR_MF_DOT(a, b) Dot(a, b)
#define HAIR_MF_CROSS(a, b) Cross(a, b)
#define HAIR_MF_OUT(type) type&
#define HAIR_MF_SQRT(x) std::sqrt(x)

namespace br::hair {
#else
#ifndef HAIR_SHARED_INLINE
#define HAIR_SHARED_INLINE
#endif
#define HAIR_MF_DOT(a, b) dot(a, b)
#define HAIR_MF_CROSS(a, b) cross(a, b)
#define HAIR_MF_OUT(type) out type
#define HAIR_MF_SQRT(x) sqrt(x)
#endif

// The feature of a triangle (a, b, c) a closest point lies on.
#define HAIR_MESH_FEATURE_FACE 0u
#define HAIR_MESH_FEATURE_EDGE_AB 1u // edge k + 1 joins corners k and k + 1 (mod 3): its neighbour is adjacency[k]
#define HAIR_MESH_FEATURE_EDGE_BC 2u
#define HAIR_MESH_FEATURE_EDGE_CA 3u
#define HAIR_MESH_FEATURE_VERTEX_A 4u // vertex k + 4 is corner k
#define HAIR_MESH_FEATURE_VERTEX_B 5u
#define HAIR_MESH_FEATURE_VERTEX_C 6u

// A proxy has at most this many triangles: a seed packs a triangle in 16 bits (0xFFFF is none).
#define HAIR_MESH_MAX_TRIANGLES 65535u
#define HAIR_MESH_SEED_EMPTY 0xFFFFFFFFu
// The splat's band, in voxels: every cell whose centre is within this of a triangle gets that triangle exactly (the
// nearest of those within it); the jump flood fills the rest.
#define HAIR_MESH_BAND_VOXELS 2.0f
// A query outside the box: far outside (metres; no contact).
#define HAIR_MESH_FAR 1.0e3f

// The closest point to p on triangle (a, b, c) and its feature (HAIR_MESH_FEATURE_*); Ericson, "Real-Time Collision
// Detection", 5.1.5, with each early return naming its region. A zero-area triangle gives one of its corners or edges.
HAIR_SHARED_INLINE float3 HairMeshClosestPoint(float3 p, float3 a, float3 b, float3 c, HAIR_MF_OUT(uint) feature)
{
    const float3 ab = b - a;
    const float3 ac = c - a;
    const float3 ap = p - a;
    const float d1 = HAIR_MF_DOT(ab, ap);
    const float d2 = HAIR_MF_DOT(ac, ap);
    if (d1 <= 0.0f && d2 <= 0.0f)
    {
        feature = HAIR_MESH_FEATURE_VERTEX_A;
        return a;
    }
    const float3 bp = p - b;
    const float d3 = HAIR_MF_DOT(ab, bp);
    const float d4 = HAIR_MF_DOT(ac, bp);
    if (d3 >= 0.0f && d4 <= d3)
    {
        feature = HAIR_MESH_FEATURE_VERTEX_B;
        return b;
    }
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0f && d1 >= 0.0f && d3 <= 0.0f)
    {
        feature = HAIR_MESH_FEATURE_EDGE_AB;
        return a + ab * (d1 / (d1 - d3));
    }
    const float3 cp = p - c;
    const float d5 = HAIR_MF_DOT(ab, cp);
    const float d6 = HAIR_MF_DOT(ac, cp);
    if (d6 >= 0.0f && d5 <= d6)
    {
        feature = HAIR_MESH_FEATURE_VERTEX_C;
        return c;
    }
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0f && d2 >= 0.0f && d6 <= 0.0f)
    {
        feature = HAIR_MESH_FEATURE_EDGE_CA;
        return a + ac * (d2 / (d2 - d6));
    }
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0f && (d4 - d3) >= 0.0f && (d5 - d6) >= 0.0f)
    {
        feature = HAIR_MESH_FEATURE_EDGE_BC;
        return b + (c - b) * ((d4 - d3) / ((d4 - d3) + (d5 - d6)));
    }
    const float sum = va + vb + vc;
    feature = HAIR_MESH_FEATURE_FACE;
    if (!(sum > 0.0f))
    {
        feature = HAIR_MESH_FEATURE_VERTEX_A;
        return a;
    }
    return a + ab * (vb / sum) + ac * (vc / sum);
}

// The distance from p to triangle (a, b, c), for the splat and the flood (no feature needed).
HAIR_SHARED_INLINE float HairMeshTriangleDistance(float3 p, float3 a, float3 b, float3 c)
{
    uint feature;
    const float3 q = HairMeshClosestPoint(p, a, b, c, feature);
    const float3 d = p - q;
    return HAIR_MF_SQRT(HAIR_MF_DOT(d, d));
}

// The sign is the winding number along +z (step S8a; the angle-weighted pseudonormal of the nearest feature was tried first
// and is wrong for a union of closed parts: a point inside the chest nearer to a collar ring's surface than to the chest's
// took the collar's "outside"). A ray from below the box up a column of cell centres crosses the proxy's triangles; a
// triangle facing down (normal z < 0) is entered (+1), one facing up left (-1); a cell's winding is the sum over the
// crossings under its centre, and it is inside when that is above 0. That is right for any union of closed, consistently
// wound parts, overlapping or not. An open surface is signed right where the columns miss its holes (the bust's torso is
// cut by a horizontal plane, which no column crosses); a column through a hole gets the winding of the part it misses.
// The crossing of triangle (a, b, c) with the column through (x, y): +1 entered, -1 left, 0 none; `z` where. A centre on
// an edge or a vertex is a measure-zero case (columns are not grid-aligned with real meshes); edge-on triangles count 0.
HAIR_SHARED_INLINE int HairMeshColumnCrossing(float x, float y, float3 a, float3 b, float3 c, HAIR_MF_OUT(float) z)
{
    z = 0.0f;
    const float e0 = (b.x - a.x) * (y - a.y) - (b.y - a.y) * (x - a.x);
    const float e1 = (c.x - b.x) * (y - b.y) - (c.y - b.y) * (x - b.x);
    const float e2 = (a.x - c.x) * (y - c.y) - (a.y - c.y) * (x - c.x);
    const float area = e0 + e1 + e2; // twice the signed area in xy: the normal's z, up to a positive factor
    if (area == 0.0f || ((e0 < 0.0f || e1 < 0.0f || e2 < 0.0f) && (e0 > 0.0f || e1 > 0.0f || e2 > 0.0f)))
    {
        return 0;
    }
    // Barycentrics from the edge functions: e1 weighs a, e2 b, e0 c.
    z = (e1 * a.z + e2 * b.z + e0 * c.z) / area;
    return area > 0.0f ? -1 : 1;
}
// A triangle's unit normal (counter-clockwise front), zero for a zero-area one.
HAIR_SHARED_INLINE float3 HairMeshFaceNormal(float3 a, float3 b, float3 c)
{
    const float3 n = HAIR_MF_CROSS(b - a, c - a);
    const float lengthSquared = HAIR_MF_DOT(n, n);
    return lengthSquared > 1.0e-30f ? n * (1.0f / HAIR_MF_SQRT(lengthSquared)) : n * 0.0f;
}

// What a splatted triangle leaves in a cell its band reaches: its distance as a share of the band in the high 16 bits (so
// the smallest wins an atomic minimum), the triangle in the low 16.
HAIR_SHARED_INLINE uint HairMeshPackSeed(float distanceOverBand, uint triangleIndex)
{
    const float clamped = distanceOverBand < 0.0f ? 0.0f : (distanceOverBand > 1.0f ? 1.0f : distanceOverBand);
    return ((uint)(clamped * 65534.0f + 0.5f) << 16u) | (triangleIndex & 0xFFFFu);
}

HAIR_SHARED_INLINE uint HairMeshSeedTriangle(uint seed)
{
    return seed == HAIR_MESH_SEED_EMPTY ? HAIR_INVALID_INDEX : (seed & 0xFFFFu);
}

// A cell's index; HAIR_INVALID_INDEX outside the box.
HAIR_SHARED_INLINE uint HairMeshCell(int x, int y, int z, uint resolutionX, uint resolutionY, uint resolutionZ)
{
    if (x < 0 || y < 0 || z < 0 || x >= (int)resolutionX || y >= (int)resolutionY || z >= (int)resolutionZ) return HAIR_INVALID_INDEX;
    return ((uint)z * resolutionY + (uint)y) * resolutionX + (uint)x;
}

// The trilinear weight of corner `corner` (bit 0 x, 1 y, 2 z: set is the upper cell) at fractions (fx, fy, fz).
HAIR_SHARED_INLINE float HairMeshCornerWeight(float fx, float fy, float fz, uint corner)
{
    return ((corner & 1u) != 0u ? fx : 1.0f - fx) * ((corner & 2u) != 0u ? fy : 1.0f - fy) * ((corner & 4u) != 0u ? fz : 1.0f - fz);
}

// The jump flood's steps: the first is the largest power of two under the box's longest side, halving to 1, then one more
// pass at 1 (JFA+1, Rong and Tan 2006).
HAIR_SHARED_INLINE uint HairMeshFirstJump(uint longestSide)
{
    uint step = 1u;
    while (step * 2u < longestSide) step *= 2u;
    return step;
}

// Step S10c, gap closing: the field of the proxy closed by `radius` (a morphological closing: dilated by it, then eroded by
// it), so a groove narrower than twice the radius (behind an ear, between parts) is solid and its distance and gradient
// are the closed shape's, not two opposite surfaces'. A cell is a seed of the closing's flood when its distance is at
// least the radius (outside the dilated shape) and one of its six neighbours' is under it; it stands for the point of the
// dilated shape's boundary `seedPoint` (its centre less its unit gradient times its distance past the radius).
// `HairMeshCloseReach` is the distance from a cell centre `p` to it: exact for a plane. A cell under the radius then takes
// the closed shape's distance where that is less than its own (HairMeshClosedDistance).
HAIR_SHARED_INLINE float3 HairMeshCloseSeedPoint(float3 seedCentre, float3 seedGradient, float seedDistance, float radius)
{
    const float g2 = HAIR_MF_DOT(seedGradient, seedGradient);
    return g2 > 1.0e-12f ? seedCentre - seedGradient * ((seedDistance - radius) / HAIR_MF_SQRT(g2)) : seedCentre;
}

HAIR_SHARED_INLINE float HairMeshCloseReach(float3 p, float3 seedPoint)
{
    const float3 d = p - seedPoint;
    return HAIR_MF_SQRT(HAIR_MF_DOT(d, d));
}

// The closed distance of a cell under the radius: radius - reach + `tolerance`, where that is below its own distance. The
// reach is exact only for a plane: on a curved surface a seed's boundary point is off by up to about a voxel, so the
// closed shape is taken `tolerance` (a voxel) thinner, and a surface the closing does not change keeps its own distance.
// Step S10d: a smooth minimum over blend = HAIR_MESH_CLOSE_BLEND tolerance (quadratic: min - h^2 blend / 4, h = 1 -
// |closed - distance| / blend): the plain minimum of two surfaces that cross at an angle (the tolerance makes them cross where
// the closing's fillet meets the face) is a crease of the field. Where the closing is exact (a plane: closed = distance +
// tolerance) nothing changes; elsewhere a surface moves out by at most blend / 4. (A wider blend, a whole voxel, moved the
// test head's regular surfaces 1.5 mm.)
#ifndef HAIR_MESH_CLOSE_BLEND
#define HAIR_MESH_CLOSE_BLEND 0.5f
#endif
HAIR_SHARED_INLINE float HairMeshClosedDistance(float distance, float reach, float radius, float tolerance)
{
    if (distance >= radius) return distance;
    const float closed = radius - reach + tolerance;
    const float lower = closed < distance ? closed : distance;
    const float apart = closed > distance ? closed - distance : distance - closed;
    const float blend = HAIR_MESH_CLOSE_BLEND * tolerance;
    const float h = blend > 0.0f && apart < blend ? 1.0f - apart / blend : 0.0f;
    return lower - h * h * blend * 0.25f;
}

#ifdef __cplusplus
} // namespace br::hair
#endif

#endif // BR_HAIR_MESH_FIELD_SHARED_H
