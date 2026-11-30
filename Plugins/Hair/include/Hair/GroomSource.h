#pragma once

#include "Hair/HairMath.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace br::hair {

// Step S7: a hairstyle's rig (docs/hair.md, "Ties, bundles and braids (S7)"). Arc lengths are along a strand from its
// root, in the groom's units.
enum class GroomTieMode : std::uint8_t { Locked, Sliding };
enum class GroomTieAttach : std::uint8_t { Transform, Free };

// A ring that holds the strands through it together. Its members are strands (GroomSource::strandTies) or bundles (at an
// arc length along their rods, `bundles`). A strand passes through at most one tie; a rod may pass through several.
// Attached to the groom's transform (the head or bone the groom follows) the ring moves rigidly with it;
// free, it moves with its members.
struct GroomTie {
    Float3 center{};
    Float3 axis{ 0.0f, -1.0f, 0.0f }; // the direction the tied hair leaves the ring
    float radius = 0.01f;
    GroomTieMode mode = GroomTieMode::Locked;
    GroomTieAttach attach = GroomTieAttach::Transform;
    float staticFriction = 0.4f;
    float kineticFriction = 0.3f;
    float grip = 2.0f; // sliding: the normal force the ring presses each member guide with, newtons
    struct BundleMember {
        std::uint32_t bundle = 0u;
        float arcLength = 0.0f; // along the bundle's rod
    };
    std::vector<BundleMember> bundles;
};

// A point range of strands held to the groom's transform: [from, to] in arc length; `to` below 0 means up to the strand's
// tie. `tie` 0 and above: the members of that tie (released with it); -1: every strand.
struct GroomPin {
    std::int32_t tie = -1;
    float from = 0.0f;
    float to = -1.0f;
};

// A centre rod standing for its member strands (GroomSource::strandBundles): simulated as one thick rod with the radius
// and the material of the fibres it holds, the members evaluated around its material frames.
struct GroomBundle {
    std::vector<Float3> rod; // root (where the members join it) to tip
    float radius = 0.008f;
    float fibreCount = 3000.0f;      // fibres the bundle holds (its mass: GroomPhysicalMaterial's fibre, this many)
    float bondingExponent = 1.5f;    // its bend stiffness: fibreCount^b fibres' (GroomPhysicalMaterial::bondingExponent)
    std::int32_t guideStrand = -1;   // the member strand whose guide is the rod; -1: the first member
};

// Importer-neutral groom: what every importer (procedural, .hair, Alembic) produces and the builder consumes.
// Strands are polylines ordered root to tip. Units and space are the source's; nothing here is resampled or sorted.
struct GroomSource {
    // Strand s owns points [strandPointOffsets[s], strandPointOffsets[s + 1]). Size is strand count + 1 (or empty).
    std::vector<std::uint32_t> strandPointOffsets;

    // Per point.
    std::vector<Float3> positions;
    std::vector<float> widths; // strand diameter at the point

    // Optional per point: empty when the source has none.
    std::vector<Float3> colors;

    // Optional per strand: each is empty when the source has none, otherwise one entry per strand.
    std::vector<std::uint8_t> guideFlags;                      // 1 = authored guide (groom_guide)
    std::vector<std::int32_t> groupIds;                        // groom_group_id
    std::vector<Float2> rootUVs;                               // groom_root_uv
    std::vector<std::array<std::int32_t, 3>> closestGuides;    // groom_closest_guides: strand indices, -1 = none
    std::vector<std::array<float, 3>> closestGuideWeights;     // groom_guide_weights

    // Step S7: the rig (docs/hair.md, "Ties, bundles and braids (S7)"). Per-strand arrays are empty or one per strand.
    std::vector<GroomTie> ties;
    std::vector<GroomPin> pins;
    std::vector<GroomBundle> bundles;
    std::vector<std::int32_t> strandTies;          // the tie a strand passes through, -1 none
    std::vector<float> strandTieArcLengths;        // where (arc length from the root)
    std::vector<std::int32_t> strandBundles;       // the bundle a strand is a member of, -1 none
    std::vector<float> strandBundleArcLengths;     // the member's arc length where it joins the rod's root (its parameter)
    std::vector<Float2> strandBundleOffsets;       // its offset in the rod's frame at the root (for checks; its points carry it)

    bool HasRig() const { return !ties.empty() || !bundles.empty() || !pins.empty(); }

    std::uint32_t StrandCount() const
    {
        return strandPointOffsets.empty() ? 0u : static_cast<std::uint32_t>(strandPointOffsets.size() - 1u);
    }
    std::uint32_t PointCount() const { return static_cast<std::uint32_t>(positions.size()); }
    std::uint32_t StrandPointOffset(std::uint32_t strand) const { return strandPointOffsets[strand]; }
    std::uint32_t StrandPointCount(std::uint32_t strand) const
    {
        return strandPointOffsets[strand + 1u] - strandPointOffsets[strand];
    }
};

// Checks array sizes, offsets and that every strand has at least two points. Returns an empty string when the groom
// is consistent, otherwise a description of the first problem.
std::string ValidateGroomSource(const GroomSource& groom);

} // namespace br::hair
