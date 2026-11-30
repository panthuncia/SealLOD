#include "Hair/ProceduralGroom.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace br::hair {

namespace {

    constexpr float kTwoPi = 6.28318530717958647692f;

    // splitmix64: the same sequence on every platform, unlike the <random> distributions.
    struct Random {
        std::uint64_t state;

        Random(std::uint32_t seed, std::uint32_t strand)
            : state((static_cast<std::uint64_t>(seed) << 32) | strand)
        {
        }

        // Uniform in [0, 1).
        float Next()
        {
            state += 0x9E3779B97F4A7C15ull;
            std::uint64_t z = state;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
            z ^= z >> 31;
            return static_cast<float>(z >> 40) * (1.0f / 16777216.0f);
        }
    };

    void ReserveStrands(GroomSource& groom, const ProceduralGroomSettings& settings)
    {
        const std::size_t pointCount = static_cast<std::size_t>(settings.strandCount) * settings.pointsPerStrand;
        groom.strandPointOffsets.reserve(settings.strandCount + 1u);
        groom.positions.reserve(pointCount);
        groom.widths.reserve(pointCount);
        groom.strandPointOffsets.push_back(0u);
    }

    // What a drooping strand must stay outside of: a sphere, or (radius 0) the plane through its root.
    struct Obstacle {
        Float3 center;
        float radius = 0.0f;
    };

    // Appends one strand that starts at `root` and grows along the unit `normal`.
    void AppendStrand(GroomSource& groom, const ProceduralGroomSettings& settings, Random& random, Float3 root, Float3 normal,
                      const Obstacle& obstacle)
    {
        const float length = settings.strandLength * (1.0f - settings.lengthVariation * random.Next());
        const float frameAngle = kTwoPi * random.Next();
        const float phase = kTwoPi * random.Next();

        // Tangent frame turned by a random angle around the normal, so neighbouring waves are not aligned.
        Float3 tangent, bitangent;
        BuildTangentFrame(normal, tangent, bitangent);
        // The waves' frame. A drooping strand carries it along as it turns (below): kept fixed at the root, the curl's
        // plane comes to hold the strand's direction where it hangs, and the curl collapses into cusps with segments a
        // hundredth of the others' length.
        Float3 side = tangent * std::cos(frameAngle) + bitangent * std::sin(frameAngle);
        Float3 up = Cross(normal, side);

        // The direction the strand leaves its root in: the normal, or (a low exit angle) toward the comb direction.
        Float3 growth = normal;
        if (settings.exitAngleRadians < 1.5706f) {
            Float3 flow = settings.combDirection - normal * Dot(settings.combDirection, normal);
            flow = Length(flow) > 1.0e-3f ? Normalize(flow) : side;
            growth = Normalize(normal * std::sin(settings.exitAngleRadians) + flow * std::cos(settings.exitAngleRadians));
            side = Normalize(side - growth * Dot(side, growth));
            up = Cross(growth, side);
        }

        // Droop: the growth direction is pulled toward droopDirection step by step, and the strand lies a little above
        // the obstacle where it would otherwise enter it. A strand growing straight against the pull is started slightly
        // to its side, or it would stand balanced.
        const bool droops = settings.droop > 0.0f;
        const Float3 down = Normalize(settings.droopDirection);
        const float clearance = droops ? obstacle.radius * (0.01f + 0.04f * random.Next()) : 0.0f;
        const auto keepOutside = [&](Float3 position, float margin) {
            if (obstacle.radius > 0.0f) {
                const Float3 offset = position - obstacle.center;
                const float distance = Length(offset);
                const float least = obstacle.radius + margin;
                return distance < least && distance > 0.0f ? obstacle.center + offset * (least / distance) : position;
            }
            const float height = Dot(position - root, normal);
            return height < 0.0f ? position - normal * height : position;
        };
        // The settings' obstacles (a body under the head): a point pushed out of one lies `share` of its radius above it, as
        // on the sphere, and the strand's direction loses its part into the obstacle there, so the strand goes on along the
        // surface at its full segment length (it drapes over a shoulder instead of piling up on top of it).
        const float share = obstacle.radius > 0.0f ? clearance / obstacle.radius : 0.02f;
        const auto keepOutsideObstacles = [&](Float3 position, float margin, Float3* direction) {
            for (const ProceduralObstacle& o : settings.obstacles) {
                const Float3 axis = o.b - o.a;
                const float axisSquared = Dot(axis, axis);
                const float t = axisSquared > 1.0e-12f ? std::clamp(Dot(position - o.a, axis) / axisSquared, 0.0f, 1.0f) : 0.0f;
                const Float3 nearest = o.a + axis * t;
                const Float3 offset = position - nearest;
                const float distance = Length(offset);
                const float least = o.radius * (1.0f + margin);
                if (distance < least && distance > 0.0f) {
                    const Float3 normal = offset * (1.0f / distance);
                    position = nearest + normal * least;
                    if (direction) {
                        const Float3 along = *direction - normal * std::min(Dot(*direction, normal), 0.0f);
                        if (Length(along) > 1.0e-6f) *direction = Normalize(along);
                    }
                }
            }
            return position;
        };
        Float3 direction = droops ? Normalize(growth + side * 0.05f) : growth;
        Float3 center = root;

        const std::uint32_t pointCount = settings.pointsPerStrand;
        for (std::uint32_t point = 0; point < pointCount; ++point) {
            const float t = static_cast<float>(point) / static_cast<float>(pointCount - 1u);
            Float3 position = root + growth * (length * t);
            if (droops) {
                if (point != 0u) {
                    const float step = 1.0f / static_cast<float>(pointCount - 1u);
                    direction = Normalize(direction + down * (settings.droop * step));
                    center = keepOutside(center + direction * (length * step), clearance);
                    if (!settings.obstacles.empty()) center = keepOutsideObstacles(center, share, &direction);
                    side = Normalize(side - direction * Dot(side, direction));
                    up = Cross(direction, side);
                }
                position = center;
            }

            // The lateral offset ramps in over the first quarter so the root stays on the surface.
            const float amplitude = settings.waveAmplitude * std::min(1.0f, t * 4.0f);
            const float angle = kTwoPi * settings.waveCount * t + phase;
            if (settings.style == ProceduralHairStyle::Wavy) {
                position = position + side * (amplitude * std::sin(angle));
            } else if (settings.style == ProceduralHairStyle::Curly) {
                position = position + side * (amplitude * std::cos(angle)) + up * (amplitude * std::sin(angle));
            }

            if (droops && point != 0u) {
                position = keepOutside(position, 0.0f);
                if (!settings.obstacles.empty()) position = keepOutsideObstacles(position, 0.0f, nullptr);
            }
            groom.positions.push_back(position);
            groom.widths.push_back(settings.rootWidth + (settings.tipWidth - settings.rootWidth) * t);
        }
        groom.strandPointOffsets.push_back(static_cast<std::uint32_t>(groom.positions.size()));
    }

} // namespace

GroomSource GenerateGroomOnSphereCap(const ProceduralGroomSettings& settings)
{
    GroomSource groom;
    if (settings.strandCount == 0u || settings.pointsPerStrand < 2u) {
        return groom;
    }
    ReserveStrands(groom, settings);

    const Float3 axis = Normalize(settings.capAxis);
    Float3 tangent, bitangent;
    BuildTangentFrame(axis, tangent, bitangent);
    const float cosCapAngle = std::cos(settings.capAngleRadians);

    for (std::uint32_t strand = 0; strand < settings.strandCount; ++strand) {
        Random random(settings.seed, strand);
        // Uniform over the cap's area: uniform in cos(theta) and in phi.
        const float cosTheta = 1.0f - random.Next() * (1.0f - cosCapAngle);
        const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
        const float phi = kTwoPi * random.Next();
        const Float3 normal = Normalize(axis * cosTheta + tangent * (sinTheta * std::cos(phi)) + bitangent * (sinTheta * std::sin(phi)));
        AppendStrand(groom, settings, random, settings.capCenter + normal * settings.capRadius, normal,
                     Obstacle{ settings.capCenter, settings.capRadius });
    }
    return groom;
}

GroomSource GenerateGroomOnTriangles(const ProceduralGroomSettings& settings,
                                     std::span<const Float3> positions,
                                     std::span<const std::uint32_t> indices)
{
    GroomSource groom;
    if (settings.strandCount == 0u || settings.pointsPerStrand < 2u || indices.empty() || indices.size() % 3u != 0u) {
        return groom;
    }
    for (const std::uint32_t index : indices) {
        if (index >= positions.size()) {
            return groom;
        }
    }

    // Running area total per triangle, for area-weighted selection.
    const std::size_t triangleCount = indices.size() / 3u;
    std::vector<double> cumulativeArea(triangleCount);
    double totalArea = 0.0;
    for (std::size_t triangle = 0; triangle < triangleCount; ++triangle) {
        const Float3 a = positions[indices[triangle * 3u]];
        const Float3 b = positions[indices[triangle * 3u + 1u]];
        const Float3 c = positions[indices[triangle * 3u + 2u]];
        totalArea += 0.5 * static_cast<double>(Length(Cross(b - a, c - a)));
        cumulativeArea[triangle] = totalArea;
    }
    if (!(totalArea > 0.0)) {
        return groom;
    }
    ReserveStrands(groom, settings);

    for (std::uint32_t strand = 0; strand < settings.strandCount; ++strand) {
        Random random(settings.seed, strand);
        const double pick = static_cast<double>(random.Next()) * totalArea;
        // upper_bound skips zero-area triangles, whose running total equals their predecessor's.
        const std::size_t triangle = std::min<std::size_t>(
            static_cast<std::size_t>(std::upper_bound(cumulativeArea.begin(), cumulativeArea.end(), pick) - cumulativeArea.begin()),
            triangleCount - 1u);
        const Float3 a = positions[indices[triangle * 3u]];
        const Float3 b = positions[indices[triangle * 3u + 1u]];
        const Float3 c = positions[indices[triangle * 3u + 2u]];

        // Uniform barycentrics: fold the unit square onto the triangle.
        float u = random.Next();
        float v = random.Next();
        if (u + v > 1.0f) {
            u = 1.0f - u;
            v = 1.0f - v;
        }
        const Float3 root = a + (b - a) * u + (c - a) * v;
        AppendStrand(groom, settings, random, root, Normalize(Cross(b - a, c - a)), Obstacle{});
    }
    return groom;
}

namespace {

    Float3 Slerp(Float3 a, Float3 b, float t)
    {
        const float cosine = std::clamp(Dot(a, b), -1.0f, 1.0f);
        const float angle = std::acos(cosine);
        if (angle < 1.0e-4f) return Normalize(Lerp(a, b, t));
        Float3 ortho = b - a * cosine;
        if (Length(ortho) < 1.0e-4f) { // opposite: turn over the top
            Float3 tangent, bitangent;
            BuildTangentFrame(a, tangent, bitangent);
            ortho = tangent;
        }
        ortho = Normalize(ortho);
        return a * std::cos(angle * t) + ortho * std::sin(angle * t);
    }

    Float3 KeepOutside(Float3 p, const ProceduralGroomSettings& s, float lift)
    {
        const Float3 fromCenter = p - s.capCenter;
        const float d = Length(fromCenter);
        if (d < s.capRadius + lift && d > 0.0f) p = s.capCenter + fromCenter * ((s.capRadius + lift) / d);
        for (const ProceduralObstacle& o : s.obstacles) {
            const Float3 axis = o.b - o.a;
            const float axisSquared = Dot(axis, axis);
            const float t = axisSquared > 1.0e-12f ? std::clamp(Dot(p - o.a, axis) / axisSquared, 0.0f, 1.0f) : 0.0f;
            const Float3 nearest = o.a + axis * t;
            const float distance = Length(p - nearest);
            if (distance < o.radius + lift && distance > 0.0f) p = nearest + (p - nearest) * ((o.radius + lift) / distance);
        }
        return p;
    }

    // A root on the cap (uniform over its area) and the strand from it over the scalp to `end` (a point at the tie): along
    // the great circle toward the tie's direction a little above the sphere, rising to the tie in the last part.
    void AppendScalpPath(std::vector<Float3>& points, const ProceduralGroomSettings& s, Random& random, Float3 tieCenter, Float3 end)
    {
        const Float3 axis = Normalize(s.capAxis);
        Float3 tangent, bitangent;
        BuildTangentFrame(axis, tangent, bitangent);
        const float cosTheta = 1.0f - random.Next() * (1.0f - std::cos(s.capAngleRadians));
        const float sinTheta = std::sqrt(std::max(0.0f, 1.0f - cosTheta * cosTheta));
        const float phi = kTwoPi * random.Next();
        const Float3 rootDirection = Normalize(axis * cosTheta + tangent * (sinTheta * std::cos(phi)) + bitangent * (sinTheta * std::sin(phi)));
        const Float3 tieDirection = Normalize(tieCenter - s.capCenter);
        const float tieDistance = Length(tieCenter - s.capCenter);
        const float lift = 0.03f * s.capRadius; // above the collision margin (2 mm on a 9 cm head)
        const std::uint32_t count = std::max(s.scalpPoints, 3u);
        for (std::uint32_t k = 0; k <= count; ++k) {
            const float u = static_cast<float>(k) / static_cast<float>(count);
            const float rise = u * u * u * u;
            const float radius = (k == 0u ? s.capRadius : s.capRadius + lift) + (tieDistance - s.capRadius - lift) * rise;
            Float3 p = s.capCenter + Slerp(rootDirection, tieDirection, u) * radius + (end - tieCenter) * rise;
            if (k == count) p = end;
            points.push_back(p);
        }
    }

    void AppendWidths(GroomSource& groom, const ProceduralGroomSettings& s, std::size_t count)
    {
        for (std::size_t i = 0; i < count; ++i) {
            const float t = count > 1u ? static_cast<float>(i) / static_cast<float>(count - 1u) : 0.0f;
            groom.widths.push_back(s.rootWidth + (s.tipWidth - s.rootWidth) * t);
        }
    }

    float ArcLength(const std::vector<Float3>& points, std::size_t count)
    {
        float sum = 0.0f;
        for (std::size_t i = 1; i < count; ++i) sum += Length(points[i] - points[i - 1u]);
        return sum;
    }

} // namespace

GroomSource GeneratePonytail(const ProceduralGroomSettings& s)
{
    GroomSource groom;
    if (s.strandCount == 0u || s.pointsPerStrand < 2u) return groom;
    groom.strandPointOffsets.push_back(0u);
    const Float3 tieCenter = s.capCenter + Normalize(s.tieDirection) * s.tieDistance;
    const Float3 axis = Normalize(s.tailDirection);
    const Float3 down = Normalize(s.droopDirection);
    Float3 e1, e2;
    BuildTangentFrame(axis, e1, e2);
    const float lift = 0.03f * s.capRadius; // above the collision margin (2 mm on a 9 cm head)
    for (std::uint32_t strand = 0; strand < s.strandCount; ++strand) {
        Random random(s.seed, strand);
        const float r = 0.85f * s.tieRadius * std::sqrt(random.Next());
        const float angle = kTwoPi * random.Next();
        const Float3 offset = e1 * (r * std::cos(angle)) + e2 * (r * std::sin(angle));
        std::vector<Float3> points;
        AppendScalpPath(points, s, random, tieCenter, tieCenter + offset);
        const std::size_t scalpCount = points.size();
        groom.strandTies.push_back(0);
        groom.strandTieArcLengths.push_back(ArcLength(points, scalpCount));
        // The tail: along the ring's axis, drooping, fanning out.
        const float length = s.strandLength * (1.0f - s.lengthVariation * random.Next());
        const std::uint32_t count = std::max(s.pointsPerStrand, 2u) - 1u;
        const float step = length / static_cast<float>(count);
        Float3 direction = axis;
        Float3 p = points.back();
        for (std::uint32_t k = 1; k <= count; ++k) {
            direction = Normalize(direction + down * (s.droop / static_cast<float>(count)));
            p = KeepOutside(p + direction * step + offset * (s.tailSpread / static_cast<float>(count)), s, lift);
            points.push_back(p);
        }
        groom.positions.insert(groom.positions.end(), points.begin(), points.end());
        AppendWidths(groom, s, points.size());
        groom.strandPointOffsets.push_back(static_cast<std::uint32_t>(groom.positions.size()));
        groom.guideFlags.push_back(strand < s.guideCount ? 1u : 0u);
    }
    GroomTie tie;
    tie.center = tieCenter;
    tie.axis = axis;
    tie.radius = s.tieRadius;
    tie.mode = s.tieMode;
    tie.attach = s.tieAttach;
    tie.staticFriction = s.tieStaticFriction;
    tie.kineticFriction = s.tieKineticFriction;
    tie.grip = s.tieGrip;
    groom.ties.push_back(tie);
    if (s.pinScalp) groom.pins.push_back(GroomPin{ 0, 0.0f, -1.0f });
    return groom;
}

GroomSource GenerateBraid(const ProceduralGroomSettings& s)
{
    GroomSource groom;
    if (s.strandCount < 3u) return groom;
    groom.strandPointOffsets.push_back(0u);
    const Float3 tieCenter = s.capCenter + Normalize(s.tieDirection) * s.tieDistance;
    const Float3 axis = Normalize(s.tailDirection);
    // The braid's frame: across (side to side) and through (front to back).
    Float3 across = Cross(Float3{ 0.0f, 0.0f, 1.0f }, axis);
    across = Length(across) > 1.0e-3f ? Normalize(across) : Float3{ 1.0f, 0.0f, 0.0f };
    const Float3 through = Normalize(Cross(axis, across));
    const float rb = s.bundleRadius;
    const float lambda = s.braidPeriod;
    const float braidEnd = s.braidLength - s.tuftLength; // the end tie
    // A three-strand braid's centre lines: bundle b at phase 2 pi b / 3, a figure of eight across (amplitude 1.6 rb) and
    // through (0.8 rb) at twice the rate; gathered at the nape (each bundle at 0.6 of the tie's radius around it) and
    // drawn together at the end tie.
    const std::uint32_t rodSegments = 64u;
    Float3 gathered[3];
    std::vector<Float3> rods[3];
    for (std::uint32_t b = 0; b < 3u; ++b) {
        const float phase = kTwoPi * static_cast<float>(b) / 3.0f;
        gathered[b] = across * (0.6f * s.tieRadius * std::cos(phase + 1.5707963f)) + through * (0.6f * s.tieRadius * std::sin(phase + 1.5707963f));
        for (std::uint32_t k = 0; k <= rodSegments; ++k) {
            const float d = s.braidLength * static_cast<float>(k) / static_cast<float>(rodSegments);
            const float x = d / lambda;
            const Float3 weave = across * (1.6f * rb * std::sin(kTwoPi * x + phase)) + through * (0.8f * rb * std::sin(2.0f * kTwoPi * x + 2.0f * phase));
            const float ramp = std::clamp(d / (0.5f * lambda), 0.0f, 1.0f);
            const float close = std::clamp((d - (braidEnd - 0.5f * lambda)) / (0.5f * lambda), 0.0f, 1.0f);
            const Float3 offset = Lerp(Lerp(gathered[b], weave, ramp * ramp * (3.0f - 2.0f * ramp)), gathered[b] * 0.4f, close * close * (3.0f - 2.0f * close));
            rods[b].push_back(tieCenter + axis * d + offset);
        }
        GroomBundle bundle;
        bundle.rod = rods[b];
        bundle.radius = rb;
        bundle.fibreCount = s.bundleFibres;
        bundle.bondingExponent = s.bundleBonding;
        bundle.guideStrand = static_cast<std::int32_t>(b);
        groom.bundles.push_back(bundle);
    }
    // Rotation-minimizing (Bishop) frames along each rod, from (across, through) at its root: the members' offsets.
    std::vector<Float3> frameA[3], frameB[3];
    for (std::uint32_t b = 0; b < 3u; ++b) {
        Float3 t = Normalize(rods[b][1] - rods[b][0]);
        Float3 u = Normalize(across - t * Dot(across, t));
        for (std::uint32_t k = 0; k <= rodSegments; ++k) {
            const Float3 next = Normalize(rods[b][std::min(k + 1u, rodSegments)] - rods[b][k == rodSegments ? k - 1u : k]);
            u = Normalize(u - next * Dot(u, next));
            frameA[b].push_back(u);
            frameB[b].push_back(Cross(next, u));
            t = next;
        }
    }
    const float lift = 0.03f * s.capRadius; // above the collision margin (2 mm on a 9 cm head)
    for (std::uint32_t strand = 0; strand < s.strandCount; ++strand) {
        Random random(s.seed, strand);
        const std::uint32_t b = strand % 3u;
        const float r = 0.8f * rb * std::sqrt(random.Next());
        const float angle = kTwoPi * random.Next();
        const Float2 offset{ r * std::cos(angle), r * std::sin(angle) };
        std::vector<Float3> points;
        const Float3 join = rods[b][0] + frameA[b][0] * offset.x + frameB[b][0] * offset.y;
        AppendScalpPath(points, s, random, tieCenter, join);
        const std::size_t scalpCount = points.size();
        const float scalpArc = ArcLength(points, scalpCount);
        groom.strandTies.push_back(0);
        groom.strandTieArcLengths.push_back(scalpArc);
        groom.strandBundles.push_back(static_cast<std::int32_t>(b));
        groom.strandBundleArcLengths.push_back(scalpArc);
        groom.strandBundleOffsets.push_back(offset);
        // The member along its rod, ending somewhere in the tuft.
        const std::uint32_t last = rodSegments - static_cast<std::uint32_t>(static_cast<float>(rodSegments) * (s.tuftLength / s.braidLength) * 0.8f * random.Next());
        for (std::uint32_t k = 1; k <= last; ++k) points.push_back(KeepOutside(rods[b][k] + frameA[b][k] * offset.x + frameB[b][k] * offset.y, s, lift));
        groom.positions.insert(groom.positions.end(), points.begin(), points.end());
        AppendWidths(groom, s, points.size());
        groom.strandPointOffsets.push_back(static_cast<std::uint32_t>(groom.positions.size()));
    }
    // Ties: the nape (on the transform, every strand), then along the rods every third of a period (free: the three rods
    // kept together where the bundles cross) and at the braid's end. A free tie's radius is how far its members are from
    // their centroid at rest, and 15% more.
    GroomTie nape;
    nape.center = tieCenter;
    nape.axis = axis;
    nape.radius = s.tieRadius;
    groom.ties.push_back(nape);
    std::vector<float> rodArc[3];
    for (std::uint32_t b = 0; b < 3u; ++b) {
        rodArc[b].push_back(0.0f);
        for (std::uint32_t k = 1; k <= rodSegments; ++k) rodArc[b].push_back(rodArc[b].back() + Length(rods[b][k] - rods[b][k - 1u]));
    }
    std::vector<float> distances;
    if (s.crossTies) {
        for (float d = lambda / 3.0f; d < braidEnd - 0.5f * lambda; d += lambda / 3.0f) distances.push_back(d);
    }
    distances.push_back(braidEnd);
    for (const float d : distances) {
        const float k = d / s.braidLength * static_cast<float>(rodSegments);
        const std::uint32_t k0 = std::min(static_cast<std::uint32_t>(k), rodSegments - 1u);
        const float f = k - static_cast<float>(k0);
        GroomTie tie;
        tie.axis = axis;
        tie.attach = GroomTieAttach::Free;
        Float3 at[3];
        for (std::uint32_t b = 0; b < 3u; ++b) {
            at[b] = Lerp(rods[b][k0], rods[b][k0 + 1u], f);
            tie.center = tie.center + at[b] * (1.0f / 3.0f);
            tie.bundles.push_back({ b, rodArc[b][k0] + (rodArc[b][k0 + 1u] - rodArc[b][k0]) * f });
        }
        float radius = 0.0f;
        for (const Float3 p : at) radius = std::max(radius, Length(p - tie.center));
        tie.radius = 1.15f * radius + 0.1f * rb;
        groom.ties.push_back(tie);
    }
    groom.pins.push_back(GroomPin{ 0, 0.0f, -1.0f });
    return groom;
}

GroomSource GenerateProceduralGroom(const ProceduralGroomSettings& settings, ProceduralGroomShape shape)
{
    switch (shape) {
    case ProceduralGroomShape::Ponytail: return GeneratePonytail(settings);
    case ProceduralGroomShape::Braid: return GenerateBraid(settings);
    default: return GenerateGroomOnSphereCap(settings);
    }
}

} // namespace br::hair
