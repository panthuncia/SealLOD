#include "Hair/HairMeshField.h"

#include "Hair/HairMeshFieldShared.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <tuple>
#include <utility>

namespace br::hair {

namespace {

    constexpr float kFloatMax = std::numeric_limits<float>::max();

    Float3 CellCentre(const MeshFieldBox& box, int x, int y, int z)
    {
        return box.origin + Float3{ (static_cast<float>(x) + 0.5f) * box.voxel, (static_cast<float>(y) + 0.5f) * box.voxel,
            (static_cast<float>(z) + 0.5f) * box.voxel };
    }

    float TriangleDistance(const MeshFieldMesh& mesh, std::span<const Float3> positions, std::uint32_t t, Float3 p)
    {
        return HairMeshTriangleDistance(p, positions[mesh.indices[3u * t]], positions[mesh.indices[3u * t + 1u]],
            positions[mesh.indices[3u * t + 2u]]);
    }

    // Moeller and Trumbore 1997.
    bool RayTriangle(Float3 origin, Float3 direction, Float3 a, Float3 b, Float3 c, float& t)
    {
        const Float3 e1 = b - a, e2 = c - a;
        const Float3 p = Cross(direction, e2);
        const float det = Dot(e1, p);
        if (std::abs(det) < 1.0e-12f) return false;
        const float inverse = 1.0f / det;
        const Float3 s = origin - a;
        const float u = Dot(s, p) * inverse;
        if (u < 0.0f || u > 1.0f) return false;
        const Float3 q = Cross(s, e1);
        const float v = Dot(direction, q) * inverse;
        if (v < 0.0f || u + v > 1.0f) return false;
        t = Dot(e2, q) * inverse;
        return t > 0.0f;
    }

} // namespace

MeshFieldMesh MakeMeshFieldMesh(std::span<const Float3> positions, std::span<const std::uint32_t> indices,
    std::span<const std::array<std::uint32_t, 4>> joints, std::span<const std::array<float, 4>> weights)
{
    MeshFieldMesh mesh;
    // Weld by exact position.
    std::map<std::tuple<float, float, float>, std::uint32_t> welded;
    std::vector<std::uint32_t> remap(positions.size());
    const bool skinned = joints.size() == positions.size() && weights.size() == positions.size();
    for (std::size_t v = 0u; v < positions.size(); ++v) {
        const auto key = std::make_tuple(positions[v].x, positions[v].y, positions[v].z);
        const auto [found, inserted] = welded.emplace(key, static_cast<std::uint32_t>(mesh.positions.size()));
        if (inserted) {
            mesh.positions.push_back(positions[v]);
            if (skinned) {
                mesh.joints.push_back(joints[v]);
                mesh.weights.push_back(weights[v]);
            }
        }
        remap[v] = found->second;
    }
    for (std::size_t t = 0u; t + 2u < indices.size(); t += 3u) {
        const std::uint32_t a = remap[indices[t]], b = remap[indices[t + 1u]], c = remap[indices[t + 2u]];
        if (a == b || b == c || c == a) continue;
        mesh.indices.insert(mesh.indices.end(), { a, b, c });
    }
    // Edge adjacency: an edge (u, v) of one triangle meets (v, u) of its neighbour on a consistently wound surface; an
    // edge met the same way round (a flipped neighbour) is joined too.
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<std::uint32_t>> edges;
    const std::uint32_t triangles = mesh.TriangleCount();
    for (std::uint32_t t = 0u; t < triangles; ++t) {
        for (std::uint32_t k = 0u; k < 3u; ++k) {
            const std::uint32_t u = mesh.indices[3u * t + k], v = mesh.indices[3u * t + (k + 1u) % 3u];
            edges[{ std::min(u, v), std::max(u, v) }].push_back(t);
        }
    }
    mesh.adjacency.assign(3u * static_cast<std::size_t>(triangles), HAIR_INVALID_INDEX);
    for (std::uint32_t t = 0u; t < triangles; ++t) {
        for (std::uint32_t k = 0u; k < 3u; ++k) {
            const std::uint32_t u = mesh.indices[3u * t + k], v = mesh.indices[3u * t + (k + 1u) % 3u];
            for (const std::uint32_t other : edges[{ std::min(u, v), std::max(u, v) }]) {
                if (other != t) {
                    mesh.adjacency[3u * t + k] = other;
                    break;
                }
            }
            if (mesh.adjacency[3u * t + k] == HAIR_INVALID_INDEX) ++mesh.boundaryEdges;
        }
    }
    mesh.boundsMin = { kFloatMax, kFloatMax, kFloatMax };
    mesh.boundsMax = { -kFloatMax, -kFloatMax, -kFloatMax };
    for (const Float3& p : mesh.positions) {
        mesh.boundsMin = Min(mesh.boundsMin, p);
        mesh.boundsMax = Max(mesh.boundsMax, p);
    }
    return mesh;
}

MeshFieldBox FitMeshFieldBox(Float3 boundsMin, Float3 boundsMax, float voxel, float margin, std::uint32_t maxPerSide)
{
    MeshFieldBox box;
    const Float3 low = boundsMin - Float3{ margin, margin, margin };
    const Float3 size = boundsMax - boundsMin + Float3{ 2.0f * margin, 2.0f * margin, 2.0f * margin };
    const float longest = std::max({ size.x, size.y, size.z });
    box.voxel = std::max(voxel, longest / static_cast<float>(std::max(maxPerSide, 2u)));
    const float extents[3] = { size.x, size.y, size.z };
    for (int axis = 0; axis < 3; ++axis) {
        box.resolution[axis] = std::clamp(static_cast<std::uint32_t>(std::ceil(extents[axis] / box.voxel)), 2u, std::max(maxPerSide, 2u));
    }
    // Centred on the bounds (whole cells).
    const Float3 used{ box.resolution[0] * box.voxel, box.resolution[1] * box.voxel, box.resolution[2] * box.voxel };
    box.origin = low + (size - used) * 0.5f;
    return box;
}

std::vector<MeshFieldCell> BuildMeshField(const MeshFieldMesh& mesh, std::span<const Float3> positions, const MeshFieldBox& box,
    MeshFieldBuildStats* stats)
{
    MeshFieldBuildStats local;
    MeshFieldBuildStats& s = stats ? *stats : local;
    s = {};
    const int rx = static_cast<int>(box.resolution[0]), ry = static_cast<int>(box.resolution[1]), rz = static_cast<int>(box.resolution[2]);
    const std::uint32_t cellCount = box.CellCount();
    std::vector<std::uint32_t> seeds(cellCount, HAIR_MESH_SEED_EMPTY);
    const float band = HAIR_MESH_BAND_VOXELS * box.voxel;
    // The splat: every cell within the band of a triangle, the nearest such triangle.
    for (std::uint32_t t = 0u; t < mesh.TriangleCount(); ++t) {
        const Float3 a = positions[mesh.indices[3u * t]], b = positions[mesh.indices[3u * t + 1u]], c = positions[mesh.indices[3u * t + 2u]];
        const Float3 low = Min(Min(a, b), c), high = Max(Max(a, b), c);
        const auto first = [&](float v, float o) { return static_cast<int>(std::floor((v - band - o) / box.voxel - 0.5f)) + 1; };
        const auto last = [&](float v, float o) { return static_cast<int>(std::floor((v + band - o) / box.voxel - 0.5f)); };
        const int x0 = std::max(first(low.x, box.origin.x), 0), x1 = std::min(last(high.x, box.origin.x), rx - 1);
        const int y0 = std::max(first(low.y, box.origin.y), 0), y1 = std::min(last(high.y, box.origin.y), ry - 1);
        const int z0 = std::max(first(low.z, box.origin.z), 0), z1 = std::min(last(high.z, box.origin.z), rz - 1);
        for (int z = z0; z <= z1; ++z) {
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    ++s.splatTests;
                    const float d = HairMeshTriangleDistance(CellCentre(box, x, y, z), a, b, c);
                    if (d > band) continue;
                    std::uint32_t& seed = seeds[HairMeshCell(x, y, z, box.resolution[0], box.resolution[1], box.resolution[2])];
                    seed = std::min(seed, HairMeshPackSeed(d / band, t));
                }
            }
        }
    }
    std::vector<std::uint32_t> ids(cellCount), next(cellCount);
    for (std::uint32_t cell = 0u; cell < cellCount; ++cell) {
        ids[cell] = HairMeshSeedTriangle(seeds[cell]);
        s.seeded += ids[cell] != HAIR_INVALID_INDEX ? 1u : 0u;
    }
    // The jump flood (JFA+1).
    const std::uint32_t firstStep = HairMeshFirstJump(static_cast<std::uint32_t>(std::max({ rx, ry, rz })));
    for (std::uint32_t step = firstStep, extra = 1u;; step = step > 1u ? step / 2u : 1u) {
        ++s.passes;
        const int jump = static_cast<int>(step);
        for (int z = 0; z < rz; ++z) {
            for (int y = 0; y < ry; ++y) {
                for (int x = 0; x < rx; ++x) {
                    const std::uint32_t cell = HairMeshCell(x, y, z, box.resolution[0], box.resolution[1], box.resolution[2]);
                    const Float3 centre = CellCentre(box, x, y, z);
                    std::uint32_t best = ids[cell];
                    float bestDistance = best != HAIR_INVALID_INDEX ? TriangleDistance(mesh, positions, best, centre) : kFloatMax;
                    for (int k = 0; k < 27; ++k) {
                        if (k == 13) continue;
                        const std::uint32_t neighbour = HairMeshCell(x + (k % 3 - 1) * jump, y + (k / 3 % 3 - 1) * jump, z + (k / 9 - 1) * jump,
                            box.resolution[0], box.resolution[1], box.resolution[2]);
                        if (neighbour == HAIR_INVALID_INDEX) continue;
                        const std::uint32_t candidate = ids[neighbour];
                        if (candidate == HAIR_INVALID_INDEX || candidate == best) continue;
                        ++s.floodTests;
                        const float d = TriangleDistance(mesh, positions, candidate, centre);
                        if (d < bestDistance) {
                            bestDistance = d;
                            best = candidate;
                        }
                    }
                    next[cell] = best;
                }
            }
        }
        std::swap(ids, next);
        if (step == 1u) {
            if (extra == 0u) break;
            --extra;
        }
    }
    // The winding number along z (HairMeshColumnCrossing): each triangle's crossings with the columns of cell centres under
    // it, at the first cell above the crossing, then summed up each column.
    std::vector<int> winding(cellCount, 0);
    for (std::uint32_t t = 0u; t < mesh.TriangleCount(); ++t) {
        const Float3 a = positions[mesh.indices[3u * t]], b = positions[mesh.indices[3u * t + 1u]], c = positions[mesh.indices[3u * t + 2u]];
        const Float3 low = Min(Min(a, b), c), high = Max(Max(a, b), c);
        const int x0 = std::max(static_cast<int>(std::ceil((low.x - box.origin.x) / box.voxel - 0.5f)), 0);
        const int x1 = std::min(static_cast<int>(std::floor((high.x - box.origin.x) / box.voxel - 0.5f)), rx - 1);
        const int y0 = std::max(static_cast<int>(std::ceil((low.y - box.origin.y) / box.voxel - 0.5f)), 0);
        const int y1 = std::min(static_cast<int>(std::floor((high.y - box.origin.y) / box.voxel - 0.5f)), ry - 1);
        for (int y = y0; y <= y1; ++y) {
            for (int x = x0; x <= x1; ++x) {
                const Float3 centre = CellCentre(box, x, y, 0);
                float z = 0.0f;
                const int crossing = HairMeshColumnCrossing(centre.x, centre.y, a, b, c, z);
                if (crossing == 0) continue;
                const int k = std::max(static_cast<int>(std::floor((z - box.origin.z) / box.voxel - 0.5f)) + 1, 0);
                if (k < rz) winding[HairMeshCell(x, y, k, box.resolution[0], box.resolution[1], box.resolution[2])] += crossing;
            }
        }
    }
    for (int y = 0; y < ry; ++y) {
        for (int x = 0; x < rx; ++x) {
            int sum = 0;
            for (int z = 0; z < rz; ++z) {
                int& w = winding[HairMeshCell(x, y, z, box.resolution[0], box.resolution[1], box.resolution[2])];
                sum += w;
                w = sum;
            }
        }
    }
    // The distance to each cell's triangle, signed by its winding.
    std::vector<MeshFieldCell> cells(cellCount);
    for (int z = 0; z < rz; ++z) {
        for (int y = 0; y < ry; ++y) {
            for (int x = 0; x < rx; ++x) {
                const std::uint32_t cell = HairMeshCell(x, y, z, box.resolution[0], box.resolution[1], box.resolution[2]);
                const std::uint32_t t = ids[cell];
                if (t == HAIR_INVALID_INDEX) {
                    cells[cell] = { winding[cell] > 0 ? -HAIR_MESH_FAR : HAIR_MESH_FAR, HAIR_INVALID_INDEX };
                    continue;
                }
                const float d = TriangleDistance(mesh, positions, t, CellCentre(box, x, y, z));
                cells[cell] = { winding[cell] > 0 ? -d : d, t };
            }
        }
    }    return cells;
}

std::uint32_t CloseMeshField(std::vector<MeshFieldCell>& cells, const MeshFieldBox& box, float radius)
{
    if (!(radius > 0.0f)) return 0u;
    const int rx = static_cast<int>(box.resolution[0]), ry = static_cast<int>(box.resolution[1]), rz = static_cast<int>(box.resolution[2]);
    const std::uint32_t cellCount = box.CellCount();
    const auto at = [&](int x, int y, int z) { return HairMeshCell(x, y, z, box.resolution[0], box.resolution[1], box.resolution[2]); };
    // The seeds: cells outside the dilated shape with a neighbour inside it.
    std::vector<std::uint32_t> ids(cellCount, HAIR_INVALID_INDEX), next(cellCount);
    for (int z = 0; z < rz; ++z) {
        for (int y = 0; y < ry; ++y) {
            for (int x = 0; x < rx; ++x) {
                const std::uint32_t cell = at(x, y, z);
                if (cells[cell].distance < radius) continue;
                const int offsets[6][3] = { { -1, 0, 0 }, { 1, 0, 0 }, { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 } };
                for (const auto& o : offsets) {
                    const std::uint32_t n = at(x + o[0], y + o[1], z + o[2]);
                    if (n != HAIR_INVALID_INDEX && cells[n].distance < radius) {
                        ids[cell] = cell;
                        break;
                    }
                }
            }
        }
    }
    const auto centre = [&](std::uint32_t cell) {
        const int x = static_cast<int>(cell % box.resolution[0]), y = static_cast<int>((cell / box.resolution[0]) % box.resolution[1]),
                  z = static_cast<int>(cell / (box.resolution[0] * box.resolution[1]));
        return CellCentre(box, x, y, z);
    };
    // A seed's boundary point (HairMeshCloseSeedPoint), its gradient by central differences (one-sided at the box's sides).
    const auto seedPoint = [&](std::uint32_t cell) {
        const int x = static_cast<int>(cell % box.resolution[0]), y = static_cast<int>((cell / box.resolution[0]) % box.resolution[1]),
                  z = static_cast<int>(cell / (box.resolution[0] * box.resolution[1]));
        const auto value = [&](int a, int b, int c) {
            const std::uint32_t n = at(std::clamp(a, 0, rx - 1), std::clamp(b, 0, ry - 1), std::clamp(c, 0, rz - 1));
            return cells[n].distance;
        };
        const Float3 gradient{ value(x + 1, y, z) - value(x - 1, y, z), value(x, y + 1, z) - value(x, y - 1, z), value(x, y, z + 1) - value(x, y, z - 1) };
        return HairMeshCloseSeedPoint(CellCentre(box, x, y, z), gradient, cells[cell].distance, radius);
    };
    std::vector<Float3> points(cellCount);
    for (std::uint32_t cell = 0u; cell < cellCount; ++cell) {
        if (ids[cell] != HAIR_INVALID_INDEX) points[cell] = seedPoint(cell);
    }
    // The jump flood (JFA+1) of the reach to the dilated shape's boundary.
    const std::uint32_t firstStep = HairMeshFirstJump(static_cast<std::uint32_t>(std::max({ rx, ry, rz })));
    for (std::uint32_t step = firstStep, extra = 1u;; step = step > 1u ? step / 2u : 1u) {
        const int jump = static_cast<int>(step);
        for (int z = 0; z < rz; ++z) {
            for (int y = 0; y < ry; ++y) {
                for (int x = 0; x < rx; ++x) {
                    const std::uint32_t cell = at(x, y, z);
                    const Float3 p = CellCentre(box, x, y, z);
                    std::uint32_t best = ids[cell];
                    float bestReach = best != HAIR_INVALID_INDEX ? HairMeshCloseReach(p, points[best]) : kFloatMax;
                    for (int k = 0; k < 27; ++k) {
                        if (k == 13) continue;
                        const std::uint32_t neighbour = at(x + (k % 3 - 1) * jump, y + (k / 3 % 3 - 1) * jump, z + (k / 9 - 1) * jump);
                        if (neighbour == HAIR_INVALID_INDEX) continue;
                        const std::uint32_t candidate = ids[neighbour];
                        if (candidate == HAIR_INVALID_INDEX || candidate == best) continue;
                        const float reach = HairMeshCloseReach(p, points[candidate]);
                        if (reach < bestReach) {
                            bestReach = reach;
                            best = candidate;
                        }
                    }
                    next[cell] = best;
                }
            }
        }
        std::swap(ids, next);
        if (step == 1u) {
            if (extra == 0u) break;
            --extra;
        }
    }
    std::uint32_t changed = 0u;
    for (std::uint32_t cell = 0u; cell < cellCount; ++cell) {
        if (ids[cell] == HAIR_INVALID_INDEX || cells[cell].distance >= radius) continue;
        const float closed = HairMeshClosedDistance(cells[cell].distance, HairMeshCloseReach(centre(cell), points[ids[cell]]), radius, box.voxel);
        changed += closed < cells[cell].distance ? 1u : 0u;
        cells[cell].distance = closed;
    }
    return changed;
}

float MeshSignedDistance(const MeshFieldMesh& mesh, std::span<const Float3> positions, Float3 p, Float3* normal, std::uint32_t* triangle)
{
    float best = kFloatMax;
    std::uint32_t bestTriangle = HAIR_INVALID_INDEX;
    for (std::uint32_t t = 0u; t < mesh.TriangleCount(); ++t) {
        const float d = TriangleDistance(mesh, positions, t, p);
        if (d < best) {
            best = d;
            bestTriangle = t;
        }
    }
    if (bestTriangle == HAIR_INVALID_INDEX) return HAIR_MESH_FAR;
    // The winding number of the column through p below it.
    int winding = 0;
    for (std::uint32_t t = 0u; t < mesh.TriangleCount(); ++t) {
        float z = 0.0f;
        const int crossing = HairMeshColumnCrossing(p.x, p.y, positions[mesh.indices[3u * t]], positions[mesh.indices[3u * t + 1u]],
            positions[mesh.indices[3u * t + 2u]], z);
        if (crossing != 0 && z < p.z) winding += crossing;
    }
    std::uint32_t feature = 0u;
    const Float3 q = HairMeshClosestPoint(p, positions[mesh.indices[3u * bestTriangle]], positions[mesh.indices[3u * bestTriangle + 1u]],
        positions[mesh.indices[3u * bestTriangle + 2u]], feature);
    const float sign = winding > 0 ? -1.0f : 1.0f;
    if (normal) *normal = Normalize((p - q) * sign);
    if (triangle) *triangle = bestTriangle;
    return best * sign;
}
float SampleMeshField(std::span<const MeshFieldCell> cells, const MeshFieldBox& box, Float3 p, Float3* gradient)
{
    const Float3 local = (p - box.origin) * (1.0f / box.voxel) - Float3{ 0.5f, 0.5f, 0.5f };
    const float coords[3] = { local.x, local.y, local.z };
    int base[3];
    float fraction[3];
    for (int axis = 0; axis < 3; ++axis) {
        const float last = static_cast<float>(box.resolution[axis]) - 1.0f;
        if (coords[axis] < -0.5f || coords[axis] > last + 0.5f) {
            if (gradient) *gradient = Float3{ 0.0f, 1.0f, 0.0f };
            return HAIR_MESH_FAR;
        }
        const float clamped = std::clamp(coords[axis], 0.0f, last);
        base[axis] = std::min(static_cast<int>(std::floor(clamped)), static_cast<int>(box.resolution[axis]) - 2);
        fraction[axis] = clamped - static_cast<float>(base[axis]);
    }
    float value = 0.0f;
    Float3 slope{};
    for (std::uint32_t corner = 0u; corner < 8u; ++corner) {
        const std::uint32_t cell = HairMeshCell(base[0] + static_cast<int>(corner & 1u), base[1] + static_cast<int>((corner >> 1u) & 1u),
            base[2] + static_cast<int>((corner >> 2u) & 1u), box.resolution[0], box.resolution[1], box.resolution[2]);
        const float d = cells[cell].distance;
        value += HairMeshCornerWeight(fraction[0], fraction[1], fraction[2], corner) * d;
        const float sx = (corner & 1u) != 0u ? 1.0f : -1.0f, sy = (corner & 2u) != 0u ? 1.0f : -1.0f, sz = (corner & 4u) != 0u ? 1.0f : -1.0f;
        const float wx = (corner & 1u) != 0u ? fraction[0] : 1.0f - fraction[0];
        const float wy = (corner & 2u) != 0u ? fraction[1] : 1.0f - fraction[1];
        const float wz = (corner & 4u) != 0u ? fraction[2] : 1.0f - fraction[2];
        slope = slope + Float3{ sx * wy * wz, wx * sy * wz, wx * wy * sz } * d;
    }
    if (gradient) *gradient = slope * (1.0f / box.voxel);
    return value;
}

bool RayMeshHit(const MeshFieldMesh& mesh, Float3 origin, Float3 direction, float& t)
{
    t = kFloatMax;
    for (std::uint32_t triangle = 0u; triangle < mesh.TriangleCount(); ++triangle) {
        float hit = 0.0f;
        if (RayTriangle(origin, direction, mesh.positions[mesh.indices[3u * triangle]], mesh.positions[mesh.indices[3u * triangle + 1u]],
                mesh.positions[mesh.indices[3u * triangle + 2u]], hit) && hit < t) {
            t = hit;
        }
    }
    return t < kFloatMax;
}

std::uint32_t FitGroomToScalp(GroomSource& source, const MeshFieldMesh& mesh, Float3 center, float shell, float* largest)
{
    // The mesh's distance from `center` by direction, cast once on a latitude-longitude map and read bilinearly (casting
    // per point would cast millions of rays).
    constexpr int kLongitudes = 256, kLatitudes = 128;
    constexpr float kPi = 3.14159265358979f;
    // The surface a strand is laid on is the outermost the ray meets within `shell` of the farthest root (an ear standing
    // off the head: hair goes over it, not through it), and not a body part further out (the shoulders under the jaw).
    float farthestRoot = 0.0f;
    for (std::uint32_t s = 0u; s < source.StrandCount(); ++s) {
        farthestRoot = std::max(farthestRoot, Length(source.positions[source.strandPointOffsets[s]] - center));
    }
    const float limit = farthestRoot + shell;
    std::vector<float> radius(static_cast<std::size_t>(kLongitudes) * (kLatitudes + 1), -1.0f);
    for (int j = 0; j <= kLatitudes; ++j) {
        const float theta = kPi * static_cast<float>(j) / kLatitudes;
        for (int i = 0; i < kLongitudes; ++i) {
            const float phi = 2.0f * kPi * static_cast<float>(i) / kLongitudes;
            const Float3 d{ std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi) };
            float outermost = -1.0f;
            for (std::uint32_t triangle = 0u; triangle < mesh.TriangleCount(); ++triangle) {
                float hit = 0.0f;
                if (RayTriangle(center, d, mesh.positions[mesh.indices[3u * triangle]], mesh.positions[mesh.indices[3u * triangle + 1u]],
                        mesh.positions[mesh.indices[3u * triangle + 2u]], hit) && hit <= limit) {
                    outermost = std::max(outermost, hit);
                }
            }
            radius[static_cast<std::size_t>(j) * kLongitudes + i] = outermost;
        }
    }
    // A smoothed copy (a box blur over about 8 degrees, twice): strands are laid on it, so that the step at an ear's outline
    // does not kink them (a kinked groomed shape is prestress the rest state cannot hold, and springs at the start); then
    // every point within the shell is pushed out radially to the exact map plus a clearance.
    std::vector<float> smooth = radius;
    for (int pass = 0; pass < 2; ++pass) {
        std::vector<float> next(smooth.size(), -1.0f);
        constexpr int kHalf = 3;
        for (int j = 0; j <= kLatitudes; ++j) {
            for (int i = 0; i < kLongitudes; ++i) {
                float sum = 0.0f;
                int count = 0;
                for (int dj = -kHalf; dj <= kHalf; ++dj) {
                    const int jj = std::clamp(j + dj, 0, kLatitudes);
                    for (int di = -kHalf; di <= kHalf; ++di) {
                        const float r = smooth[static_cast<std::size_t>(jj) * kLongitudes + (i + di + kLongitudes) % kLongitudes];
                        if (r < 0.0f) continue;
                        sum += r;
                        ++count;
                    }
                }
                next[static_cast<std::size_t>(j) * kLongitudes + i] = count != 0 ? sum / static_cast<float>(count) : -1.0f;
            }
        }
        smooth = std::move(next);
    }
    const auto along = [&](const std::vector<float>& map, Float3 d) {
        const float theta = std::acos(std::clamp(d.y, -1.0f, 1.0f)) / kPi * kLatitudes;
        float phi = std::atan2(d.z, d.x) / (2.0f * kPi) * kLongitudes;
        if (phi < 0.0f) phi += kLongitudes;
        const int j0 = std::min(static_cast<int>(theta), kLatitudes - 1), i0 = static_cast<int>(phi) % kLongitudes;
        const float fj = theta - static_cast<float>(j0), fi = phi - std::floor(phi);
        const float r[4] = { map[static_cast<std::size_t>(j0) * kLongitudes + i0], map[static_cast<std::size_t>(j0) * kLongitudes + (i0 + 1) % kLongitudes],
            map[static_cast<std::size_t>(j0 + 1) * kLongitudes + i0], map[static_cast<std::size_t>(j0 + 1) * kLongitudes + (i0 + 1) % kLongitudes] };
        if (r[0] < 0.0f || r[1] < 0.0f || r[2] < 0.0f || r[3] < 0.0f) return -1.0f;
        return (r[0] * (1.0f - fi) + r[1] * fi) * (1.0f - fj) + (r[2] * (1.0f - fi) + r[3] * fi) * fj;
    };
    const float clearance = 0.02f * farthestRoot;
    std::uint32_t moved = 0u;
    float most = 0.0f;
    const std::uint32_t strands = source.StrandCount();
    for (std::uint32_t s = 0u; s < strands; ++s) {
        const std::uint32_t first = source.strandPointOffsets[s], end = source.strandPointOffsets[s + 1u];
        const Float3 root = source.positions[first];
        const float rootDistance = Length(root - center);
        if (!(rootDistance > 0.0f)) continue;
        const Float3 rootDirection = (root - center) * (1.0f / rootDistance);
        const float rootSurface = along(radius, rootDirection);
        const float rootSmooth = along(smooth, rootDirection);
        if (rootSurface < 0.0f || rootSmooth < 0.0f) continue;
        // The root goes onto the mesh itself; the strand's points take the smoothed map's move.
        const Float3 rootOffset = rootDirection * (rootSmooth - rootDistance);
        for (std::uint32_t i = first; i < end; ++i) {
            const Float3 p = source.positions[i];
            const float distance = Length(p - center);
            const float t = shell > 0.0f ? std::clamp(1.0f - (distance - rootDistance) / shell, 0.0f, 1.0f) : 0.0f;
            const float w = t * t * (3.0f - 2.0f * t);
            Float3 offset = rootOffset;
            Float3 direction = rootDirection;
            if (distance > 0.0f) {
                direction = (p - center) * (1.0f / distance);
                const float surface = along(smooth, direction);
                if (w > 0.0f && surface >= 0.0f) offset = Lerp(rootOffset, direction * (surface - rootDistance), w);
            }
            Float3 q = p + offset;
            if (i == first) {
                q = center + rootDirection * rootSurface;
            } else if (t > 0.0f) {
                // Out of the mesh where the smoothing laid it inside (over an ear).
                const float qDistance = Length(q - center);
                const Float3 qDirection = qDistance > 0.0f ? (q - center) * (1.0f / qDistance) : direction;
                const float exact = along(radius, qDirection);
                if (exact >= 0.0f && qDistance < exact + clearance) q = center + qDirection * (exact + clearance);
            }
            source.positions[i] = q;
        }
        most = std::max(most, std::abs(rootSurface - rootDistance));
        ++moved;
    }
    // Then every point but the roots, and every segment, out of the whole mesh (the radial lay sees only the surface about the
    // head: hair hanging through the shoulders or threaded through the collar is not under it), along the gradient of a field
    // built here (cells of a tenth of the shell over the groom's bounds: a thin part such as the collar's 9 mm tube needs about
    // three across), to the clearance: the groomed shape drapes over what it passed through. A segment whose middle is inside
    // is moved out as a whole (its two ends by the same move), so no segment is left threaded through a thin part. Three
    // rounds over the strands.
    if (shell > 0.0f && source.StrandCount() != 0u) {
        Float3 low{ kFloatMax, kFloatMax, kFloatMax }, high{ -kFloatMax, -kFloatMax, -kFloatMax };
        for (const Float3& p : source.positions) {
            low = Min(low, p);
            high = Max(high, p);
        }
        low = Max(low, mesh.boundsMin);
        high = Min(high, mesh.boundsMax);
        if (low.x < high.x && low.y < high.y && low.z < high.z) {
            const MeshFieldBox box = FitMeshFieldBox(low, high, 0.1f * shell, shell, 256u);
            const std::vector<MeshFieldCell> cells = BuildMeshField(mesh, mesh.positions, box);
            const auto pushOut = [&](Float3 p) {
                Float3 move{};
                for (int iteration = 0; iteration < 3; ++iteration) {
                    Float3 gradient{};
                    const float d = SampleMeshField(cells, box, p + move, &gradient);
                    if (d >= clearance || d >= HAIR_MESH_FAR) break;
                    move = move + Normalize(gradient) * (clearance - d);
                }
                return move;
            };
            for (int round = 0; round < 3; ++round) {
                for (std::uint32_t s = 0u; s < strands; ++s) {
                    const std::uint32_t first = source.strandPointOffsets[s], end = source.strandPointOffsets[s + 1u];
                    for (std::uint32_t i = first + 1u; i < end; ++i) {
                        source.positions[i] = source.positions[i] + pushOut(source.positions[i]);
                        const Float3 move = pushOut((source.positions[i - 1u] + source.positions[i]) * 0.5f);
                        if (Dot(move, move) == 0.0f) continue;
                        if (i - 1u != first) source.positions[i - 1u] = source.positions[i - 1u] + move;
                        source.positions[i] = source.positions[i] + move;
                    }
                }
            }
        }
    }    if (largest) *largest = most;
    return moved;
}

ScalpMesh MakeScalpMesh(const MeshFieldMesh& mesh)
{
    ScalpMesh scalp;
    scalp.positions = mesh.positions;
    scalp.indices = mesh.indices;
    if (mesh.joints.size() == mesh.positions.size()) {
        scalp.joints = mesh.joints;
        scalp.weights = mesh.weights;
    } else {
        scalp.joints.assign(mesh.positions.size(), { 0u, 0u, 0u, 0u });
        scalp.weights.assign(mesh.positions.size(), { 1.0f, 0.0f, 0.0f, 0.0f });
    }
    return scalp;
}

} // namespace br::hair
