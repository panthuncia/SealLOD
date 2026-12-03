#pragma once

#include "Hair/GroomSource.h"
#include "Hair/GroomVariation.h"
#include "Hair/HairGPUTypes.h"
#include "Hair/HairMath.h"
#include "Hair/HairRod.h"

#include <array>
#include <cstdint>
#include <span>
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

    // Step S4f (defaults from step S5): the guides' own geometry (BuiltGroom::guideRestPoints). 0: a guide is its strand's
    // points (its cluster's vertex level). Above 0: each guide is its source strand reduced to this many segments a curl
    // turn (turns counted on the strand smoothed by guideSmoothing Laplacian passes, root, first point and tip held), at
    // least guideMinSegments and at most HAIR_MAX_GUIDE_SEGMENTS, by taking the points nearest equal arc lengths of the
    // smoothed strand (a curl: one turn or more) or of the source (less); a source with no more segments than that is its
    // own guide as authored. A curl's hairpins are no longer
    // a guide's segments, and a loose curl no longer takes the render strand's resolution. Render strands follow their
    // guides by curve parameter, so they keep their own shape.
    float guideSegmentsPerTurn = 6.0f;
    std::uint32_t guideMinSegments = 8u;
    std::uint32_t guideSmoothing = 4u;
    // Step S4f: the guide set by shape (0: the first maxGuideCount ranks, roots alone). Above 0, and when the source flags
    // no guides, the guides are maxGuideCount strands chosen by farthest-point sampling in (root, this weight times the
    // strand's shape: its points at a quarter, half, three quarters and the tip, less its root): denser where nearby
    // strands differ, sparser where they are alike. They are flagged and ranked first, so the levels work as before.
    float guideSelectShapeWeight = 0.0f;
    // Step S4f (default 1 from step S5): binding by shape (0: the three nearest guide roots). Above 0, a strand binds to the three guides nearest it
    // in (root, this weight times shape) among those within three times its third-nearest root's distance: a strand keeps
    // to the guides of its clump.
    float guideBindShapeWeight = 1.0f;

    // The guides' physical material (HairRod.h), kept in the built groom as it is.
    GroomPhysicalMaterial material;

    // Step S6: seeded, spatially correlated variation of the guides' material and of the strands' curl
    // (GroomVariation.h; none by default). The curl is varied in the source before anything is built from it; the
    // material goes into every guide's rows (HairGuideRodRest stiffness, friction, mass), before the rest state.
    GroomVariationSettings variation;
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
    // Step S4f: each guide's rest points, groom space, guide by guide in rank order (rows parallel to guideRodRest), and
    // each guide's point count. Without GroomBuildSettings::guideSegmentsPerTurn, a guide's strand's points as decoded.
    std::vector<Float3> guideRestPoints;
    std::vector<std::uint32_t> guidePointCounts;
    // The guides' physical material, in SI (HairRod.h): the rod solver's compliances, friction and drag come from it.
    GroomPhysicalMaterial material;
    // Step S7: the rig as built (HairGPUTypes.h): ties, each guide's constraints (by rank; empty for a groom without a
    // rig) and bundles.
    std::vector<HairTie> ties;
    std::vector<HairGuideConstraint> guideConstraints;
    std::vector<HairBundle> bundles;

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
// `perGuide` (when given): each guide's inverse statistics as they ended (resized to the guide count).
RodInverseApplyStats ApplyRodInverse(BuiltGroom& groom, std::span<const RodCollider> colliders, const RodInverseSettings& settings,
    const RodStabilitySettings* stability, std::vector<RodInverseStats>* perGuide = nullptr);

// Step S17e: the fast solver's sag-free rest state of every guide (SolveFastRest, HairFastRest.cpp), for the groom's material, from
// the rows' stiffness as built (step S6's variation; so before ApplyRodStiffening and ApplyRodInverse change it), stiffened to its
// bounds: by guide row (BuiltGroom::guideRodRest's), the multipliers (`bend`) and the rows' stiffness factor (1 for none). As the rod's,
// a guide with pins is solved from its last pin on (GuideRestStart). Not kept in the .groom file: it is computed at load.
struct FastRestApplyStats {
    std::uint32_t guides = 0u;
    std::uint32_t rows = 0u;           // rows that bend (points >= 2)
    std::uint32_t stiffenedRows = 0u;  // rows stiffened to the bound
    float largestFactor = 1.0f;
    float largestShift = 0.0f;         // the largest move asked, over its segment (before stiffening)
    float forceResidualMax = 0.0f;     // m/s^2
    float seconds = 0.0f;
};
FastRestApplyStats ApplyFastRest(const BuiltGroom& groom, float metresPerUnit, std::vector<Float3>& bend, std::vector<float>& stiffness);

// One guide's rest state as ApplyRodInverse solves it (without the stability check): the inverse, and with
// settings.stiffenToBounds its rows stiffened where a rest move is past a bound and solved again (up to three passes).
// `stiffness` (by point, 1 for none) is where it starts and holds the factors after; `largest` the largest one taken.
bool SolveGuideRestState(std::span<const Float3> points, Float3 normal, std::span<const RodCollider> colliders, const RodInverseSettings& settings,
    std::vector<float>& stiffness, RodRest& rest, RodInverseStats& stats, float* largest = nullptr);

// A guide's points (groom space, root first) as the GPU decodes them, and its first row in BuiltGroom::guideRodRest.
std::vector<Float3> GuideRestPoints(const BuiltGroom& groom, std::uint32_t rank);
// Step S7: the first point of a guide's rest state: its points before it are pinned (HairGuideConstraint::pins) and hold
// nothing up, so the rest state is solved for the guide from here on, this point and the next as its kinematic root.
// 0 for a guide without pins past point 1.
std::uint32_t GuideRestStart(const BuiltGroom& groom, std::uint32_t rank);
inline bool GuideMaskBit(const uint* mask, std::uint32_t point)
{
    return point >= 2u && point < 66u && ((mask[(point - 2u) / 32u] >> ((point - 2u) & 31u)) & 1u) != 0u;
}
inline void SetGuideMaskBit(uint* mask, std::uint32_t point)
{
    if (point >= 2u && point < 66u) mask[(point - 2u) / 32u] |= 1u << ((point - 2u) & 31u);
}
std::vector<std::size_t> GuideRestRows(const BuiltGroom& groom); // by rank, plus the total at the end

// Step S6 (GroomVariation.cpp): writes each guide's varied material into its rows (BuildGroom does when the settings ask
// for it). `sourceStrands`: built strand -> source strand (GroomBuildInfo), which keys each strand's own draw.
void ApplyGuideMaterialVariation(BuiltGroom& groom, std::span<const std::uint32_t> sourceStrands, const GroomVariationSettings& settings);

// The guides' material factors as their rows hold them (the stiffness factor a guide's smallest over its rows: stiffening
// to the bounds raises some rows): smallest, 5th percentile, median, 95th percentile, largest.
struct GroomVariationStats {
    std::uint32_t guides = 0u;
    float stiffness[5] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    float friction[5] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    float mass[5] = { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
};
GroomVariationStats DescribeGuideVariation(const BuiltGroom& groom);

// FNV-1a over the points, the strand records, the guides' rest points and rows: equal for equal grooms (step S6's
// repeatability check between the CPU tool and the runtime).
std::uint64_t BuiltGroomChecksum(const BuiltGroom& groom);

// Checks array sizes and that every index in the groom is in range (clusters partition the strands, strands fit the
// point array, guides reference the level below). Returns an empty string when consistent, otherwise the first
// problem. The .groom loader runs this on everything it reads.
std::string ValidateBuiltGroom(const BuiltGroom& groom);

// The fibre length each guide point stands for (step S5): every render strand's length, shared among the guides it is
// bound to by its weights, and each guide's share spread over its points by the arc length about them (half of each
// segment beside a point). The groom's total is the length of all its strands whatever its guide count, and every guide
// keeps its share whether it is simulated or evaluated: the grid's mass does not change with the guides or their LOD.
// One value per row of BuiltGroom::guideRestPoints. Step S6: times the row's mass factor (HairGuideRodRest::mass), so in
// fibres of the groom's mean cross-section.
std::vector<float> GuideFibreLengths(const BuiltGroom& groom);

// Stage 4 M3 (docs/hair.md, "Anisotropic porous coupling (M3)"): how well each guide point's direction stands for the
// direction of the fibres it stands for, a = <cos^2> of the angle between each drawn strand's segments and the strand's
// interpolated guide direction there (its guides' tangents at the same curve parameter, by its weights), the mean over the
// strands bound to the guide by weight times segment length. A guide is a smoothed centre line of its strands (a curl's
// axis), so its own tangent alone would make curly hair look aligned; the grid splats each guide point's fibre volume as
// a t t^T + (1 - a) / 2 (I - t t^T) (fibres spread evenly round it). One value per row of BuiltGroom::guideRestPoints, 1
// where no strand is bound. The tangent of row i is toward it from the row before (row 0: toward row 1), as the shaders take it.
std::vector<float> GuideFibreAlignments(const BuiltGroom& groom);

// Step S10b (docs/hair.md, "Guide contacts"): each guide's lock radius, in the groom's units: the spread of the drawn strands
// bound to it about it, the root mean square by binding weight of the distance from a strand's point at a quarter, a half
// and three quarters of its arc to the guide's point at the same share of the guide's arc. Two guides touch when their
// closest points come within the sum of their radii. One value per rank; 0 where no strand is bound. With every guide
// simulated it is the lock a guide stands for; fewer simulated guides stand for wider locks (the runtime scales it).
std::vector<float> GuideContactRadii(const BuiltGroom& groom);

// Step S10a (docs/hair.md, "Physical drag and media (M0)"): the drag's exposure, measured from the groom's own fibre spacing
// (the method of tools/hair_exposure_probe.py). A guide stands for a lock of N fibres of diameter d; the air reaches the
// fibres of a lock less than it reaches N separate ones because fibres in line shadow each other. For sampled points along
// the drawn strands, a disk across the strand of the lock's envelope radius (`lockRadius`: N fibres at half packing,
// r sqrt(2 N)) collects the drawn fibres that cross it within 37 degrees of the strand's direction (each strand once, the
// sampled one included); seen broadside in two directions across the strand, the union of their projected widths over the
// sum of the widths is the share of the fibres' frontal area the air meets (the silhouette). The exposure of a sample is the
// mean of its two silhouettes, 1 for a fibre alone; a guide's is the mean over the samples of the strands bound to it, by
// binding weight. Form drag goes with frontal area, so the exposure scales the drag; it does not change the fibres' mass or
// volume. Lengths are the groom's times `metresPerUnit`. Every `strandStride`-th strand is sampled at a quarter, a half and
// three quarters of its points. Depends on the drawn strands only, not the guide count or any LOD.
struct GroomExposure {
    std::vector<float> guideExposure; // by rank; the groom's mean where no sample is bound
    float mean = 1.0f;                // over the samples
    float silhouetteP10 = 1.0f, silhouetteP50 = 1.0f, silhouetteP90 = 1.0f;
    float countP10 = 1.0f, countP50 = 1.0f, countP90 = 1.0f, countMax = 1.0f; // aligned fibres in a disk
    std::uint32_t samples = 0u;
    double seconds = 0.0;
};
GroomExposure GroomDragExposure(const BuiltGroom& groom, float fibreDiameter, float lockRadius, float metresPerUnit, std::uint32_t strandStride = 4u);

// A guide's own geometry (GroomBuildSettings::guideSegmentsPerTurn, step S4f): its source strand smoothed and resampled.
void ResampleGuide(const GroomSource& source, std::uint32_t strand, const GroomBuildSettings& settings, std::vector<Float3>& positions);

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
