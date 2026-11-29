#pragma once

#include "Hair/GroomSource.h"
#include "Hair/HairGPUTypes.h"
#include "Hair/HairMath.h"
#include "Hair/HairRod.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace br::hair {

// The skinned surface the roots attach to. Triangle list, counter-clockwise front faces, same space and units
// (metres) as the groom.
struct ScalpMesh {
    std::vector<Float3> positions;
    std::vector<std::uint32_t> indices;
    std::vector<std::array<std::uint32_t, 4>> joints; // per vertex
    std::vector<std::array<float, 4>> weights;        // per vertex
};

struct GroomBuildSettings {
    // Strands are resampled to 2^k + 1 points. k is chosen per cluster from how much its strands turn (one segment
    // per maxSegmentAngleRadians, never more segments than the source strand has) and clamped to [min, max].
    std::uint32_t minVertexLevel = 3u;
    std::uint32_t maxVertexLevel = 5u; // at most HAIR_MAX_VERTEX_LEVEL
    float maxSegmentAngleRadians = 0.35f;

    // Guide-capable set: the first maxGuideCount ranks (clamped to the strand count). Level j ends at rank
    // guideLevelBase * 4^j, so the levels hold base, 3 * base, 12 * base, ... guides.
    std::uint32_t maxGuideCount = 4096u;
    std::uint32_t guideLevelBase = 64u;

    // Clusters group strands by root position and by tip offset (tip - root) scaled by this weight.
    float clusterShapeWeight = 0.5f;

    std::uint32_t seed = 1u; // per-cluster and per-guide random offsets

    // The guides' physical material (HairRod.h), kept in the built groom as it is.
    GroomPhysicalMaterial material;
};

// A built groom: exactly the arrays the GPU consumes, plus the guide level table. Everything is in groom rest space,
// in metres.
struct BuiltGroom {
    Float3 boundsMin;
    Float3 boundsMax;

    std::vector<HairClusterHeader> clusters;
    std::vector<HairClusterAggregate> aggregates; // one per cluster
    std::vector<HairStrandRecord> strands;        // cluster by cluster, sorted by rank inside each cluster
    std::vector<HairRootBinding> rootBindings;    // one per strand
    std::vector<HairGuideBinding> guideBindings;  // one per guide-capable strand, indexed by rank
    std::vector<std::uint32_t> guideStrandIndices; // guide (rank) -> index into `strands`
    std::vector<std::uint32_t> guideLevelOffsets;  // level j owns guides [offsets[j], offsets[j + 1]); level count + 1 entries
    std::vector<HairPackedPoint> points;
    // The rod solver's sag-free rest state (HairRod.h): one row per point of every guide, guides in rank order, each
    // guide having its strand's point count.
    std::vector<HairGuideRodRest> guideRodRest;
    // The guides' physical material, in SI (HairRod.h): the rod solver's compliances, friction and drag come from it.
    GroomPhysicalMaterial material;

    std::uint32_t GuideCount() const { return static_cast<std::uint32_t>(guideBindings.size()); }
    std::uint32_t GuideLevelCount() const
    {
        return guideLevelOffsets.empty() ? 0u : static_cast<std::uint32_t>(guideLevelOffsets.size() - 1u);
    }
};

// Build by-products that are not part of the groom.
struct GroomBuildInfo {
    std::vector<std::uint32_t> sourceStrandIndices; // built strand -> strand of the GroomSource
};

// Builds `groom` from `source`. With a scalp mesh each root takes the skin weights of its nearest scalp triangle;
// without one (nullptr) roots bind rigidly to joint 0. Authored closest guides are used for a strand when all of
// them landed in the guide-capable set; otherwise its guides are the nearest roots. Returns false and sets `error`
// (when given) for an inconsistent or empty source, a malformed scalp mesh, or settings out of range; `groom` is
// left empty in that case.
bool BuildGroom(const GroomSource& source,
                const ScalpMesh* scalp,
                const GroomBuildSettings& settings,
                BuiltGroom& groom,
                std::string* error = nullptr,
                GroomBuildInfo* info = nullptr);

// Local stiffening of every guide (step S4a; RodStiffening in HairRod.h, with the groom's material): writes each guide
// row's HairGuideRodRest::stiffness. `metresPerUnit`: metres a groom-space unit (the scale of the entity it will be
// attached to). Returns how many rows were stiffened, over how many, and the largest factor.
struct RodStiffeningStats {
    std::uint32_t stiffenedRows = 0u;
    std::uint32_t rows = 0u;
    float largest = 1.0f;
};
RodStiffeningStats ApplyRodStiffening(BuiltGroom& groom, float metresPerUnit, float safety);

// The rest-state inverse of every guide (step S4b; SolveRodRestInverse in HairRod.h), with the colliders in groom space:
// replaces each guide's rest state, and with `stability` runs the stability check (RodStabilityCheck) on the result and
// writes the local stiffening it needs into HairGuideRodRest::stiffness. Guides run on several threads.
struct RodInverseApplyStats {
    std::uint32_t guides = 0u;
    std::uint32_t contactPoints = 0u;   // guide points that may lean on a collider
    std::uint32_t boundedGuides = 0u;   // guides with a bound or cone limit still violated
    std::uint32_t iterationsMax = 0u;
    float iterationsMean = 0.0f;
    float forceResidualMax = 0.0f;      // m/s^2
    float torqueResidualMax = 0.0f;
    float prestressShareMean = 0.0f;    // bend prestress over the walk's, mean over guides
    float contactShareMean = 0.0f;      // weight carried by the colliders, mean over guides
    float largestShift = 0.0f;
    float inverseSeconds = 0.0f;
    // stiffenToBounds: rows stiffened so that their rest moves fit their bounds, and the largest factor that took.
    std::uint32_t boundStiffenedRows = 0u;
    float boundLargestFactor = 1.0f;
    // The stability check (when asked).
    std::uint32_t checked = 0u;
    std::uint32_t unstable = 0u;        // guides still outside the tolerances at the end (their drift is recorded)
    std::uint32_t stiffenedGuides = 0u;
    std::uint32_t stiffenedRows = 0u;
    std::uint32_t rows = 0u;            // rows that bend (points >= 2)
    float largestFactor = 1.0f;
    float releaseDriftMedian = 0.0f, releaseDriftP95 = 0.0f, releaseDriftMax = 0.0f;       // m, per guide (largest point)
    float perturbedDriftMedian = 0.0f, perturbedDriftP95 = 0.0f, perturbedDriftMax = 0.0f; // m
    float stabilitySeconds = 0.0f;
};
RodInverseApplyStats ApplyRodInverse(BuiltGroom& groom, std::span<const RodCollider> colliders, const RodInverseSettings& settings,
    const RodStabilitySettings* stability);

// Checks array sizes and that every index in the groom is in range (clusters partition the strands, strands fit the
// point array, guides reference the level below). Returns an empty string when consistent, otherwise the first
// problem. The .groom loader runs this on everything it reads.
std::string ValidateBuiltGroom(const BuiltGroom& groom);

// Resamples one source strand to 2^vertexLevel + 1 points evenly spaced by arc length. The first and last points are
// the source's root and tip; widths are interpolated the same way.
void ResampleStrand(const GroomSource& source,
                    std::uint32_t strand,
                    std::uint32_t vertexLevel,
                    std::vector<Float3>& positions,
                    std::vector<float>& widths);

inline std::uint32_t HairStrandPointCount(std::uint32_t vertexLevel) { return (1u << vertexLevel) + 1u; }

inline Float3 DecodeHairPointPosition(const HairClusterHeader& cluster, HairPackedPoint point)
{
    return { cluster.quantizationOrigin.x + cluster.quantizationScale.x * static_cast<float>(point.xy & 0xFFFFu),
             cluster.quantizationOrigin.y + cluster.quantizationScale.y * static_cast<float>(point.xy >> 16u),
             cluster.quantizationOrigin.z + cluster.quantizationScale.z * static_cast<float>(point.zw & 0xFFFFu) };
}

inline float DecodeHairPointWidth(const HairStrandRecord& strand, HairPackedPoint point)
{
    return strand.width * (static_cast<float>(point.zw >> 16u) * (1.0f / 65535.0f));
}

} // namespace br::hair
