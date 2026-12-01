#include "Hair/GroomBuilder.h"

#include "Hair/HairRod.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <limits>
#include <queue>
#include <span>
#include <thread>
#include <utility>

namespace br::hair {

namespace {

    constexpr float kFloatMax = std::numeric_limits<float>::max();
    constexpr float kPi = 3.14159265358979323846f;

    float DistanceSquared(Float3 a, Float3 b)
    {
        const Float3 d = a - b;
        return Dot(d, d);
    }

    float Component(Float3 v, int axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

    // Uniform in [0, 1), a fixed function of its arguments (splitmix64 finalizer).
    float RandomUnit(std::uint32_t seed, std::uint32_t stream, std::uint32_t index)
    {
        std::uint64_t z = ((static_cast<std::uint64_t>(seed) << 32) | index) + 0x9E3779B97F4A7C15ull * (std::uint64_t{ stream } + 1u);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
        z ^= z >> 31;
        return static_cast<float>(z >> 40) * (1.0f / 16777216.0f);
    }

    // Uniform grid over a point set, for ball queries and nearest-neighbour searches. Roots lie on a surface, so
    // the resolution is chosen for a few points per occupied cell of a 2D sheet.
    class PointGrid {
    public:
        explicit PointGrid(std::span<const Float3> points)
            : m_points(points.begin(), points.end())
        {
            const std::size_t count = m_points.size();
            if (count == 0u) {
                return;
            }
            Float3 lo = m_points[0], hi = m_points[0];
            for (const Float3 point : m_points) {
                lo = Min(lo, point);
                hi = Max(hi, point);
            }
            m_min = lo;
            const Float3 extent = hi - lo;
            const float maxExtent = std::max({ extent.x, extent.y, extent.z });
            const float resolution = std::clamp(std::ceil(0.5f * std::sqrt(static_cast<float>(count))), 1.0f, 128.0f);
            m_cellSize = maxExtent > 0.0f ? maxExtent / resolution : 1.0f;
            for (int axis = 0; axis < 3; ++axis) {
                m_dims[axis] = static_cast<std::uint32_t>(std::min(resolution, std::floor(Component(extent, axis) / m_cellSize))) + 1u;
            }

            // Counting sort of the points by cell.
            const std::size_t cellCount = std::size_t{ m_dims[0] } * m_dims[1] * m_dims[2];
            m_cellStart.assign(cellCount + 1u, 0u);
            std::vector<std::uint32_t> cells(count);
            for (std::size_t i = 0; i < count; ++i) {
                const Float3 point = m_points[i];
                cells[i] = (CellCoord(point.z, 2) * m_dims[1] + CellCoord(point.y, 1)) * m_dims[0] + CellCoord(point.x, 0);
                ++m_cellStart[cells[i] + 1u];
            }
            for (std::size_t cell = 0; cell < cellCount; ++cell) {
                m_cellStart[cell + 1u] += m_cellStart[cell];
            }
            m_cellPoints.resize(count);
            std::vector<std::uint32_t> cursor(m_cellStart.begin(), m_cellStart.end() - 1);
            for (std::size_t i = 0; i < count; ++i) {
                m_cellPoints[cursor[cells[i]]++] = static_cast<std::uint32_t>(i);
            }
        }

        // Calls visit(index, distanceSquared) for every point within `radius` of `center`.
        template <typename Visit>
        void ForEachWithin(Float3 center, float radius, Visit&& visit) const
        {
            const float radiusSquared = radius * radius;
            const auto test = [&](std::uint32_t index) {
                const float distanceSquared = DistanceSquared(m_points[index], center);
                if (distanceSquared <= radiusSquared) {
                    visit(index, distanceSquared);
                }
            };

            std::uint32_t lo[3], hi[3];
            for (int axis = 0; axis < 3; ++axis) {
                lo[axis] = CellCoord(Component(center, axis) - radius, axis);
                hi[axis] = CellCoord(Component(center, axis) + radius, axis);
            }
            const std::size_t cellsInRange = std::size_t{ hi[0] - lo[0] + 1u } * (hi[1] - lo[1] + 1u) * (hi[2] - lo[2] + 1u);
            if (cellsInRange >= m_points.size()) {
                // Walking that many mostly empty cells costs more than testing every point.
                for (std::uint32_t index = 0; index < m_points.size(); ++index) {
                    test(index);
                }
                return;
            }
            for (std::uint32_t z = lo[2]; z <= hi[2]; ++z) {
                for (std::uint32_t y = lo[1]; y <= hi[1]; ++y) {
                    // Cells of one row are consecutive, so the row's points are one run.
                    const std::size_t row = (std::size_t{ z } * m_dims[1] + y) * m_dims[0];
                    for (std::uint32_t i = m_cellStart[row + lo[0]]; i < m_cellStart[row + hi[0] + 1u]; ++i) {
                        test(m_cellPoints[i]);
                    }
                }
            }
        }

        struct Nearest {
            std::uint32_t count = 0u;
            std::uint32_t indices[3] = {};
            float distances[3] = {};
        };

        // The (up to) three points nearest to `center`, nearest first.
        Nearest FindNearest3(Float3 center) const
        {
            const std::uint32_t wanted = static_cast<std::uint32_t>(std::min<std::size_t>(3u, m_points.size()));
            float radius = m_cellSize;
            for (;;) {
                Nearest nearest;
                ForEachWithin(center, radius, [&nearest](std::uint32_t index, float distanceSquared) {
                    std::uint32_t slot = nearest.count;
                    if (slot == 3u) {
                        if (distanceSquared >= nearest.distances[2]) {
                            return;
                        }
                        slot = 2u;
                    } else {
                        ++nearest.count;
                    }
                    for (; slot > 0u && nearest.distances[slot - 1u] > distanceSquared; --slot) {
                        nearest.indices[slot] = nearest.indices[slot - 1u];
                        nearest.distances[slot] = nearest.distances[slot - 1u];
                    }
                    nearest.indices[slot] = index;
                    nearest.distances[slot] = distanceSquared;
                });
                // Every point within the radius was visited, so three hits are the three nearest overall.
                if (nearest.count == wanted) {
                    for (std::uint32_t i = 0; i < nearest.count; ++i) {
                        nearest.distances[i] = std::sqrt(nearest.distances[i]);
                    }
                    return nearest;
                }
                radius *= 2.0f;
            }
        }

    private:
        std::uint32_t CellCoord(float value, int axis) const
        {
            const float cell = std::floor((value - Component(m_min, axis)) / m_cellSize);
            const float last = static_cast<float>(m_dims[axis] - 1u);
            return !(cell > 0.0f) ? 0u : cell >= last ? m_dims[axis] - 1u : static_cast<std::uint32_t>(cell);
        }

        std::vector<Float3> m_points;
        Float3 m_min;
        float m_cellSize = 1.0f;
        std::uint32_t m_dims[3] = { 1u, 1u, 1u };
        std::vector<std::uint32_t> m_cellStart;
        std::vector<std::uint32_t> m_cellPoints;
    };

    // Greedy farthest-point ordering of the roots: each next strand is the one farthest from all strands already
    // ordered, so every prefix covers the roots evenly. Flagged strands are ordered first, among themselves the
    // same way. Returns rank -> source strand.
    //
    // Adding a point can only lower the distance of points closer to it than the current largest distance, so each
    // step updates a ball of that radius; the ball shrinks as the ordering fills in, which keeps the whole thing
    // near O(n log n).
    std::vector<std::uint32_t> RankStrands(std::span<const Float3> roots, std::span<const std::uint8_t> guideFlags)
    {
        const std::uint32_t count = static_cast<std::uint32_t>(roots.size());
        const PointGrid grid(roots);
        std::vector<float> distanceSquared(count, kFloatMax); // to the nearest ordered root

        // Max-heaps on distance with lazily lowered keys; ties go to the lower strand index.
        using Entry = std::pair<float, std::uint32_t>;
        const auto lower = [](const Entry& a, const Entry& b) { return a.first != b.first ? a.first < b.first : a.second > b.second; };
        using Heap = std::priority_queue<Entry, std::vector<Entry>, decltype(lower)>;
        Heap heaps[2] = { Heap(lower), Heap(lower) }; // 0: flagged guides, 1: the rest
        for (std::uint32_t strand = 0; strand < count; ++strand) {
            const bool flagged = !guideFlags.empty() && guideFlags[strand] != 0u;
            heaps[flagged ? 0 : 1].push({ kFloatMax, strand });
        }

        std::vector<std::uint32_t> order;
        order.reserve(count);
        while (order.size() < count) {
            float largest = 0.0f;
            for (Heap& heap : heaps) {
                // Bring the top up to date: a stale key is replaced by the current distance and re-sorted.
                while (!heap.empty() && heap.top().first > distanceSquared[heap.top().second]) {
                    const std::uint32_t strand = heap.top().second;
                    heap.pop();
                    heap.push({ distanceSquared[strand], strand });
                }
                if (!heap.empty()) {
                    largest = std::max(largest, heap.top().first);
                }
            }
            Heap& heap = heaps[0].empty() ? heaps[1] : heaps[0];
            const std::uint32_t strand = heap.top().second;
            heap.pop();
            order.push_back(strand);

            // 1.001 covers the rounding of the square root.
            grid.ForEachWithin(roots[strand], std::sqrt(largest) * 1.001f, [&](std::uint32_t other, float d) {
                distanceSquared[other] = std::min(distanceSquared[other], d);
            });
        }
        return order;
    }

    // Step S4f: a strand's shape, its points at a quarter, half, three quarters and the tip of its length less its root.
    using Shape = std::array<Float3, 4>;
    Shape ShapeOf(const GroomSource& source, std::uint32_t strand)
    {
        std::vector<Float3> points;
        std::vector<float> widths;
        ResampleStrand(source, strand, 2u, points, widths);
        return { points[1] - points[0], points[2] - points[0], points[3] - points[0], points[4] - points[0] };
    }

    float ShapeDistanceSquared(const Shape& a, const Shape& b)
    {
        float sum = 0.0f;
        for (int i = 0; i < 4; ++i) sum += DistanceSquared(a[i], b[i]);
        return 0.25f * sum;
    }

    // Step S4f: `count` strands by farthest-point sampling in (root, weight times shape), from the strand nearest the
    // roots' centre. Returns a flag a strand.
    std::vector<std::uint8_t> SelectGuidesByShape(std::span<const Float3> roots, std::span<const Shape> shapes, std::uint32_t count, float weight)
    {
        const std::size_t n = roots.size();
        std::vector<std::uint8_t> flags(n, 0u);
        std::vector<float> nearest(n, kFloatMax);
        Float3 centre{};
        for (const Float3& r : roots) centre = centre + r;
        centre = centre * (1.0f / static_cast<float>(std::max<std::size_t>(n, 1u)));
        std::size_t pick = 0u;
        for (std::size_t i = 1; i < n; ++i) if (DistanceSquared(roots[i], centre) < DistanceSquared(roots[pick], centre)) pick = i;
        const float w2 = weight * weight;
        for (std::uint32_t k = 0; k < count && k < n; ++k) {
            flags[pick] = 1u;
            std::size_t next = pick;
            float farthest = -1.0f;
            for (std::size_t i = 0; i < n; ++i) {
                const float d = DistanceSquared(roots[i], roots[pick]) + w2 * ShapeDistanceSquared(shapes[i], shapes[pick]);
                nearest[i] = std::min(nearest[i], d);
                if (!flags[i] && nearest[i] > farthest) { farthest = nearest[i]; next = i; }
            }
            pick = next;
        }
        return flags;
    }

    // Splits `strands` in half along the widest feature axis until every part fits a cluster. Appends the end
    // offset of each cluster to `clusterEnds`; `strands` is reordered so clusters are contiguous.
    void SplitIntoClusters(std::span<std::uint32_t> strands,
                           std::uint32_t offset,
                           const std::vector<std::array<float, 6>>& features,
                           std::vector<std::uint32_t>& clusterEnds)
    {
        if (strands.size() <= HAIR_MAX_STRANDS_PER_CLUSTER) {
            clusterEnds.push_back(offset + static_cast<std::uint32_t>(strands.size()));
            return;
        }
        int widestAxis = 0;
        float widest = -1.0f;
        for (int axis = 0; axis < 6; ++axis) {
            float lo = kFloatMax, hi = -kFloatMax;
            for (const std::uint32_t strand : strands) {
                lo = std::min(lo, features[strand][axis]);
                hi = std::max(hi, features[strand][axis]);
            }
            if (hi - lo > widest) {
                widest = hi - lo;
                widestAxis = axis;
            }
        }
        const std::size_t half = strands.size() / 2u;
        std::nth_element(strands.begin(), strands.begin() + half, strands.end(), [&](std::uint32_t a, std::uint32_t b) {
            const float fa = features[a][widestAxis], fb = features[b][widestAxis];
            return fa != fb ? fa < fb : a < b;
        });
        SplitIntoClusters(strands.first(half), offset, features, clusterEnds);
        SplitIntoClusters(strands.subspan(half), offset + static_cast<std::uint32_t>(half), features, clusterEnds);
    }

    // Smallest k with 2^k >= value, at most HAIR_MAX_VERTEX_LEVEL.
    std::uint32_t CeilLog2(float value)
    {
        std::uint32_t k = 0u;
        while (k < HAIR_MAX_VERTEX_LEVEL && static_cast<float>(1u << k) < value) {
            ++k;
        }
        return k;
    }

    // The vertex level one strand asks for: one segment per maxSegmentAngle of turning, but no more segments than
    // the source polyline has.
    std::uint32_t StrandVertexLevel(const GroomSource& source, std::uint32_t strand, float maxSegmentAngle)
    {
        const std::uint32_t begin = source.StrandPointOffset(strand);
        const std::uint32_t pointCount = source.StrandPointCount(strand);
        float turning = 0.0f;
        Float3 previous{};
        bool hasPrevious = false;
        for (std::uint32_t i = 0; i + 1u < pointCount; ++i) {
            const Float3 segment = source.positions[begin + i + 1u] - source.positions[begin + i];
            if (!(Length(segment) > 0.0f)) {
                continue;
            }
            const Float3 direction = Normalize(segment);
            if (hasPrevious) {
                turning += std::acos(std::clamp(Dot(previous, direction), -1.0f, 1.0f));
            }
            previous = direction;
            hasPrevious = true;
        }
        return std::min(CeilLog2(turning / maxSegmentAngle), CeilLog2(static_cast<float>(pointCount - 1u)));
    }

    // Unit direction a strand leaves its root in: the first segment with any length, +Y for a zero-length strand.
    Float3 StrandRootDirection(const GroomSource& source, std::uint32_t strand)
    {
        const std::uint32_t begin = source.StrandPointOffset(strand);
        for (std::uint32_t i = 1; i < source.StrandPointCount(strand); ++i) {
            const Float3 direction = Normalize(source.positions[begin + i] - source.positions[begin]);
            if (Dot(direction, direction) > 0.0f) {
                return direction;
            }
        }
        return { 0.0f, 1.0f, 0.0f };
    }

    // Keeps the four largest of the triangle's barycentric-weighted vertex influences.
    void InterpolateSkin(const ScalpMesh& scalp, std::uint32_t triangle, float u, float v, HairRootBinding& binding)
    {
        const float barycentrics[3] = { 1.0f - u - v, u, v };
        std::uint32_t joints[12];
        float weights[12];
        std::uint32_t count = 0u;
        for (std::uint32_t corner = 0; corner < 3u; ++corner) {
            const std::uint32_t vertex = scalp.indices[triangle * 3u + corner];
            for (std::uint32_t slot = 0; slot < 4u; ++slot) {
                const float weight = scalp.weights[vertex][slot] * barycentrics[corner];
                if (!(weight > 0.0f)) {
                    continue;
                }
                const std::uint32_t joint = scalp.joints[vertex][slot];
                std::uint32_t entry = 0u;
                while (entry < count && joints[entry] != joint) {
                    ++entry;
                }
                if (entry == count) {
                    joints[count] = joint;
                    weights[count++] = 0.0f;
                }
                weights[entry] += weight;
            }
        }
        float total = 0.0f;
        for (std::uint32_t slot = 0; slot < 4u && count > 0u; ++slot) {
            const std::uint32_t best = static_cast<std::uint32_t>(std::max_element(weights, weights + count) - weights);
            if (!(weights[best] > 0.0f)) {
                break;
            }
            binding.joints[slot] = joints[best];
            binding.weights[slot] = weights[best];
            total += weights[best];
            weights[best] = 0.0f;
        }
        if (!(total > 0.0f)) {
            binding.joints[0] = 0u;
            binding.weights[0] = 1.0f;
            return;
        }
        for (float& weight : binding.weights) {
            weight /= total;
        }
    }

    // Per-triangle bounding spheres, so the nearest-triangle scan can skip most triangles with one comparison.
    struct ScalpTriangleBounds {
        std::vector<Float3> centers;
        std::vector<float> radii;

        explicit ScalpTriangleBounds(const ScalpMesh& scalp)
        {
            const std::size_t triangleCount = scalp.indices.size() / 3u;
            centers.resize(triangleCount);
            radii.resize(triangleCount);
            for (std::size_t triangle = 0; triangle < triangleCount; ++triangle) {
                const Float3 a = scalp.positions[scalp.indices[triangle * 3u]];
                const Float3 b = scalp.positions[scalp.indices[triangle * 3u + 1u]];
                const Float3 c = scalp.positions[scalp.indices[triangle * 3u + 2u]];
                const Float3 center = (a + b + c) * (1.0f / 3.0f);
                centers[triangle] = center;
                radii[triangle] = std::sqrt(std::max({ DistanceSquared(a, center), DistanceSquared(b, center), DistanceSquared(c, center) }));
            }
        }
    };

    void BindRootToScalp(const ScalpMesh& scalp, const ScalpTriangleBounds& bounds, Float3 root, Float3 strandDirection, HairRootBinding& binding)
    {
        float bestDistanceSquared = kFloatMax;
        float bestDistance = kFloatMax;
        std::uint32_t bestTriangle = 0u;
        float bestU = 0.0f, bestV = 0.0f;
        for (std::uint32_t triangle = 0; triangle < bounds.centers.size(); ++triangle) {
            // No point of the triangle is nearer than its bounding sphere.
            const float reach = bestDistance + bounds.radii[triangle];
            if (DistanceSquared(root, bounds.centers[triangle]) >= reach * reach) {
                continue;
            }
            float u, v;
            const Float3 closest = ClosestPointOnTriangle(root, scalp.positions[scalp.indices[triangle * 3u]],
                                                          scalp.positions[scalp.indices[triangle * 3u + 1u]],
                                                          scalp.positions[scalp.indices[triangle * 3u + 2u]], u, v);
            const float distanceSquared = DistanceSquared(root, closest);
            if (distanceSquared < bestDistanceSquared) {
                bestDistanceSquared = distanceSquared;
                bestDistance = std::sqrt(distanceSquared);
                bestTriangle = triangle;
                bestU = u;
                bestV = v;
            }
        }

        binding.triangleIndex = bestTriangle;
        binding.barycentricU = bestU;
        binding.barycentricV = bestV;
        InterpolateSkin(scalp, bestTriangle, bestU, bestV, binding);

        const Float3 a = scalp.positions[scalp.indices[bestTriangle * 3u]];
        const Float3 edge = scalp.positions[scalp.indices[bestTriangle * 3u + 1u]] - a;
        Float3 normal = Normalize(Cross(edge, scalp.positions[scalp.indices[bestTriangle * 3u + 2u]] - a));
        Float3 tangent = Normalize(edge - normal * Dot(edge, normal));
        if (!(Dot(normal, normal) > 0.0f) || !(Dot(tangent, tangent) > 0.0f)) {
            // Zero-area triangle: fall back to the frame a scalp-less root gets.
            Float3 bitangent;
            normal = strandDirection;
            BuildTangentFrame(normal, tangent, bitangent);
        }
        binding.restNormal = normal;
        binding.restTangent = tangent;
    }

    // Position on a resampled strand at parameter t in [0,1], by vertex index.
    Float3 SampleStrand(std::span<const Float3> strandPoints, float t)
    {
        const float scaled = t * static_cast<float>(strandPoints.size() - 1u);
        const std::size_t index = std::min(static_cast<std::size_t>(scaled), strandPoints.size() - 2u);
        return Lerp(strandPoints[index], strandPoints[index + 1u], scaled - static_cast<float>(index));
    }

    // Centreline through the strand means at evenly spaced parameters, and at each control point the 2D PCA of the
    // strands' offsets in the plane across the centreline.
    HairClusterAggregate BuildAggregate(std::span<const Float3> clusterPoints, std::uint32_t strandCount, std::uint32_t pointsPerStrand)
    {
        HairClusterAggregate aggregate{};
        aggregate.strandCount = strandCount;

        constexpr std::uint32_t kControlPoints = HAIR_AGGREGATE_CONTROL_POINT_COUNT;
        std::vector<Float3> samples(std::size_t{ strandCount } * kControlPoints);
        for (std::uint32_t control = 0; control < kControlPoints; ++control) {
            const float t = static_cast<float>(control) / static_cast<float>(kControlPoints - 1u);
            double sum[3] = {};
            for (std::uint32_t strand = 0; strand < strandCount; ++strand) {
                const Float3 sample = SampleStrand(clusterPoints.subspan(std::size_t{ strand } * pointsPerStrand, pointsPerStrand), t);
                samples[std::size_t{ strand } * kControlPoints + control] = sample;
                sum[0] += sample.x;
                sum[1] += sample.y;
                sum[2] += sample.z;
            }
            aggregate.controlPoints[control].position = { static_cast<float>(sum[0] / strandCount), static_cast<float>(sum[1] / strandCount),
                                                          static_cast<float>(sum[2] / strandCount) };
        }

        double areaSum = 0.0;
        for (std::uint32_t control = 0; control < kControlPoints; ++control) {
            HairAggregateControlPoint& point = aggregate.controlPoints[control];
            const Float3 next = aggregate.controlPoints[std::min(control + 1u, kControlPoints - 1u)].position;
            const Float3 previous = aggregate.controlPoints[control == 0u ? 0u : control - 1u].position;
            Float3 direction = Normalize(next - previous);
            if (!(Dot(direction, direction) > 0.0f)) {
                direction = { 0.0f, 1.0f, 0.0f };
            }
            Float3 planeU, planeV;
            BuildTangentFrame(direction, planeU, planeV);

            double uu = 0.0, uv = 0.0, vv = 0.0;
            for (std::uint32_t strand = 0; strand < strandCount; ++strand) {
                const Float3 offset = samples[std::size_t{ strand } * kControlPoints + control] - point.position;
                const double u = Dot(offset, planeU), v = Dot(offset, planeV);
                uu += u * u;
                uv += u * v;
                vv += v * v;
            }
            uu /= strandCount;
            uv /= strandCount;
            vv /= strandCount;

            // Eigen-decomposition of the 2x2 covariance. Two standard deviations is the radius of a uniformly
            // filled disc with that variance.
            const double mean = 0.5 * (uu + vv);
            const double spread = std::sqrt(0.25 * (uu - vv) * (uu - vv) + uv * uv);
            const float semiMajor = 2.0f * static_cast<float>(std::sqrt(std::max(0.0, mean + spread)));
            const float semiMinor = 2.0f * static_cast<float>(std::sqrt(std::max(0.0, mean - spread)));
            const float angle = 0.5f * static_cast<float>(std::atan2(2.0 * uv, uu - vv));
            const float c = std::cos(angle), s = std::sin(angle);
            point.axisMajor = (planeU * c + planeV * s) * semiMajor;
            point.axisMinor = (planeV * c - planeU * s) * semiMinor;
            areaSum += static_cast<double>(kPi) * semiMajor * semiMinor;
        }
        const double meanArea = areaSum / kControlPoints;
        aggregate.density = meanArea > 0.0 ? static_cast<float>(strandCount / meanArea) : 0.0f;
        return aggregate;
    }

    std::uint32_t QuantizeUnorm16(float value)
    {
        return static_cast<std::uint32_t>(std::clamp(value, 0.0f, 65535.0f) + 0.5f);
    }

    std::string CheckInputs(const GroomSource& source, const ScalpMesh* scalp, const GroomBuildSettings& settings)
    {
        if (std::string problem = ValidateGroomSource(source); !problem.empty()) {
            return problem;
        }
        if (source.StrandCount() == 0u) {
            return "groom has no strands";
        }
        for (std::size_t point = 0; point < source.positions.size(); ++point) {
            const Float3 position = source.positions[point];
            if (!std::isfinite(position.x) || !std::isfinite(position.y) || !std::isfinite(position.z) || !std::isfinite(source.widths[point])) {
                return "point " + std::to_string(point) + " has a non-finite position or width";
            }
        }
        if (settings.minVertexLevel > settings.maxVertexLevel || settings.maxVertexLevel > HAIR_MAX_VERTEX_LEVEL) {
            return "vertex levels must satisfy min <= max <= " + std::to_string(HAIR_MAX_VERTEX_LEVEL);
        }
        if (!(settings.maxSegmentAngleRadians > 0.0f)) {
            return "maxSegmentAngleRadians must be positive";
        }
        if (settings.maxGuideCount == 0u || settings.guideLevelBase == 0u) {
            return "maxGuideCount and guideLevelBase must be at least 1";
        }
        if (scalp != nullptr) {
            if (scalp->indices.empty() || scalp->indices.size() % 3u != 0u) {
                return "scalp mesh indices are not a triangle list";
            }
            if (scalp->joints.size() != scalp->positions.size() || scalp->weights.size() != scalp->positions.size()) {
                return "scalp mesh needs joints and weights for every vertex";
            }
            for (const std::uint32_t index : scalp->indices) {
                if (index >= scalp->positions.size()) {
                    return "scalp mesh index is out of range";
                }
            }
        }
        return {};
    }

} // namespace

void ResampleGuide(const GroomSource& source, std::uint32_t strand, const GroomBuildSettings& settings, std::vector<Float3>& positions)
{
    const std::uint32_t begin = source.StrandPointOffset(strand);
    const std::uint32_t count = source.StrandPointCount(strand);
    std::vector<Float3> smooth(source.positions.begin() + begin, source.positions.begin() + begin + count);
    // Laplacian passes, the root, its first point (the direction it leaves the scalp) and the tip held.
    std::vector<Float3> next = smooth;
    for (std::uint32_t pass = 0; pass < settings.guideSmoothing && count > 3u; ++pass) {
        for (std::uint32_t i = 2; i + 1u < count; ++i) next[i] = smooth[i] + ((smooth[i - 1u] + smooth[i + 1u]) * 0.5f - smooth[i]) * 0.5f;
        smooth.swap(next);
        next = smooth;
    }
    // Turns of the smoothed strand.
    double turning = 0.0;
    Float3 previous{};
    bool hasPrevious = false;
    for (std::uint32_t i = 0; i + 1u < count; ++i) {
        const Float3 segment = smooth[i + 1u] - smooth[i];
        const float l = Length(segment);
        if (!(l > 0.0f)) continue;
        const Float3 direction = segment * (1.0f / l);
        if (hasPrevious) turning += std::acos(std::clamp(Dot(previous, direction), -1.0f, 1.0f));
        previous = direction;
        hasPrevious = true;
    }
    const double turns = turning / (2.0 * 3.14159265358979);
    const std::uint32_t segments = std::clamp(static_cast<std::uint32_t>(std::ceil(turns * settings.guideSegmentsPerTurn)),
        std::max(settings.guideMinSegments, 2u), static_cast<std::uint32_t>(HAIR_MAX_GUIDE_SEGMENTS));
    // Step S5 item 0: a strand with no more segments than that is its own guide, as authored.
    if (segments + 1u >= count) {
        positions.assign(source.positions.begin() + begin, source.positions.begin() + begin + count);
        return;
    }
    // Otherwise the points nearest equal arc lengths, one point at most each and room left for the rest, of the smoothed
    // strand for a curl (the smoothing draws a curl's guide toward its centre line), of the source for a strand that turns
    // less than once. Step S5 item 0: the smoothing shrank hair laid on the convex scalp or shoulder into it, and points
    // on a source's chords (the earlier interpolation) lay inside the surface the strand was laid on; such guides started
    // in contact and settled at release (combed, shoulder).
    const std::vector<Float3> sourcePoints(source.positions.begin() + begin, source.positions.begin() + begin + count);
    const std::vector<Float3>& placed = turns < 1.0 ? sourcePoints : smooth;
    std::vector<double> arc(count, 0.0);
    for (std::uint32_t i = 1; i < count; ++i) arc[i] = arc[i - 1u] + Length(placed[i] - placed[i - 1u]);
    positions.resize(segments + 1u);
    positions.front() = placed.front();
    positions.back() = placed.back();
    std::uint32_t at = 0u;
    for (std::uint32_t i = 1; i < segments; ++i) {
        const double target = arc.back() * i / segments;
        const std::uint32_t last = count - 1u - (segments - i); // leaves a point for each of the later ones
        std::uint32_t k = at + 1u;
        while (k < last && std::abs(arc[k + 1u] - target) <= std::abs(arc[k] - target)) ++k;
        positions[i] = placed[k];
        at = k;
    }
}

std::vector<float> GuideFibreLengths(const BuiltGroom& groom)
{
    std::vector<double> perGuide(groom.GuideCount(), 0.0);
    for (const HairStrandRecord& strand : groom.strands) {
        const HairClusterHeader& cluster = groom.clusters[strand.clusterIndex];
        const std::uint32_t count = HairStrandPointCount(cluster.vertexLevel);
        double length = 0.0;
        Float3 previous = DecodeHairPointPosition(cluster, groom.points[strand.pointOffset]);
        for (std::uint32_t i = 1u; i < count; ++i) {
            const Float3 point = DecodeHairPointPosition(cluster, groom.points[strand.pointOffset + i]);
            length += Length(point - previous);
            previous = point;
        }
        for (std::uint32_t k = 0u; k < 3u; ++k) {
            if (strand.guideIndices[k] < perGuide.size()) perGuide[strand.guideIndices[k]] += strand.guideWeights[k] * length;
        }
    }
    std::vector<float> rows(groom.guideRestPoints.size(), 0.0f);
    std::uint32_t offset = 0u;
    for (std::uint32_t rank = 0u; rank < groom.GuideCount(); ++rank) {
        struct { std::uint32_t offset, count; } range{ offset, groom.guidePointCounts[rank] };
        offset += range.count;
        double guideLength = 0.0;
        for (std::uint32_t i = 1u; i < range.count; ++i) {
            guideLength += Length(groom.guideRestPoints[range.offset + i] - groom.guideRestPoints[range.offset + i - 1u]);
        }
        for (std::uint32_t i = 0u; i < range.count && guideLength > 0.0; ++i) {
            double around = 0.0;
            if (i > 0u) around += 0.5 * Length(groom.guideRestPoints[range.offset + i] - groom.guideRestPoints[range.offset + i - 1u]);
            if (i + 1u < range.count) around += 0.5 * Length(groom.guideRestPoints[range.offset + i + 1u] - groom.guideRestPoints[range.offset + i]);
            // Step S6: a guide of thicker fibres brings more mass (HairGuideRodRest::mass, its fibres' radius squared).
            const std::size_t row = range.offset + i;
            const double mass = row < groom.guideRodRest.size() && groom.guideRodRest[row].mass > 0.0f ? groom.guideRodRest[row].mass : 1.0;
            rows[row] = static_cast<float>(perGuide[rank] * around / guideLength * mass);
        }
    }
    return rows;
}

std::vector<float> GuideFibreAlignments(const BuiltGroom& groom)
{
    const std::uint32_t guideCount = groom.GuideCount();
    std::vector<std::uint32_t> offsets(guideCount + 1u, 0u);
    for (std::uint32_t rank = 0u; rank < guideCount; ++rank) offsets[rank + 1u] = offsets[rank] + groom.guidePointCounts[rank];
    const std::size_t rowCount = groom.guideRestPoints.size();
    std::vector<double> parameter(rowCount, 0.0);
    std::vector<Float3> tangent(rowCount);
    for (std::uint32_t rank = 0u; rank < guideCount; ++rank) {
        const std::uint32_t o = offsets[rank], n = groom.guidePointCounts[rank];
        if (n < 2u || o + n > rowCount) continue;
        for (std::uint32_t i = 1u; i < n; ++i) parameter[o + i] = parameter[o + i - 1u] + Length(groom.guideRestPoints[o + i] - groom.guideRestPoints[o + i - 1u]);
        const double total = parameter[o + n - 1u];
        for (std::uint32_t i = 0u; i < n; ++i) {
            if (total > 0.0) parameter[o + i] /= total;
            tangent[o + i] = Normalize(i == 0u ? groom.guideRestPoints[o + 1u] - groom.guideRestPoints[o] : groom.guideRestPoints[o + i] - groom.guideRestPoints[o + i - 1u]);
        }
    }
    std::vector<double> sum(rowCount, 0.0), weight(rowCount, 0.0);
    std::vector<Float3> points;
    for (const HairStrandRecord& strand : groom.strands) {
        const HairClusterHeader& cluster = groom.clusters[strand.clusterIndex];
        const std::uint32_t count = HairStrandPointCount(cluster.vertexLevel);
        points.resize(count);
        double total = 0.0;
        for (std::uint32_t i = 0u; i < count; ++i) {
            points[i] = DecodeHairPointPosition(cluster, groom.points[strand.pointOffset + i]);
            if (i > 0u) total += Length(points[i] - points[i - 1u]);
        }
        if (!(total > 0.0)) continue;
        // Each bound guide's row nearest the segment's curve parameter, walked forward with it.
        std::uint32_t row[3] = { 0u, 0u, 0u };
        bool bound[3] = { false, false, false };
        for (std::uint32_t k = 0u; k < 3u; ++k) {
            const std::uint32_t rank = strand.guideIndices[k];
            bound[k] = rank < guideCount && strand.guideWeights[k] > 0.0f && groom.guidePointCounts[rank] >= 2u && offsets[rank + 1u] <= rowCount;
            if (bound[k]) row[k] = offsets[rank];
        }
        double arc = 0.0;
        for (std::uint32_t i = 1u; i < count; ++i) {
            const Float3 d = points[i] - points[i - 1u];
            const double length = Length(d);
            const double s = (arc + 0.5 * length) / total;
            arc += length;
            if (!(length > 0.0)) continue;
            Float3 interpolated{};
            for (std::uint32_t k = 0u; k < 3u; ++k) {
                if (!bound[k]) continue;
                const std::uint32_t last = offsets[strand.guideIndices[k] + 1u] - 1u;
                while (row[k] < last && std::abs(parameter[row[k] + 1u] - s) <= std::abs(parameter[row[k]] - s)) ++row[k];
                interpolated = interpolated + tangent[row[k]] * strand.guideWeights[k];
            }
            interpolated = Normalize(interpolated);
            const double c = Dot(d, interpolated) / length;
            for (std::uint32_t k = 0u; k < 3u; ++k) {
                if (!bound[k]) continue;
                sum[row[k]] += strand.guideWeights[k] * length * c * c;
                weight[row[k]] += strand.guideWeights[k] * length;
            }
        }
    }
    std::vector<float> rows(rowCount, 1.0f);
    for (std::size_t i = 0; i < rowCount; ++i) {
        if (weight[i] > 0.0) rows[i] = static_cast<float>(std::clamp(sum[i] / weight[i], 0.0, 1.0));
    }
    return rows;
}

std::vector<float> GuideContactRadii(const BuiltGroom& groom)
{
    const std::uint32_t guideCount = groom.GuideCount();
    std::vector<std::uint32_t> offsets(guideCount + 1u, 0u);
    for (std::uint32_t rank = 0u; rank < guideCount; ++rank) offsets[rank + 1u] = offsets[rank] + groom.guidePointCounts[rank];
    // Each guide's points by share of its arc.
    std::vector<double> share(groom.guideRestPoints.size(), 0.0);
    for (std::uint32_t rank = 0u; rank < guideCount; ++rank) {
        const std::uint32_t o = offsets[rank], n = groom.guidePointCounts[rank];
        if (n < 2u || o + n > share.size()) continue;
        for (std::uint32_t i = 1u; i < n; ++i) share[o + i] = share[o + i - 1u] + Length(groom.guideRestPoints[o + i] - groom.guideRestPoints[o + i - 1u]);
        for (std::uint32_t i = 0u; i < n && share[o + n - 1u] > 0.0; ++i) share[o + i] /= share[o + n - 1u];
    }
    const auto guideAt = [&](std::uint32_t rank, double u) {
        const std::uint32_t o = offsets[rank], n = groom.guidePointCounts[rank];
        std::uint32_t i = 1u;
        while (i + 1u < n && share[o + i] < u) ++i;
        const double span = share[o + i] - share[o + i - 1u];
        const float t = span > 0.0 ? static_cast<float>(std::clamp((u - share[o + i - 1u]) / span, 0.0, 1.0)) : 0.0f;
        return groom.guideRestPoints[o + i - 1u] + (groom.guideRestPoints[o + i] - groom.guideRestPoints[o + i - 1u]) * t;
    };
    std::vector<double> sum(guideCount, 0.0), weight(guideCount, 0.0);
    std::vector<Float3> points;
    std::vector<double> arc;
    for (const HairStrandRecord& strand : groom.strands) {
        const HairClusterHeader& cluster = groom.clusters[strand.clusterIndex];
        const std::uint32_t count = HairStrandPointCount(cluster.vertexLevel);
        points.resize(count);
        arc.assign(count, 0.0);
        for (std::uint32_t i = 0u; i < count; ++i) {
            points[i] = DecodeHairPointPosition(cluster, groom.points[strand.pointOffset + i]);
            if (i > 0u) arc[i] = arc[i - 1u] + Length(points[i] - points[i - 1u]);
        }
        if (count < 2u || !(arc.back() > 0.0)) continue;
        for (const double u : { 0.25, 0.5, 0.75 }) {
            std::uint32_t i = 1u;
            while (i + 1u < count && arc[i] < u * arc.back()) ++i;
            const double span = arc[i] - arc[i - 1u];
            const float t = span > 0.0 ? static_cast<float>(std::clamp((u * arc.back() - arc[i - 1u]) / span, 0.0, 1.0)) : 0.0f;
            const Float3 p = points[i - 1u] + (points[i] - points[i - 1u]) * t;
            for (std::uint32_t k = 0u; k < 3u; ++k) {
                const std::uint32_t rank = strand.guideIndices[k];
                if (rank >= guideCount || !(strand.guideWeights[k] > 0.0f) || groom.guidePointCounts[rank] < 2u) continue;
                const Float3 d = p - guideAt(rank, u);
                sum[rank] += strand.guideWeights[k] * Dot(d, d);
                weight[rank] += strand.guideWeights[k];
            }
        }
    }
    std::vector<float> radii(guideCount, 0.0f);
    for (std::uint32_t rank = 0u; rank < guideCount; ++rank) {
        if (weight[rank] > 0.0) radii[rank] = static_cast<float>(std::sqrt(sum[rank] / weight[rank]));
    }
    return radii;
}

GroomExposure GroomDragExposure(const BuiltGroom& groom, float fibreDiameter, float lockRadius, float metresPerUnit, std::uint32_t strandStride)
{
    const auto start = std::chrono::steady_clock::now();
    GroomExposure result;
    const std::uint32_t guideCount = groom.GuideCount();
    result.guideExposure.assign(guideCount, 1.0f);
    if (!(fibreDiameter > 0.0f) || !(lockRadius > 0.0f) || !(metresPerUnit > 0.0f) || groom.strands.empty()) return result;
    strandStride = (std::max)(strandStride, 1u);
    // Every drawn segment in metres: start, direction times length, strand.
    struct Segment {
        Float3 start;
        Float3 delta;
        std::uint32_t strand;
    };
    std::vector<Segment> segments;
    std::vector<std::uint32_t> firstSegment(groom.strands.size() + 1u, 0u);
    float longest = 0.0f;
    for (std::size_t s = 0; s < groom.strands.size(); ++s) {
        const HairStrandRecord& strand = groom.strands[s];
        const HairClusterHeader& cluster = groom.clusters[strand.clusterIndex];
        const std::uint32_t count = HairStrandPointCount(cluster.vertexLevel);
        firstSegment[s] = static_cast<std::uint32_t>(segments.size());
        Float3 previous = DecodeHairPointPosition(cluster, groom.points[strand.pointOffset]) * metresPerUnit;
        for (std::uint32_t i = 1u; i < count; ++i) {
            const Float3 next = DecodeHairPointPosition(cluster, groom.points[strand.pointOffset + i]) * metresPerUnit;
            segments.push_back({ previous, next - previous, static_cast<std::uint32_t>(s) });
            longest = (std::max)(longest, Length(next - previous));
            previous = next;
        }
    }
    firstSegment[groom.strands.size()] = static_cast<std::uint32_t>(segments.size());
    if (segments.empty()) return result;
    // A grid of the segments' middles, cells as wide as the reach of a query (the disk and half the longest segment), sorted
    // by cell key.
    const float cell = lockRadius + 0.5f * longest;
    Float3 lo = segments[0].start;
    for (const Segment& segment : segments) {
        const Float3 m = segment.start + segment.delta * 0.5f;
        lo = Float3{ (std::min)(lo.x, m.x), (std::min)(lo.y, m.y), (std::min)(lo.z, m.z) };
    }
    auto cellOf = [&](Float3 p) {
        return std::array<std::int64_t, 3>{ static_cast<std::int64_t>(std::floor((p.x - lo.x) / cell)), static_cast<std::int64_t>(std::floor((p.y - lo.y) / cell)),
            static_cast<std::int64_t>(std::floor((p.z - lo.z) / cell)) };
    };
    auto keyOf = [](std::int64_t x, std::int64_t y, std::int64_t z) {
        return (static_cast<std::uint64_t>(x + 1) << 42u) | (static_cast<std::uint64_t>(y + 1) << 21u) | static_cast<std::uint64_t>(z + 1);
    };
    std::vector<std::pair<std::uint64_t, std::uint32_t>> keyed(segments.size());
    for (std::size_t i = 0; i < segments.size(); ++i) {
        const auto c = cellOf(segments[i].start + segments[i].delta * 0.5f);
        keyed[i] = { keyOf(c[0], c[1], c[2]), static_cast<std::uint32_t>(i) };
    }
    std::sort(keyed.begin(), keyed.end());

    // The samples split over threads by strand (each its own sums, merged in thread order).
    struct Partial {
        std::vector<double> sum, weight;
        std::vector<float> silhouettes, counts;
        double total = 0.0;
        std::uint32_t samples = 0u;
    };
    const std::size_t sampled = (groom.strands.size() + strandStride - 1u) / strandStride;
    const unsigned threadCount = static_cast<unsigned>((std::max<std::size_t>)(1u, (std::min<std::size_t>)({ static_cast<std::size_t>(std::thread::hardware_concurrency()), std::size_t{ 32u }, sampled / 64u + 1u })));
    std::vector<Partial> partials(threadCount);
    auto work = [&](unsigned thread) {
        Partial& part = partials[thread];
        part.sum.assign(guideCount, 0.0);
        part.weight.assign(guideCount, 0.0);
        struct Crossing {
            std::uint32_t strand;
            float distance;
            Float3 centre; // in the disk, from its middle
        };
        std::vector<Crossing> crossing;
        std::vector<float> projected;
        std::vector<Float3> kept;
        const std::size_t from = sampled * thread / threadCount, to = sampled * (thread + 1u) / threadCount;
        for (std::size_t sample = from; sample < to; ++sample) {
            const std::size_t s = sample * strandStride;
            const std::uint32_t first = firstSegment[s], segmentCount = firstSegment[s + 1u] - first;
            if (segmentCount == 0u) continue;
            for (const float fraction : { 0.25f, 0.5f, 0.75f }) {
                const Segment& own = segments[first + (std::min)(static_cast<std::uint32_t>(fraction * static_cast<float>(segmentCount)), segmentCount - 1u)];
                const float ownLength = Length(own.delta);
                if (!(ownLength > 1.0e-9f)) continue;
                const Float3 normal = own.delta * (1.0f / ownLength);
                const Float3 middle = own.start + own.delta * 0.5f;
                crossing.clear();
                const auto c = cellOf(middle);
                for (std::int64_t dz = -1; dz <= 1; ++dz) {
                    for (std::int64_t dy = -1; dy <= 1; ++dy) {
                        for (std::int64_t dx = -1; dx <= 1; ++dx) {
                            if (c[0] + dx < -1 || c[1] + dy < -1 || c[2] + dz < -1) continue;
                            const std::uint64_t key = keyOf(c[0] + dx, c[1] + dy, c[2] + dz);
                            auto it = std::lower_bound(keyed.begin(), keyed.end(), std::make_pair(key, 0u));
                            for (; it != keyed.end() && it->first == key; ++it) {
                                const Segment& other = segments[it->second];
                                const float along = Dot(other.delta, normal);
                                if (!(std::fabs(along) > 0.8f * Length(other.delta))) continue; // within 37 degrees of the strand
                                const Float3 relative = other.start - middle;
                                const float t = -Dot(relative, normal) / along;
                                if (t < 0.0f || t > 1.0f) continue;
                                const float distance = Length(relative + other.delta * t);
                                if (distance > lockRadius) continue;
                                crossing.push_back({ other.strand, distance, relative + other.delta * t });
                            }
                        }
                    }
                }
                // Each strand once (the nearest crossing, if one winds through the disk twice).
                std::sort(crossing.begin(), crossing.end(), [](const Crossing& a, const Crossing& b) {
                    return a.strand != b.strand ? a.strand < b.strand : a.distance < b.distance;
                });
                kept.clear();
                for (std::size_t k = 0; k < crossing.size(); ++k) {
                    if (k > 0 && crossing[k].strand == crossing[k - 1].strand) continue;
                    kept.push_back(crossing[k].centre);
                }
                if (kept.empty()) kept.push_back(Float3{}); // the sampled fibre itself (always within the disk)
                // Two broadside views across the strand.
                const Float3 seed = std::fabs(normal.x) <= std::fabs(normal.y) && std::fabs(normal.x) <= std::fabs(normal.z) ? Float3{ 1, 0, 0 }
                    : (std::fabs(normal.y) <= std::fabs(normal.z) ? Float3{ 0, 1, 0 } : Float3{ 0, 0, 1 });
                const Float3 axisA = Normalize(Cross(seed, normal));
                const Float3 axisB = Cross(normal, axisA);
                float exposure = 0.0f;
                for (const Float3 axis : { axisA, axisB }) {
                    projected.clear();
                    for (const Float3& centre : kept) projected.push_back(Dot(centre, axis));
                    std::sort(projected.begin(), projected.end());
                    float covered = fibreDiameter;
                    for (std::size_t k = 1; k < projected.size(); ++k) covered += (std::min)(projected[k] - projected[k - 1], fibreDiameter);
                    const float silhouette = covered / (fibreDiameter * static_cast<float>(projected.size()));
                    part.silhouettes.push_back(silhouette);
                    exposure += 0.5f * silhouette;
                }
                part.counts.push_back(static_cast<float>(kept.size()));
                part.total += exposure;
                ++part.samples;
                const HairStrandRecord& strand = groom.strands[s];
                for (std::uint32_t k = 0u; k < 3u; ++k) {
                    const std::uint32_t rank = strand.guideIndices[k];
                    if (rank >= guideCount || !(strand.guideWeights[k] > 0.0f)) continue;
                    part.sum[rank] += strand.guideWeights[k] * exposure;
                    part.weight[rank] += strand.guideWeights[k];
                }
            }
        }
    };
    {
        std::vector<std::thread> threads;
        for (unsigned thread = 1u; thread < threadCount; ++thread) threads.emplace_back(work, thread);
        work(0u);
        for (std::thread& thread : threads) thread.join();
    }
    std::vector<double> sum(guideCount, 0.0), weight(guideCount, 0.0);
    std::vector<float> silhouettes, counts;
    double total = 0.0;
    for (const Partial& part : partials) {
        for (std::uint32_t rank = 0u; rank < guideCount; ++rank) {
            sum[rank] += part.sum[rank];
            weight[rank] += part.weight[rank];
        }
        silhouettes.insert(silhouettes.end(), part.silhouettes.begin(), part.silhouettes.end());
        counts.insert(counts.end(), part.counts.begin(), part.counts.end());
        total += part.total;
        result.samples += part.samples;
    }
    if (result.samples == 0u) return result;
    result.mean = static_cast<float>(total / static_cast<double>(result.samples));
    for (std::uint32_t rank = 0u; rank < guideCount; ++rank) {
        result.guideExposure[rank] = weight[rank] > 0.0 ? static_cast<float>(sum[rank] / weight[rank]) : result.mean;
    }
    auto percentile = [](std::vector<float>& values, float p) {
        const std::size_t at = static_cast<std::size_t>(p * static_cast<float>(values.size() - 1u) + 0.5f);
        std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(at), values.end());
        return values[at];
    };
    result.silhouetteP10 = percentile(silhouettes, 0.1f);
    result.silhouetteP50 = percentile(silhouettes, 0.5f);
    result.silhouetteP90 = percentile(silhouettes, 0.9f);
    result.countP10 = percentile(counts, 0.1f);
    result.countP50 = percentile(counts, 0.5f);
    result.countP90 = percentile(counts, 0.9f);
    result.countMax = *std::max_element(counts.begin(), counts.end());
    result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    return result;
}

void ResampleStrand(const GroomSource& source,
                    std::uint32_t strand,
                    std::uint32_t vertexLevel,
                    std::vector<Float3>& positions,
                    std::vector<float>& widths)
{
    const std::uint32_t begin = source.StrandPointOffset(strand);
    const std::uint32_t sourceCount = source.StrandPointCount(strand);
    const std::uint32_t segmentCount = 1u << vertexLevel;
    positions.resize(segmentCount + 1u);
    widths.resize(segmentCount + 1u);

    double totalLength = 0.0;
    for (std::uint32_t i = 0; i + 1u < sourceCount; ++i) {
        totalLength += Length(source.positions[begin + i + 1u] - source.positions[begin + i]);
    }

    // Walk the source polyline once; `segment` is the source segment holding the current target arc length.
    std::uint32_t segment = 0u;
    double segmentStart = 0.0;
    double segmentLength = Length(source.positions[begin + 1u] - source.positions[begin]);
    for (std::uint32_t i = 1; i < segmentCount; ++i) {
        const double target = totalLength * i / segmentCount;
        while (segment + 2u < sourceCount && segmentStart + segmentLength < target) {
            segmentStart += segmentLength;
            ++segment;
            segmentLength = Length(source.positions[begin + segment + 1u] - source.positions[begin + segment]);
        }
        const float t = segmentLength > 0.0 ? static_cast<float>(std::clamp((target - segmentStart) / segmentLength, 0.0, 1.0)) : 0.0f;
        positions[i] = Lerp(source.positions[begin + segment], source.positions[begin + segment + 1u], t);
        widths[i] = source.widths[begin + segment] + (source.widths[begin + segment + 1u] - source.widths[begin + segment]) * t;
    }
    positions.front() = source.positions[begin];
    widths.front() = source.widths[begin];
    positions.back() = source.positions[begin + sourceCount - 1u];
    widths.back() = source.widths[begin + sourceCount - 1u];
}

namespace {

// Step S7 (the rig): arc lengths along a polyline.
std::vector<double> ArcLengths(std::span<const Float3> points)
{
    std::vector<double> arc(points.size(), 0.0);
    for (std::size_t i = 1; i < points.size(); ++i) arc[i] = arc[i - 1u] + Length(points[i] - points[i - 1u]);
    return arc;
}

Float3 PointAtArc(std::span<const Float3> points, std::span<const double> arc, double s)
{
    if (s <= 0.0) return points.front();
    for (std::size_t i = 1; i < points.size(); ++i) {
        if (arc[i] >= s) {
            const double l = arc[i] - arc[i - 1u];
            return Lerp(points[i - 1u], points[i], l > 0.0 ? static_cast<float>((s - arc[i - 1u]) / l) : 0.0f);
        }
    }
    return points.back();
}

// A polyline resampled to `segments` segments at equal arc length within each piece between `knots` (arc lengths, inside
// the polyline, sorted), each piece taking segments in proportion to its length (at least one): the knots are points
// of the result. `knotPoints` gets each knot's index.
std::vector<Float3> ResampleWithKnots(std::span<const Float3> points, std::vector<double> knots, std::uint32_t segments, std::vector<std::uint32_t>& knotPoints)
{
    const std::vector<double> arc = ArcLengths(points);
    const double total = arc.back();
    knots.erase(std::remove_if(knots.begin(), knots.end(), [&](double k) { return !(k > 0.0 && k < total); }), knots.end());
    std::sort(knots.begin(), knots.end());
    knots.erase(std::unique(knots.begin(), knots.end(), [&](double a, double b) { return b - a < 1.0e-6 * total; }), knots.end());
    std::vector<double> edges{ 0.0 };
    edges.insert(edges.end(), knots.begin(), knots.end());
    edges.push_back(total);
    const std::uint32_t pieces = static_cast<std::uint32_t>(edges.size() - 1u);
    segments = std::max(segments, pieces);
    std::vector<std::uint32_t> counts(pieces, 1u);
    std::uint32_t left = segments - pieces;
    // Largest remainder: each piece's share of the rest by length.
    std::vector<std::pair<double, std::uint32_t>> remainders;
    for (std::uint32_t p = 0; p < pieces; ++p) {
        const double share = total > 0.0 ? (edges[p + 1u] - edges[p]) / total * left : 0.0;
        counts[p] += static_cast<std::uint32_t>(std::floor(share));
        remainders.push_back({ share - std::floor(share), p });
    }
    std::uint32_t given = 0u;
    for (std::uint32_t p = 0; p < pieces; ++p) given += counts[p] - 1u;
    std::sort(remainders.begin(), remainders.end(), [](auto a, auto b) { return a.first > b.first; });
    for (std::uint32_t i = 0; given < left && i < remainders.size(); ++i, ++given) ++counts[remainders[i].second];
    std::vector<Float3> result{ points.front() };
    knotPoints.clear();
    for (std::uint32_t p = 0; p < pieces; ++p) {
        for (std::uint32_t k = 1; k <= counts[p]; ++k) result.push_back(PointAtArc(points, arc, edges[p] + (edges[p + 1u] - edges[p]) * k / counts[p]));
        if (p + 1u < pieces) knotPoints.push_back(static_cast<std::uint32_t>(result.size() - 1u));
    }
    result.back() = points.back();
    return result;
}

// The key a strand binds by (step S7): its bundle, else its tie, else none. Strands bind only to guides of their own key,
// so no render strand blends hair inside a tie or bundle with hair outside it.
std::int64_t RigKey(const GroomSource& source, std::uint32_t strand)
{
    if (!source.strandBundles.empty() && source.strandBundles[strand] >= 0) return 1000000 + source.strandBundles[strand];
    if (!source.strandTies.empty() && source.strandTies[strand] >= 0) return source.strandTies[strand];
    return -1;
}

float StrandArcLength(const GroomSource& source, std::uint32_t strand)
{
    const std::uint32_t begin = source.StrandPointOffset(strand);
    double sum = 0.0;
    for (std::uint32_t i = begin + 1u; i < begin + source.StrandPointCount(strand); ++i) sum += Length(source.positions[i] - source.positions[i - 1u]);
    return static_cast<float>(sum);
}

// Step S7: a guide's geometry and constraints under the rig. A bundle's guide is its rod, with a point at each tie the rod
// passes through; a tied or pinned strand's guide is its strand with points at its tie and at its pins' ends. Pinned
// points (and the tie point of a tie on the transform, which holds it) are the guide's pins.
bool BuildRigGuide(const GroomSource& source, std::uint32_t strand, std::span<const std::uint32_t> bundleGuideStrands, std::vector<Float3>& guidePoints,
    BuiltGroom& groom, std::uint32_t rank, std::string* error)
{
    HairGuideConstraint& c = groom.guideConstraints[rank];
    const auto fail = [&](const std::string& message) {
        if (error != nullptr) *error = message;
        return false;
    };
    const std::int32_t strandBundle = source.strandBundles.empty() ? -1 : source.strandBundles[strand];
    if (strandBundle >= 0 && bundleGuideStrands[strandBundle] == strand) {
        const GroomBundle& bundle = source.bundles[strandBundle];
        std::vector<std::pair<float, std::uint32_t>> ties;
        for (std::uint32_t t = 0; t < source.ties.size(); ++t) {
            for (const GroomTie::BundleMember& member : source.ties[t].bundles) {
                if (member.bundle == static_cast<std::uint32_t>(strandBundle)) ties.push_back({ member.arcLength, t });
            }
        }
        std::sort(ties.begin(), ties.end());
        std::vector<double> knots;
        for (std::size_t k = 0; k < ties.size(); ++k) {
            if (ties[k].second != ties[0].second + k) return fail("bundle " + std::to_string(strandBundle) + "'s ties must be consecutive in the order of its rod");
            knots.push_back(ties[k].first);
        }
        std::vector<std::uint32_t> knotPoints;
        const std::uint32_t segments = std::clamp(static_cast<std::uint32_t>(bundle.rod.size() - 1u), 8u, HAIR_MAX_GUIDE_SEGMENTS);
        guidePoints = ResampleWithKnots(bundle.rod, knots, segments, knotPoints);
        if (knotPoints.size() != ties.size()) return fail("a tie on bundle " + std::to_string(strandBundle) + " is not inside its rod");
        for (const std::uint32_t point : knotPoints) {
            if (point < 2u) return fail("a tie on bundle " + std::to_string(strandBundle) + " is at its rod's root");
            SetGuideMaskBit(c.tiePoints, point);
        }
        c.tie = ties.empty() ? HAIR_INVALID_INDEX : ties[0].second;
        c.tieParameter = 0.0f;
        c.radius = bundle.radius;
        return true;
    }
    const std::int32_t tie = source.strandTies.empty() ? -1 : source.strandTies[strand];
    const float tieArc = tie >= 0 ? source.strandTieArcLengths[strand] : 0.0f;
    std::vector<double> knots;
    if (tie >= 0) knots.push_back(tieArc);
    std::vector<std::pair<float, float>> ranges;
    for (const GroomPin& pin : source.pins) {
        if (pin.tie >= 0 && pin.tie != tie) continue;
        const float to = pin.to >= 0.0f ? pin.to : tieArc;
        if (pin.to < 0.0f && tie < 0) continue; // "up to the tie" on an untied strand: nothing
        ranges.push_back({ pin.from, to });
        if (pin.from > 0.0f) knots.push_back(pin.from);
        knots.push_back(to);
    }
    if (knots.empty()) return true;
    const std::uint32_t begin = source.StrandPointOffset(strand);
    const std::vector<Float3> strandPoints(source.positions.begin() + begin, source.positions.begin() + begin + source.StrandPointCount(strand));
    std::vector<std::uint32_t> knotPoints;
    // The free part takes the segments the guide would have had; the pinned part gets its share on top.
    const double total = ArcLengths(strandPoints).back();
    double pinnedTo = 0.0;
    for (const auto& range : ranges) pinnedTo = std::max<double>(pinnedTo, range.second);
    const double baseSegments = static_cast<double>(std::max<std::size_t>(guidePoints.size(), 3u) - 1u);
    const auto segments = static_cast<std::uint32_t>(std::min<double>(HAIR_MAX_GUIDE_SEGMENTS,
        std::round(baseSegments * total / std::max(total - pinnedTo, 0.25 * total))));
    guidePoints = ResampleWithKnots(strandPoints, knots, segments, knotPoints);
    if (guidePoints.size() > HAIR_MAX_GUIDE_SEGMENTS + 1u) return fail("a tied guide has more than 64 segments");
    const std::vector<double> arc = ArcLengths(guidePoints);
    const double slack = 1.0e-4 * arc.back();
    for (const auto& [from, to] : ranges) {
        for (std::uint32_t i = 2; i < guidePoints.size(); ++i) {
            if (arc[i] >= from - slack && arc[i] <= to + slack) SetGuideMaskBit(c.pins, i);
        }
    }
    if (tie >= 0) {
        std::uint32_t tiePoint = 0u;
        for (std::uint32_t i = 1; i < guidePoints.size(); ++i) {
            if (std::abs(arc[i] - tieArc) < std::abs(arc[tiePoint] - tieArc)) tiePoint = i;
        }
        if (tiePoint < 2u || tiePoint + 1u >= guidePoints.size()) return fail("strand " + std::to_string(strand) + "'s tie is at its root or tip");
        SetGuideMaskBit(c.tiePoints, tiePoint);
        c.tie = static_cast<std::uint32_t>(tie);
        c.tieParameter = static_cast<float>(tiePoint) / static_cast<float>(guidePoints.size() - 1u);
        // A tie on the transform holds its point as a pin (sliding: a pin that may move along the ring's axis).
        if (source.ties[tie].attach == GroomTieAttach::Transform) SetGuideMaskBit(c.pins, tiePoint);
    }
    return true;
}

bool BuildGroomFromSource(const GroomSource& source,
                const ScalpMesh* scalp,
                const GroomBuildSettings& settings,
                BuiltGroom& groom,
                std::string* error,
                GroomBuildInfo* info)
{
    groom = {};
    if (info != nullptr) {
        *info = {};
    }
    if (std::string problem = CheckInputs(source, scalp, settings); !problem.empty()) {
        if (error != nullptr) {
            *error = std::move(problem);
        }
        return false;
    }
    groom.material = ClampPhysicalMaterial(settings.material);

    const std::uint32_t strandCount = source.StrandCount();
    std::vector<Float3> roots(strandCount);
    for (std::uint32_t strand = 0; strand < strandCount; ++strand) {
        roots[strand] = source.positions[source.StrandPointOffset(strand)];
    }

    // Step S4f: shapes, for the guide set and the binding by shape.
    std::vector<Shape> shapes;
    if (settings.guideSelectShapeWeight > 0.0f || settings.guideBindShapeWeight > 0.0f) {
        shapes.resize(strandCount);
        for (std::uint32_t strand = 0; strand < strandCount; ++strand) shapes[strand] = ShapeOf(source, strand);
    }
    std::vector<std::uint8_t> selectedGuides;
    if (settings.guideSelectShapeWeight > 0.0f && source.guideFlags.empty()) {
        selectedGuides = SelectGuidesByShape(roots, shapes, std::min(settings.maxGuideCount, strandCount), settings.guideSelectShapeWeight);
    }
    // Step S7: a bundle's guide is one of its members, flagged; with bundles the guides are the flagged strands only (a
    // member that is not the bundle's guide must not be one: it would be simulated on its own).
    const bool rig = source.HasRig();
    std::vector<std::uint32_t> bundleGuideStrands(source.bundles.size(), 0u);
    std::uint32_t flaggedCount = 0u;
    if (rig) {
        if (selectedGuides.empty()) selectedGuides = source.guideFlags;
        selectedGuides.resize(strandCount, 0u);
        for (std::size_t b = 0; b < source.bundles.size(); ++b) {
            std::int32_t guide = source.bundles[b].guideStrand;
            for (std::uint32_t strand = 0; guide < 0 && strand < source.strandBundles.size(); ++strand) {
                if (source.strandBundles[strand] == static_cast<std::int32_t>(b)) guide = static_cast<std::int32_t>(strand);
            }
            if (guide < 0 || source.strandBundles.empty() || source.strandBundles[guide] != static_cast<std::int32_t>(b)) {
                if (error != nullptr) *error = "bundle " + std::to_string(b) + " has no member strand for its guide";
                return false;
            }
            bundleGuideStrands[b] = static_cast<std::uint32_t>(guide);
            selectedGuides[guide] = 1u;
        }
        for (const std::uint8_t flag : selectedGuides) flaggedCount += flag != 0u ? 1u : 0u;
    }

    // Rank.
    const std::vector<std::uint32_t> order = RankStrands(roots, selectedGuides.empty() ? std::span<const std::uint8_t>(source.guideFlags)
                                                                                       : std::span<const std::uint8_t>(selectedGuides)); // rank -> source strand
    std::vector<std::uint32_t> rankOf(strandCount);                                 // source strand -> rank
    for (std::uint32_t rank = 0; rank < strandCount; ++rank) {
        rankOf[order[rank]] = rank;
    }

    // Clusters: by root and weighted tip offset, each sorted by rank.
    std::vector<std::array<float, 6>> features(strandCount);
    for (std::uint32_t strand = 0; strand < strandCount; ++strand) {
        const Float3 tip = source.positions[source.StrandPointOffset(strand) + source.StrandPointCount(strand) - 1u];
        const Float3 shape = (tip - roots[strand]) * settings.clusterShapeWeight;
        features[strand] = { roots[strand].x, roots[strand].y, roots[strand].z, shape.x, shape.y, shape.z };
    }
    std::vector<std::uint32_t> sourceStrands(strandCount); // built strand -> source strand
    for (std::uint32_t strand = 0; strand < strandCount; ++strand) {
        sourceStrands[strand] = strand;
    }
    std::vector<std::uint32_t> clusterEnds;
    SplitIntoClusters(sourceStrands, 0u, features, clusterEnds);
    const std::uint32_t clusterCount = static_cast<std::uint32_t>(clusterEnds.size());

    std::vector<std::uint32_t> builtIndexOf(strandCount); // source strand -> built strand
    for (std::uint32_t cluster = 0, begin = 0; cluster < clusterCount; begin = clusterEnds[cluster++]) {
        std::sort(sourceStrands.begin() + begin, sourceStrands.begin() + clusterEnds[cluster],
                  [&rankOf](std::uint32_t a, std::uint32_t b) { return rankOf[a] < rankOf[b]; });
    }
    for (std::uint32_t strand = 0; strand < strandCount; ++strand) {
        builtIndexOf[sourceStrands[strand]] = strand;
    }

    // Guide-capable set and its levels.
    const std::uint32_t guideCount = std::min(rig && !source.bundles.empty() ? flaggedCount : settings.maxGuideCount, strandCount);
    groom.guideLevelOffsets.push_back(0u);
    for (std::uint64_t end = settings.guideLevelBase; groom.guideLevelOffsets.back() < guideCount; end *= 4u) {
        groom.guideLevelOffsets.push_back(static_cast<std::uint32_t>(std::min<std::uint64_t>(end, guideCount)));
    }
    std::vector<Float3> guideRoots(guideCount);
    groom.guideStrandIndices.resize(guideCount);
    for (std::uint32_t guide = 0; guide < guideCount; ++guide) {
        guideRoots[guide] = roots[order[guide]];
        groom.guideStrandIndices[guide] = builtIndexOf[order[guide]];
    }

    // Writes up to three neighbours as indices (plus indexOffset) and normalized inverse-distance weights.
    const auto bindToNearest = [](const PointGrid& grid, Float3 position, std::uint32_t indexOffset, uint* indices, float* weights) {
        const PointGrid::Nearest nearest = grid.FindNearest3(position);
        float total = 0.0f;
        for (std::uint32_t i = 0; i < 3u; ++i) {
            indices[i] = i < nearest.count ? indexOffset + nearest.indices[i] : HAIR_INVALID_INDEX;
            weights[i] = i < nearest.count ? 1.0f / (nearest.distances[i] + 1.0e-6f) : 0.0f;
            total += weights[i];
        }
        for (std::uint32_t i = 0; i < 3u; ++i) {
            weights[i] /= total;
        }
    };

    groom.guideBindings.resize(guideCount);
    for (std::uint32_t level = 0; level < groom.GuideLevelCount(); ++level) {
        const std::uint32_t begin = groom.guideLevelOffsets[level], end = groom.guideLevelOffsets[level + 1u];
        if (level == 0u) {
            for (std::uint32_t guide = begin; guide < end; ++guide) {
                HairGuideBinding& binding = groom.guideBindings[guide];
                binding.level = 0u;
                binding.parentIndices[0] = binding.parentIndices[1] = binding.parentIndices[2] = HAIR_INVALID_INDEX;
                binding.randomOffset = RandomUnit(settings.seed, 0u, guide);
            }
            continue;
        }
        const std::uint32_t parentBegin = groom.guideLevelOffsets[level - 1u];
        const PointGrid parents(std::span<const Float3>(guideRoots).subspan(parentBegin, begin - parentBegin));
        for (std::uint32_t guide = begin; guide < end; ++guide) {
            HairGuideBinding& binding = groom.guideBindings[guide];
            binding.level = level;
            bindToNearest(parents, guideRoots[guide], parentBegin, binding.parentIndices, binding.parentWeights);
            if (rig) {
                // Step S7: parents of the guide's own tie or bundle where the level below has any.
                const std::int64_t key = RigKey(source, order[guide]);
                std::array<std::pair<float, std::uint32_t>, 3> best{ { { kFloatMax, HAIR_INVALID_INDEX }, { kFloatMax, HAIR_INVALID_INDEX }, { kFloatMax, HAIR_INVALID_INDEX } } };
                for (std::uint32_t parent = parentBegin; parent < begin; ++parent) {
                    if (RigKey(source, order[parent]) != key) continue;
                    const float d = DistanceSquared(guideRoots[guide], guideRoots[parent]);
                    if (d >= best[2].first) continue;
                    best[2] = { d, parent };
                    std::sort(best.begin(), best.end());
                }
                if (best[0].second != HAIR_INVALID_INDEX) {
                    float total = 0.0f;
                    for (std::uint32_t i = 0; i < 3u; ++i) {
                        binding.parentIndices[i] = best[i].second;
                        binding.parentWeights[i] = best[i].second != HAIR_INVALID_INDEX ? 1.0f / (std::sqrt(best[i].first) + 1.0e-6f) : 0.0f;
                        total += binding.parentWeights[i];
                    }
                    for (std::uint32_t i = 0; i < 3u; ++i) binding.parentWeights[i] /= total;
                }
            }
            binding.randomOffset = RandomUnit(settings.seed, 0u, guide);
        }
    }

    // Strand records, root bindings and resampled points, cluster by cluster.
    const PointGrid guideGrid(guideRoots);
    const ScalpTriangleBounds scalpBounds = scalp != nullptr ? ScalpTriangleBounds(*scalp) : ScalpTriangleBounds(ScalpMesh{});
    groom.clusters.resize(clusterCount);
    groom.aggregates.resize(clusterCount);
    groom.strands.resize(strandCount);
    groom.rootBindings.resize(strandCount);
    groom.boundsMin = { kFloatMax, kFloatMax, kFloatMax };
    groom.boundsMax = { -kFloatMax, -kFloatMax, -kFloatMax };

    std::vector<Float3> clusterPoints, strandPoints;
    std::vector<float> clusterWidths, strandWidths;
    for (std::uint32_t clusterIndex = 0, begin = 0; clusterIndex < clusterCount; begin = clusterEnds[clusterIndex++]) {
        const std::uint32_t end = clusterEnds[clusterIndex];
        HairClusterHeader& cluster = groom.clusters[clusterIndex];
        cluster.strandOffset = begin;
        cluster.strandCount = end - begin;
        cluster.randomOffset = RandomUnit(settings.seed, 1u, clusterIndex);
        cluster.parentIndex = HAIR_INVALID_INDEX;

        std::uint32_t vertexLevel = 0u;
        for (std::uint32_t strand = begin; strand < end; ++strand) {
            vertexLevel = std::max(vertexLevel, StrandVertexLevel(source, sourceStrands[strand], settings.maxSegmentAngleRadians));
        }
        cluster.vertexLevel = std::clamp(vertexLevel, settings.minVertexLevel, settings.maxVertexLevel);
        const std::uint32_t pointsPerStrand = HairStrandPointCount(cluster.vertexLevel);

        clusterPoints.clear();
        clusterWidths.clear();
        Float3 lo{ kFloatMax, kFloatMax, kFloatMax }, hi{ -kFloatMax, -kFloatMax, -kFloatMax };
        for (std::uint32_t strand = begin; strand < end; ++strand) {
            const std::uint32_t sourceStrand = sourceStrands[strand];
            ResampleStrand(source, sourceStrand, cluster.vertexLevel, strandPoints, strandWidths);
            clusterPoints.insert(clusterPoints.end(), strandPoints.begin(), strandPoints.end());
            clusterWidths.insert(clusterWidths.end(), strandWidths.begin(), strandWidths.end());
            for (const Float3 point : strandPoints) {
                lo = Min(lo, point);
                hi = Max(hi, point);
            }

            HairStrandRecord& record = groom.strands[strand];
            record.pointOffset = static_cast<std::uint32_t>(groom.points.size() + (clusterPoints.size() - pointsPerStrand));
            record.rank = rankOf[sourceStrand];
            record.width = *std::max_element(strandWidths.begin(), strandWidths.end());
            record.clusterIndex = clusterIndex;
            record.guideIndices[0] = record.guideIndices[1] = record.guideIndices[2] = HAIR_INVALID_INDEX;
            record.tieParameter = 0.0f;
            record.bundle = HAIR_INVALID_INDEX;
            const std::int32_t strandBundle = rig && !source.strandBundles.empty() ? source.strandBundles[sourceStrand] : -1;
            const std::int32_t strandTie = rig && !source.strandTies.empty() ? source.strandTies[sourceStrand] : -1;
            if (strandBundle >= 0 || strandTie >= 0) {
                const float length = StrandArcLength(source, sourceStrand);
                const float at = strandBundle >= 0 ? source.strandBundleArcLengths[sourceStrand] : source.strandTieArcLengths[sourceStrand];
                record.tieParameter = length > 0.0f ? std::clamp(at / length, 0.0f, 0.999f) : 0.0f;
                record.bundle = strandBundle >= 0 ? static_cast<std::uint32_t>(strandBundle) : HAIR_INVALID_INDEX;
            }
            if (record.rank < guideCount) {
                record.guideIndices[0] = record.rank;
                record.guideWeights[0] = 1.0f;
            } else if (strandBundle >= 0) {
                // Step S7: a bundle member follows its bundle's rod alone.
                record.guideIndices[0] = rankOf[bundleGuideStrands[strandBundle]];
                record.guideWeights[0] = 1.0f;
            } else if (rig) {
                // Step S7: the three guides of the strand's own tie (or none) nearest in (root, weight times shape).
                const std::int64_t key = RigKey(source, sourceStrand);
                const float w2 = settings.guideBindShapeWeight * settings.guideBindShapeWeight;
                std::array<std::pair<float, std::uint32_t>, 3> best{ { { kFloatMax, HAIR_INVALID_INDEX }, { kFloatMax, HAIR_INVALID_INDEX }, { kFloatMax, HAIR_INVALID_INDEX } } };
                for (std::uint32_t guide = 0; guide < guideCount; ++guide) {
                    if (RigKey(source, order[guide]) != key) continue;
                    float score = DistanceSquared(roots[sourceStrand], guideRoots[guide]);
                    if (w2 > 0.0f) score += w2 * ShapeDistanceSquared(shapes[sourceStrand], shapes[order[guide]]);
                    if (score >= best[2].first) continue;
                    best[2] = { score, guide };
                    std::sort(best.begin(), best.end());
                }
                float total = 0.0f;
                for (std::uint32_t i = 0; i < 3u; ++i) {
                    record.guideIndices[i] = best[i].second;
                    record.guideWeights[i] = best[i].second != HAIR_INVALID_INDEX ? 1.0f / (std::sqrt(best[i].first) + 1.0e-6f) : 0.0f;
                    total += record.guideWeights[i];
                }
                for (std::uint32_t i = 0; i < 3u && total > 0.0f; ++i) record.guideWeights[i] /= total;
            } else {
                // Authored guides, when every one of them is guide-capable and their weights are usable.
                std::uint32_t authored = 0u;
                float total = 0.0f;
                bool usable = !source.closestGuides.empty();
                for (std::uint32_t i = 0; usable && i < 3u; ++i) {
                    const std::int32_t guideStrand = source.closestGuides[sourceStrand][i];
                    const float weight = source.closestGuideWeights[sourceStrand][i];
                    if (guideStrand < 0) {
                        continue;
                    }
                    usable = rankOf[guideStrand] < guideCount && std::isfinite(weight) && weight >= 0.0f;
                    record.guideIndices[authored] = rankOf[guideStrand];
                    record.guideWeights[authored++] = weight;
                    total += weight;
                }
                if (usable && total > 0.0f) {
                    for (std::uint32_t i = 0; i < authored; ++i) {
                        record.guideWeights[i] /= total;
                    }
                } else if (settings.guideBindShapeWeight > 0.0f) {
                    // Step S4f: the three guides nearest in (root, weight times shape) among those near the root.
                    const PointGrid::Nearest near = guideGrid.FindNearest3(roots[sourceStrand]);
                    const float radius = 3.0f * near.distances[near.count > 0u ? near.count - 1u : 0u] + 1.0e-6f;
                    const float w2 = settings.guideBindShapeWeight * settings.guideBindShapeWeight;
                    std::array<std::pair<float, std::uint32_t>, 3> best{ { { kFloatMax, HAIR_INVALID_INDEX }, { kFloatMax, HAIR_INVALID_INDEX }, { kFloatMax, HAIR_INVALID_INDEX } } };
                    guideGrid.ForEachWithin(roots[sourceStrand], radius, [&](std::uint32_t guide, float d) {
                        const float score = d + w2 * ShapeDistanceSquared(shapes[sourceStrand], shapes[order[guide]]);
                        if (score >= best[2].first) return;
                        best[2] = { score, guide };
                        std::sort(best.begin(), best.end());
                    });
                    float total = 0.0f;
                    for (std::uint32_t i = 0; i < 3u; ++i) {
                        record.guideIndices[i] = best[i].second;
                        record.guideWeights[i] = best[i].second != HAIR_INVALID_INDEX ? 1.0f / (std::sqrt(best[i].first) + 1.0e-6f) : 0.0f;
                        total += record.guideWeights[i];
                    }
                    for (std::uint32_t i = 0; i < 3u; ++i) record.guideWeights[i] /= total;
                } else {
                    bindToNearest(guideGrid, roots[sourceStrand], 0u, record.guideIndices, record.guideWeights);
                }
            }

            HairRootBinding& binding = groom.rootBindings[strand];
            binding.restPosition = roots[sourceStrand];
            const Float3 direction = StrandRootDirection(source, sourceStrand);
            if (scalp != nullptr) {
                BindRootToScalp(*scalp, scalpBounds, roots[sourceStrand], direction, binding);
            } else {
                Float3 bitangent;
                binding.joints[0] = 0u;
                binding.weights[0] = 1.0f;
                binding.triangleIndex = HAIR_INVALID_INDEX;
                binding.restNormal = direction;
                BuildTangentFrame(direction, binding.restTangent, bitangent);
            }
        }

        // Bounds and 16-bit quantization over the cluster's box.
        cluster.boundsCenter = (lo + hi) * 0.5f;
        cluster.boundsExtent = (hi - lo) * 0.5f;
        cluster.quantizationOrigin = lo;
        cluster.quantizationScale = (hi - lo) * (1.0f / 65535.0f);
        float radiusSquared = 0.0f;
        const Float3 scale = cluster.quantizationScale;
        const Float3 inverseScale{ scale.x > 0.0f ? 1.0f / scale.x : 0.0f, scale.y > 0.0f ? 1.0f / scale.y : 0.0f, scale.z > 0.0f ? 1.0f / scale.z : 0.0f };
        for (std::size_t i = 0; i < clusterPoints.size(); ++i) {
            const Float3 point = clusterPoints[i];
            const float strandWidth = groom.strands[begin + i / pointsPerStrand].width;
            const std::uint32_t x = QuantizeUnorm16((point.x - lo.x) * inverseScale.x);
            const std::uint32_t y = QuantizeUnorm16((point.y - lo.y) * inverseScale.y);
            const std::uint32_t z = QuantizeUnorm16((point.z - lo.z) * inverseScale.z);
            const std::uint32_t width = strandWidth > 0.0f ? QuantizeUnorm16(clusterWidths[i] / strandWidth * 65535.0f) : 0u;
            groom.points.push_back({ x | (y << 16u), z | (width << 16u) });
            // The sphere bounds the points as the GPU decodes them.
            radiusSquared = std::max(radiusSquared, DistanceSquared(DecodeHairPointPosition(cluster, groom.points.back()), cluster.boundsCenter));
        }
        cluster.boundsRadius = std::sqrt(radiusSquared);
        groom.boundsMin = Min(groom.boundsMin, lo);
        groom.boundsMax = Max(groom.boundsMax, hi);

        groom.aggregates[clusterIndex] = BuildAggregate(clusterPoints, cluster.strandCount, pointsPerStrand);
    }

    // The guides' rest points (step S4f): each guide's strand as the GPU decodes it, or its own geometry.
    groom.guidePointCounts.resize(guideCount);
    if (rig) {
        HairGuideConstraint none{};
        none.tie = HAIR_INVALID_INDEX;
        groom.guideConstraints.assign(guideCount, none);
    }
    for (std::uint32_t rank = 0; rank < guideCount; ++rank) {
        const std::uint32_t strandIndex = groom.guideStrandIndices[rank];
        std::vector<Float3> guidePoints;
        if (settings.guideSegmentsPerTurn > 0.0f) {
            ResampleGuide(source, sourceStrands[strandIndex], settings, guidePoints);
        } else {
            const HairStrandRecord& record = groom.strands[strandIndex];
            const HairClusterHeader& cluster = groom.clusters[record.clusterIndex];
            guidePoints.resize(HairStrandPointCount(cluster.vertexLevel));
            for (std::size_t i = 0; i < guidePoints.size(); ++i) guidePoints[i] = DecodeHairPointPosition(cluster, groom.points[record.pointOffset + i]);
        }
        if (rig && !BuildRigGuide(source, sourceStrands[strandIndex], bundleGuideStrands, guidePoints, groom, rank, error)) return false;
        groom.guidePointCounts[rank] = static_cast<std::uint32_t>(guidePoints.size());
        groom.guideRestPoints.insert(groom.guideRestPoints.end(), guidePoints.begin(), guidePoints.end());
    }
    if (rig) {
        // Step S7: the ties and bundles as the GPU reads them.
        const GroomPhysicalMaterial& m = groom.material;
        const float linearDensity = m.fibreCount * m.fibreDensity * kPi * m.fibreRadius * m.fibreRadius;
        for (const GroomTie& tie : source.ties) {
            HairTie built{};
            built.center = tie.center;
            built.radius = tie.radius;
            built.axis = Normalize(tie.axis);
            built.mode = tie.mode == GroomTieMode::Sliding ? HAIR_TIE_MODE_SLIDING : HAIR_TIE_MODE_LOCKED;
            built.attach = tie.attach == GroomTieAttach::Free ? HAIR_TIE_ATTACH_FREE : HAIR_TIE_ATTACH_TRANSFORM;
            built.staticFriction = tie.staticFriction;
            built.kineticFriction = std::min(tie.kineticFriction, tie.staticFriction);
            built.grip = tie.grip / std::max(linearDensity, 1.0e-12f);
            groom.ties.push_back(built);
        }
        for (std::size_t b = 0; b < source.bundles.size(); ++b) {
            const GroomBundle& bundle = source.bundles[b];
            HairBundle built{};
            built.guideRank = rankOf[bundleGuideStrands[b]];
            for (const std::int32_t member : source.strandBundles) built.memberCount += member == static_cast<std::int32_t>(b) ? 1u : 0u;
            built.radius = bundle.radius;
            // Bend (and twist) stiffness over mass, the rod's against a guide's: fibreCount^(b - 1) for each.
            built.stiffness = std::pow(bundle.fibreCount, bundle.bondingExponent - 1.0f) / std::pow(m.fibreCount, m.bondingExponent - 1.0f);
            groom.bundles.push_back(built);
        }
    }
    // The rod solver's sag-free rest state of every guide, from its rest points, for the build gravity. Step S7: of the
    // part of a guide past its pinned points (GuideRestStart).
    const std::vector<std::size_t> restRows = GuideRestRows(groom);
    for (std::uint32_t rank = 0; rank < guideCount; ++rank) {
        const std::uint32_t strandIndex = groom.guideStrandIndices[rank];
        const std::uint32_t start = GuideRestStart(groom, rank);
        const std::vector<Float3> guidePoints(groom.guideRestPoints.begin() + static_cast<std::ptrdiff_t>(restRows[rank] + start),
            groom.guideRestPoints.begin() + static_cast<std::ptrdiff_t>(restRows[rank + 1u]));
        const HairRootBinding& binding = groom.rootBindings[strandIndex];
        RodRest rodRest;
        if (!SolveRodRest(guidePoints, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, binding.restNormal, rodRest)) {
            rodRest.bend.assign(guidePoints.size(), {}); // a guide of two points has nothing to hold up
            rodRest.tensions.assign(guidePoints.size(), 0.0f);
            rodRest.twists.assign(guidePoints.size(), 0.0f);
        }
        if (start > 0u) {
            rodRest.bend.insert(rodRest.bend.begin(), start, Float3{});
            rodRest.tensions.insert(rodRest.tensions.begin(), start, 0.0f);
            rodRest.twists.insert(rodRest.twists.begin(), start, 0.0f);
        }
        PackRodRest(rodRest, groom.guideRodRest);
    }
    for (const HairBundle& bundle : groom.bundles) {
        // A bundle's rod: its rows' stiffness and the mass it brings to the grid are the bundle's fibres'.
        const float massFactor = source.bundles[&bundle - groom.bundles.data()].fibreCount / std::max(groom.material.fibreCount, 1.0f);
        for (std::size_t row = restRows[bundle.guideRank]; row < restRows[bundle.guideRank + 1u]; ++row) {
            groom.guideRodRest[row].stiffness = bundle.stiffness;
            groom.guideRodRest[row].mass = massFactor;
        }
    }

    if (info != nullptr) {
        info->sourceStrandIndices = std::move(sourceStrands);
    }
    return true;
}

} // namespace

bool BuildGroom(const GroomSource& source,
                const ScalpMesh* scalp,
                const GroomBuildSettings& settings,
                BuiltGroom& groom,
                std::string* error,
                GroomBuildInfo* info)
{
    // Step S6: the curl is varied in the source, so everything built from it (render strands, guides, binding by shape)
    // has the varied shape; the material after, into the guides' rows, before any rest state is solved.
    GroomBuildInfo local;
    GroomBuildInfo* built = info != nullptr ? info : &local;
    bool ok = false;
    if (settings.variation.Curl()) {
        GroomSource varied = source;
        VaryGroomCurl(varied, settings.variation);
        ok = BuildGroomFromSource(varied, scalp, settings, groom, error, built);
    } else {
        ok = BuildGroomFromSource(source, scalp, settings, groom, error, built);
    }
    if (ok && settings.variation.Material()) ApplyGuideMaterialVariation(groom, built->sourceStrandIndices, settings.variation);
    return ok;
}

RodStiffeningStats ApplyRodStiffening(BuiltGroom& groom, float metresPerUnit, float safety)
{
    RodStiffeningStats stats;
    std::size_t row = 0u;
    for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
        const std::vector<Float3> guidePoints = GuideRestPoints(groom, rank);
        const std::vector<float> factors = RodStiffening(guidePoints, groom.material, metresPerUnit, safety);
        for (std::size_t i = 0; i < factors.size() && row < groom.guideRodRest.size(); ++i, ++row) {
            // On top of the factor the row has (step S6's varied material).
            const float base = groom.guideRodRest[row].stiffness > 0.0f ? groom.guideRodRest[row].stiffness : 1.0f;
            const float factor = base * std::max(factors[i], 1.0f);
            groom.guideRodRest[row].stiffness = factor != 1.0f ? factor : 0.0f;
            stats.rows += i >= 2u ? 1u : 0u;
            stats.stiffenedRows += factors[i] > 1.0f ? 1u : 0u;
            stats.largest = std::max(stats.largest, factors[i]);
        }
    }
    return stats;
}

bool SolveGuideRestState(std::span<const Float3> points, Float3 normal, std::span<const RodCollider> colliders, const RodInverseSettings& settings,
    std::vector<float>& stiffness, RodRest& rest, RodInverseStats& stats, float* largest)
{
    stiffness.resize(points.size(), 1.0f);
    if (!SolveRodRestInverse(points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, normal, colliders, settings, stiffness, rest, stats)) return false;
    // Up to three passes: the regularizer weighs rest changes by compliance, so a stiffened guide may lean on its contacts differently.
    for (int pass = 0; pass < 3 && settings.stiffenToBounds && stats.boundsActive > 0; ++pass) {
        // Where a rest move is past its bound the rest state is not an equilibrium: stiffen those rows until it fits.
        for (std::size_t i = 0; i < points.size() && i < stats.boundFactor.size(); ++i) {
            if (stats.boundFactor[i] <= 1.0f) continue;
            stiffness[i] *= stats.boundFactor[i];
            if (largest) *largest = std::max(*largest, stiffness[i]);
        }
        SolveRodRestInverse(points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, normal, colliders, settings, stiffness, rest, stats);
    }
    return true;
}

std::vector<Float3> GuideRestPoints(const BuiltGroom& groom, std::uint32_t rank)
{
    std::size_t first = 0u;
    for (std::uint32_t r = 0; r < rank; ++r) first += groom.guidePointCounts[r];
    return std::vector<Float3>(groom.guideRestPoints.begin() + static_cast<std::ptrdiff_t>(first),
        groom.guideRestPoints.begin() + static_cast<std::ptrdiff_t>(first + groom.guidePointCounts[rank]));
}

std::uint32_t GuideRestStart(const BuiltGroom& groom, std::uint32_t rank)
{
    if (rank >= groom.guideConstraints.size()) return 0u;
    const HairGuideConstraint& c = groom.guideConstraints[rank];
    for (std::uint32_t point = std::min(groom.guidePointCounts[rank], 66u); point-- > 2u;) {
        if (GuideMaskBit(c.pins, point)) return point - 1u;
    }
    return 0u;
}

std::vector<std::size_t> GuideRestRows(const BuiltGroom& groom)
{
    std::vector<std::size_t> rowOf(groom.guidePointCounts.size() + 1u, 0u);
    for (std::size_t rank = 0; rank < groom.guidePointCounts.size(); ++rank) rowOf[rank + 1u] = rowOf[rank] + groom.guidePointCounts[rank];
    return rowOf;
}

RodInverseApplyStats ApplyRodInverse(BuiltGroom& groom, std::span<const RodCollider> colliders, const RodInverseSettings& settings,
    const RodStabilitySettings* stability, std::vector<RodInverseStats>* perGuide)
{
    RodInverseApplyStats stats;
    const std::uint32_t guideCount = groom.GuideCount();
    stats.guides = guideCount;
    const std::vector<std::size_t> rowOf = GuideRestRows(groom);
    if (rowOf[guideCount] != groom.guideRodRest.size()) return stats;
    std::vector<RodInverseStats> inverse(guideCount);
    std::vector<RodStabilityResult> checks(guideCount);
    std::vector<double> inverseTime(guideCount, 0.0), checkTime(guideCount, 0.0);
    std::vector<std::uint32_t> boundRows(guideCount, 0u);
    std::vector<float> boundLargest(guideCount, 1.0f);
    std::atomic<std::uint32_t> next{ 0u };
    const auto work = [&]() {
        for (std::uint32_t rank = next++; rank < guideCount; rank = next++) {
            // Step S7: the part of the guide past its pinned points (GuideRestStart), whose first two points are its root.
            const std::uint32_t restStart = GuideRestStart(groom, rank);
            std::vector<Float3> guidePoints = GuideRestPoints(groom, rank);
            guidePoints.erase(guidePoints.begin(), guidePoints.begin() + restStart);
            const std::size_t firstRow = rowOf[rank] + restStart;
            const Float3 normal = groom.rootBindings[groom.guideStrandIndices[rank]].restNormal;
            std::vector<float> stiffness(guidePoints.size(), 1.0f);
            for (std::size_t i = 0; i < guidePoints.size(); ++i) {
                const float factor = groom.guideRodRest[firstRow + i].stiffness;
                stiffness[i] = factor > 0.0f ? factor : 1.0f;
            }
            const auto start = std::chrono::steady_clock::now();
            const std::vector<float> startStiffness = stiffness; // the material's (step S6: varied) and any earlier stiffening
            RodRest rest;
            // Step S7: the bend compliance goes with the whole guide's mean chord, as the solver has it.
            RodInverseSettings guideSettings = settings;
            if (restStart > 0u) {
                const std::vector<Float3> all = GuideRestPoints(groom, rank);
                double chords = 0.0;
                for (std::size_t i = 1; i < all.size(); ++i) chords += Length(all[i] - all[i - 1u]);
                guideSettings.materialLength = static_cast<float>(chords / static_cast<double>(all.size() - 1u));
            }
            if (!SolveGuideRestState(guidePoints, normal, colliders, guideSettings, stiffness, rest, inverse[rank], &boundLargest[rank])) continue;
            if (settings.stiffenToBounds) {
                for (std::size_t i = 2; i < stiffness.size(); ++i) boundRows[rank] += stiffness[i] > startStiffness[i] ? 1u : 0u;
            }
            const auto solved = std::chrono::steady_clock::now();
            inverseTime[rank] = std::chrono::duration<double>(solved - start).count();
            if (stability) {
                checks[rank] = RodStabilityCheck(guidePoints, rest, normal, colliders, *stability, stiffness); // (step S7: a pinned guide's part, its own chord)
                checkTime[rank] = std::chrono::duration<double>(std::chrono::steady_clock::now() - solved).count();
            }
            for (std::size_t i = 0; i < guidePoints.size(); ++i) {
                HairGuideRodRest& row = groom.guideRodRest[firstRow + i];
                row.bend = rest.bend[i];
                row.tension = rest.tensions[i];
                row.twist = rest.twists[i];
                if (stability || settings.stiffenToBounds) row.stiffness = stiffness[i] != 1.0f ? stiffness[i] : 0.0f;
            }
        }
    };
    const unsigned threadCount = std::max(1u, std::min(std::thread::hardware_concurrency(), 32u));
    const auto wall = std::chrono::steady_clock::now();
    std::vector<std::thread> threads;
    for (unsigned t = 1; t < threadCount; ++t) threads.emplace_back(work);
    work();
    for (std::thread& thread : threads) thread.join();
    const double wallSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - wall).count();
    double inverseSum = 0.0, checkSum = 0.0, iterations = 0.0, prestress = 0.0, contact = 0.0;
    std::vector<float> release, perturbed;
    for (std::uint32_t rank = 0; rank < guideCount; ++rank) {
        const RodInverseStats& s = inverse[rank];
        stats.contactPoints += static_cast<std::uint32_t>(s.contactPoints);
        stats.boundedGuides += s.boundsActive > 0 ? 1u : 0u;
        stats.iterationsMax = std::max(stats.iterationsMax, static_cast<std::uint32_t>(s.iterations));
        stats.forceResidualMax = std::max(stats.forceResidualMax, s.forceResidual);
        stats.torqueResidualMax = std::max(stats.torqueResidualMax, s.torqueResidual);
        stats.largestShift = std::max(stats.largestShift, s.largestShift);
        stats.boundStiffenedRows += boundRows[rank];
        stats.boundLargestFactor = std::max(stats.boundLargestFactor, boundLargest[rank]);
        iterations += s.iterations;
        prestress += s.prestressShare;
        contact += s.contactShare;
        inverseSum += inverseTime[rank];
        checkSum += checkTime[rank];
        if (!stability) continue;
        const RodStabilityResult& c = checks[rank];
        ++stats.checked;
        stats.unstable += c.stable ? 0u : 1u;
        stats.stiffenedGuides += c.stiffenedRows > 0 ? 1u : 0u;
        stats.stiffenedRows += static_cast<std::uint32_t>(c.stiffenedRows);
        stats.largestFactor = std::max(stats.largestFactor, c.largestFactor);
        release.push_back(c.releaseDrift);
        perturbed.push_back(c.perturbedDrift);
    }
    for (std::uint32_t rank = 0; rank < guideCount; ++rank) stats.rows += static_cast<std::uint32_t>(rowOf[rank + 1u] - rowOf[rank] - 2u);
    if (perGuide) *perGuide = std::move(inverse);
    if (guideCount > 0u) {
        stats.iterationsMean = static_cast<float>(iterations / guideCount);
        stats.prestressShareMean = static_cast<float>(prestress / guideCount);
        stats.contactShareMean = static_cast<float>(contact / guideCount);
    }
    // Times are each phase's share of the wall time (the two run interleaved on the same threads).
    const double total = std::max(inverseSum + checkSum, 1.0e-12);
    stats.inverseSeconds = static_cast<float>(wallSeconds * inverseSum / total);
    stats.stabilitySeconds = static_cast<float>(wallSeconds * checkSum / total);
    const auto percentile = [](std::vector<float> v, double share) {
        if (v.empty()) return 0.0f;
        std::sort(v.begin(), v.end());
        return v[std::min(v.size() - 1u, static_cast<std::size_t>(std::floor(share * static_cast<double>(v.size() - 1u) + 0.5)))];
    };
    stats.releaseDriftMedian = percentile(release, 0.5);
    stats.releaseDriftP95 = percentile(release, 0.95);
    stats.releaseDriftMax = percentile(release, 1.0);
    stats.perturbedDriftMedian = percentile(perturbed, 0.5);
    stats.perturbedDriftP95 = percentile(perturbed, 0.95);
    stats.perturbedDriftMax = percentile(perturbed, 1.0);
    return stats;
}

std::string ValidateBuiltGroom(const BuiltGroom& groom)
{
    const std::size_t strandCount = groom.strands.size();
    const std::size_t guideCount = groom.guideBindings.size();
    if (groom.aggregates.size() != groom.clusters.size()) return "aggregate count does not match cluster count";
    if (groom.rootBindings.size() != strandCount) return "root binding count does not match strand count";
    if (groom.guideStrandIndices.size() != guideCount) return "guide strand index count does not match guide count";
    if (guideCount > strandCount) return "more guides than strands";

    // Guide levels: offsets start at 0, end at the guide count and every level is non-empty.
    const std::uint32_t levelCount = groom.GuideLevelCount();
    if (guideCount == 0u ? !groom.guideLevelOffsets.empty() : levelCount == 0u) return "guide level offsets do not match guide count";
    if (levelCount != 0u && (groom.guideLevelOffsets.front() != 0u || groom.guideLevelOffsets.back() != guideCount)) {
        return "guide level offsets do not span the guides";
    }
    for (std::uint32_t level = 0; level < levelCount; ++level) {
        const std::uint32_t begin = groom.guideLevelOffsets[level], end = groom.guideLevelOffsets[level + 1u];
        if (end <= begin || end > guideCount) return "guide level " + std::to_string(level) + " is empty or out of range";
        for (std::uint32_t guide = begin; guide < end; ++guide) {
            const HairGuideBinding& binding = groom.guideBindings[guide];
            if (binding.level != level) return "guide " + std::to_string(guide) + " is in the wrong level";
            for (const std::uint32_t parent : binding.parentIndices) {
                if (parent == HAIR_INVALID_INDEX) continue;
                if (level == 0u || parent < groom.guideLevelOffsets[level - 1u] || parent >= begin) {
                    return "guide " + std::to_string(guide) + " has a parent outside the level below";
                }
            }
            const std::uint32_t strand = groom.guideStrandIndices[guide];
            if (strand >= strandCount || groom.strands[strand].rank != guide) {
                return "guide " + std::to_string(guide) + " does not map to the strand of that rank";
            }
        }
    }

    // Clusters partition the strands in order; strands fit the point array.
    std::size_t nextStrand = 0u;
    for (std::size_t clusterIndex = 0; clusterIndex < groom.clusters.size(); ++clusterIndex) {
        const HairClusterHeader& cluster = groom.clusters[clusterIndex];
        const std::string name = "cluster " + std::to_string(clusterIndex);
        if (cluster.strandCount == 0u || cluster.strandCount > HAIR_MAX_STRANDS_PER_CLUSTER) return name + " has an invalid strand count";
        if (cluster.strandOffset != nextStrand || cluster.strandCount > strandCount - nextStrand) return name + " does not continue the strand array";
        if (cluster.vertexLevel > HAIR_MAX_VERTEX_LEVEL) return name + " has an invalid vertex level";
        if (groom.aggregates[clusterIndex].strandCount != cluster.strandCount) return name + " disagrees with its aggregate";
        const std::uint32_t pointsPerStrand = HairStrandPointCount(cluster.vertexLevel);
        for (std::size_t strand = nextStrand; strand < nextStrand + cluster.strandCount; ++strand) {
            const HairStrandRecord& record = groom.strands[strand];
            if (record.clusterIndex != clusterIndex) return "strand " + std::to_string(strand) + " names the wrong cluster";
            if (record.rank >= strandCount) return "strand " + std::to_string(strand) + " has an out-of-range rank";
            if (record.pointOffset > groom.points.size() || groom.points.size() - record.pointOffset < pointsPerStrand) {
                return "strand " + std::to_string(strand) + " runs past the point array";
            }
            for (const std::uint32_t guide : record.guideIndices) {
                if (guide != HAIR_INVALID_INDEX && guide >= guideCount) {
                    return "strand " + std::to_string(strand) + " has a guide outside the guide-capable set";
                }
            }
        }
        nextStrand += cluster.strandCount;
    }
    if (nextStrand != strandCount) return "clusters do not cover every strand";
    // The guides' own rest points (step S4f): a count a guide, each 2 to HAIR_MAX_GUIDE_SEGMENTS + 1, rows for all of them.
    if (groom.guidePointCounts.size() != guideCount) return "guide point counts do not match the guide count";
    std::size_t guidePointCount = 0u;
    for (std::size_t guide = 0; guide < guideCount; ++guide) {
        const std::uint32_t count = groom.guidePointCounts[guide];
        if (count < 2u || count > HAIR_MAX_GUIDE_SEGMENTS + 1u) return "guide " + std::to_string(guide) + " has an invalid point count";
        guidePointCount += count;
    }
    if (groom.guideRestPoints.size() != guidePointCount) return "guide rest points do not match the guides' point counts";
    if (groom.guideRodRest.size() != guidePointCount) return "guide rod rest rows do not match the guides' points";
    // Step S7: the rig.
    if (groom.ties.size() > HAIR_MAX_TIES) return "more ties than HAIR_MAX_TIES";
    if (!groom.guideConstraints.empty() && groom.guideConstraints.size() != guideCount) return "guide constraints do not match the guide count";
    std::vector<std::uint32_t> freeBlock(groom.ties.size(), HAIR_INVALID_INDEX);
    for (std::size_t guide = 0; guide < groom.guideConstraints.size(); ++guide) {
        const HairGuideConstraint& c = groom.guideConstraints[guide];
        const std::uint32_t count = groom.guidePointCounts[guide];
        const std::uint32_t tieCount = static_cast<std::uint32_t>(std::popcount(c.tiePoints[0]) + std::popcount(c.tiePoints[1]));
        if ((c.tie == HAIR_INVALID_INDEX) != (tieCount == 0u)) return "guide " + std::to_string(guide) + " has tie points without a tie or a tie without points";
        if (c.tie != HAIR_INVALID_INDEX && (c.tie >= groom.ties.size() || groom.ties.size() - c.tie < tieCount)) return "guide " + std::to_string(guide) + " names a tie that does not exist";
        for (std::uint32_t point = count; point < 66u; ++point) {
            if (GuideMaskBit(c.pins, point) || GuideMaskBit(c.tiePoints, point)) return "guide " + std::to_string(guide) + " pins a point it does not have";
        }
        if (!(c.tieParameter >= 0.0f && c.tieParameter < 1.0f) || !(c.radius >= 0.0f)) return "guide " + std::to_string(guide) + " has an invalid tie parameter or radius";
        for (std::uint32_t k = 0; k < tieCount; ++k) {
            const std::uint32_t tie = c.tie + k;
            if (groom.ties[tie].attach != HAIR_TIE_ATTACH_FREE) continue;
            const std::uint32_t block = static_cast<std::uint32_t>(guide) / HAIR_MAX_FREE_TIE_MEMBERS;
            if (freeBlock[tie] != HAIR_INVALID_INDEX && freeBlock[tie] != block) return "free tie " + std::to_string(tie) + "'s members are not in one block of 32 ranks";
            freeBlock[tie] = block;
        }
    }
    for (const HairTie& tie : groom.ties) {
        if (tie.mode > HAIR_TIE_MODE_SLIDING || tie.attach > HAIR_TIE_ATTACH_FREE || !(tie.radius > 0.0f)) return "a tie is malformed";
    }
    for (const HairBundle& bundle : groom.bundles) {
        if (bundle.guideRank >= guideCount || !(bundle.radius > 0.0f) || !(bundle.stiffness > 0.0f)) return "a bundle is malformed";
    }
    for (const HairStrandRecord& record : groom.strands) {
        if (record.bundle != HAIR_INVALID_INDEX && record.bundle >= groom.bundles.size()) return "a strand names a bundle that does not exist";
        if (!(record.tieParameter >= 0.0f && record.tieParameter < 1.0f)) return "a strand's tie parameter is out of range";
    }
    return {};
}

} // namespace br::hair
