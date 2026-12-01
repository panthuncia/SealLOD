#pragma once

// Mesh colliders on the CPU (step S8a; docs/hair.md, "Mesh collision (S8a)"): a collision proxy made ready for a signed
// distance field (welded, its open edges counted), the field's box, the field built as the GPU builds it
// (HairMeshFieldShared.h's splat and jump flood), the exact signed distance it approximates, a trilinear query, and what a
// groom built at load takes from a scalp mesh (its roots moved onto it, and a ScalpMesh for per-root skin binding).

#include "Hair/GroomBuilder.h"
#include "Hair/GroomSource.h"
#include "Hair/HairMath.h"

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace br::hair {

// A triangle mesh with skin influences, in its entity's mesh space, ready for a field.
struct MeshFieldMesh {
    std::vector<Float3> positions;
    std::vector<std::uint32_t> indices; // three per triangle
    std::vector<std::array<std::uint32_t, 4>> joints; // per vertex; empty: not skinned
    std::vector<std::array<float, 4>> weights;
    // The triangle across each edge (AB, BC, CA) of each triangle; HAIR_INVALID_INDEX on an open boundary (an edge with
    // one triangle; an edge shared by more than two takes the first other).
    std::vector<std::uint32_t> adjacency;
    std::uint32_t boundaryEdges = 0u;
    Float3 boundsMin{};
    Float3 boundsMax{};

    std::uint32_t TriangleCount() const { return static_cast<std::uint32_t>(indices.size() / 3u); }
};

// Welded by position (exact), with collapsed triangles left out. Joints and weights may be empty.
MeshFieldMesh MakeMeshFieldMesh(std::span<const Float3> positions, std::span<const std::uint32_t> indices,
    std::span<const std::array<std::uint32_t, 4>> joints = {}, std::span<const std::array<float, 4>> weights = {});

// A field's box: `origin` its lower corner, cubic cells of `voxel`, resolution cells a side (mesh units).
struct MeshFieldBox {
    Float3 origin{};
    float voxel = 0.0f;
    std::uint32_t resolution[3] = { 0u, 0u, 0u };
    std::uint32_t CellCount() const { return resolution[0] * resolution[1] * resolution[2]; }
};

// The box around [boundsMin, boundsMax] grown by `margin` (mesh units) on every side, cells of `voxel`, and coarser where
// a side would need more than `maxPerSide` cells (every side takes the same, coarser voxel).
MeshFieldBox FitMeshFieldBox(Float3 boundsMin, Float3 boundsMax, float voxel, float margin, std::uint32_t maxPerSide);

struct MeshFieldCell {
    float distance = 0.0f; // signed, mesh units
    std::uint32_t triangle = 0u;
};

struct MeshFieldBuildStats {
    std::uint64_t splatTests = 0u; // point-triangle distances the splat took
    std::uint64_t floodTests = 0u; // and the jump flood
    std::uint32_t passes = 0u;     // flood passes
    std::uint32_t seeded = 0u;     // cells the splat reached
};

// The field of `mesh` at `positions` (its rest positions, or skinned ones), as hairMeshField.hlsl builds it.
std::vector<MeshFieldCell> BuildMeshField(const MeshFieldMesh& mesh, std::span<const Float3> positions, const MeshFieldBox& box,
    MeshFieldBuildStats* stats = nullptr);

// Step S10c: the field closed by `radius` (mesh units; HairMeshCloseReach / HairMeshClosedDistance), as the field pass's
// closing passes do it (a jump flood over the seeds of the dilated shape's boundary). Grooves narrower than twice the radius
// become solid. Returns the cells it changed.
std::uint32_t CloseMeshField(std::vector<MeshFieldCell>& cells, const MeshFieldBox& box, float radius);

// The exact signed distance from `p` to the mesh at `positions` (every triangle), signed by the winding number along z as
// the field is (HairMeshColumnCrossing); `normal` gets the outward unit direction from the closest point, `triangle` the nearest.
float MeshSignedDistance(const MeshFieldMesh& mesh, std::span<const Float3> positions, Float3 p, Float3* normal = nullptr,
    std::uint32_t* triangle = nullptr);

// The trilinear field at `p` (mesh units) and its gradient (unnormalized, the trilinear derivative); HAIR_MESH_FAR outside
// the box (the cells' centres span it less half a cell each side: a query is clamped onto that).
float SampleMeshField(std::span<const MeshFieldCell> cells, const MeshFieldBox& box, Float3 p, Float3* gradient = nullptr);

// The first hit of the ray origin + t * direction (unit) with the mesh, t > 0; false for none.
bool RayMeshHit(const MeshFieldMesh& mesh, Float3 origin, Float3 direction, float& t);

// Fits a groom to a scalp mesh (hair.load scalp): every strand is moved so that its root lies on the mesh where the ray
// from `center` through the root leaves it last within `shell` of the farthest root (over an ear, not under it), and the points of the strand within `shell` (groom units) of the sphere
// the roots lay on (the root's own distance from `center`) take their own direction's offset there, blending into the
// root's offset further out, so that hair lying on the old head lies on the mesh. Returns the strands moved; `largest`
// gets the largest root move. Strands whose ray misses the mesh are left.
std::uint32_t FitGroomToScalp(GroomSource& source, const MeshFieldMesh& mesh, Float3 center, float shell, float* largest = nullptr);

// The mesh as BuildGroom's ScalpMesh (per-root skin binding); joints and weights default to joint 0 when the mesh has none.
ScalpMesh MakeScalpMesh(const MeshFieldMesh& mesh);

// A field for the rest-state inverse (RodCollider::field, HairRod.h): built on the CPU at rest, in groom space.
struct RodMeshField {
    MeshFieldBox box;
    std::vector<MeshFieldCell> cells;
};

} // namespace br::hair
