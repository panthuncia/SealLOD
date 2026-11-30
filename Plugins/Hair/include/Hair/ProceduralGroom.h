#pragma once

#include "Hair/GroomSource.h"

#include <cstdint>
#include <span>
#include <vector>

namespace br::hair {

enum class ProceduralHairStyle {
    Straight,
    Wavy,  // planar sine around the growth direction
    Curly, // helix around the growth direction
};

// A capsule from a to b (a sphere when a == b) that a drooping strand stays outside of.
struct ProceduralObstacle {
    Float3 a{};
    Float3 b{};
    float radius = 0.0f;
};

// Test-fixture grooms. Lengths are in the caller's units; the defaults are metres on a head-sized sphere.
// Strand i depends only on (seed, i), so the same seed with a larger strand count extends the same groom.
struct ProceduralGroomSettings {
    std::uint32_t strandCount = 1000u;
    std::uint32_t pointsPerStrand = 17u; // at least 2
    ProceduralHairStyle style = ProceduralHairStyle::Straight;
    std::uint32_t seed = 1u;

    float strandLength = 0.25f;
    float lengthVariation = 0.2f; // each strand is shortened by up to this fraction
    float rootWidth = 0.00008f;
    float tipWidth = 0.00002f;
    float waveAmplitude = 0.01f; // wave height or curl radius
    float waveCount = 4.0f;      // waves or curl turns along the strand

    // Gravity droop. 0 keeps the strands straight along the surface normal. Above 0 the growth direction turns toward
    // droopDirection along the strand, by about `droop` radians' worth of pull over its length: around 3, a strand that
    // starts sideways ends up hanging. A drooping strand stays outside the sphere (GenerateGroomOnSphereCap) or on the
    // outer side of its root's face (GenerateGroomOnTriangles).
    float droop = 0.0f;
    Float3 droopDirection{ 0.0f, -1.0f, 0.0f };

    // The angle a strand leaves the surface at, above it. 90 degrees grows along the normal (as before). Lower, the strand
    // starts toward combDirection laid onto the surface at its root (where that has no length, a direction of its own):
    // with droop, hair that lies on the scalp near the root and follows the head, as combed hair does.
    float exitAngleRadians = 1.57079632679f;
    Float3 combDirection{ 0.0f, -1.0f, 0.0f };

    // Bodies a drooping strand stays outside of besides its own surface (the shoulders and torso under a head): it lies on
    // them a little above their surface, as on the sphere, so the groomed shape does not pass through them.
    std::vector<ProceduralObstacle> obstacles;

    // Sphere cap (GenerateGroomOnSphereCap only): roots are uniform on the part of the sphere within capAngle of
    // capAxis. The default is the upper hemisphere.
    Float3 capCenter{ 0.0f, 0.0f, 0.0f };
    Float3 capAxis{ 0.0f, 1.0f, 0.0f };
    float capRadius = 0.1f;
    float capAngleRadians = 1.57079632679f;

    // Step S7: hairstyles with a rig (GeneratePonytail, GenerateBraid), on the cap's sphere (the head). Hair from the cap is
    // laid over the scalp to a tie at tieDirection (from the centre), tieDistance from the centre; the tail leaves the
    // ring along tailDirection and droops (droop, droopDirection) for strandLength, fanning out by tailSpread. Obstacles
    // as above (the neck).
    Float3 tieDirection{ 0.0f, 0.35f, 1.0f };
    float tieDistance = 0.12f;
    float tieRadius = 0.012f;
    Float3 tailDirection{ 0.0f, -0.3f, 1.0f };
    float tailSpread = 1.5f;
    GroomTieMode tieMode = GroomTieMode::Locked;
    GroomTieAttach tieAttach = GroomTieAttach::Transform;
    float tieStaticFriction = 0.4f;
    float tieKineticFriction = 0.3f;
    float tieGrip = 2.0f;       // N a member guide
    bool pinScalp = true;       // the hair between the root and the tie is pinned (pulled taut over the scalp)
    std::uint32_t scalpPoints = 12u; // points before the tie (pointsPerStrand: after it)
    std::uint32_t guideCount = 32u;  // ponytail: the first this many strands are flagged as guides
    // The braid (GenerateBraid): three bundles of strandCount / 3 strands from a tie at the nape (the tie above), each a centre
    // rod of bundleRadius woven with period braidPeriod for braidLength along tailDirection, tied together every third of a
    // period (free ties) and at the end, with a tuft of tuftLength after it.
    float bundleRadius = 0.007f;
    float braidPeriod = 0.05f;
    float braidLength = 0.3f;
    float tuftLength = 0.04f;
    float bundleFibres = 3000.0f;
    float bundleBonding = 1.5f;
    bool crossTies = true;
};

// Which generator GenerateProceduralGroom runs.
enum class ProceduralGroomShape { SphereCap, Ponytail, Braid };

// Strands grow along the sphere normal at their root, and droop from there when settings.droop is set.
GroomSource GenerateGroomOnSphereCap(const ProceduralGroomSettings& settings);

// Roots are scattered uniformly by area over a triangle list and strands grow along the face normal
// (counter-clockwise winding). Returns an empty groom when the indices are not a valid triangle list over
// `positions` or the mesh has no area.
GroomSource GenerateGroomOnTriangles(const ProceduralGroomSettings& settings,
                                     std::span<const Float3> positions,
                                     std::span<const std::uint32_t> indices);

// Step S7: a ponytail (one tie, the tail's strands its members, guides the first settings.guideCount strands) and a braid
// (three bundles with centre rods, ties along them; the bundles' guides are their rods). Both fill the source's rig.
GroomSource GeneratePonytail(const ProceduralGroomSettings& settings);
GroomSource GenerateBraid(const ProceduralGroomSettings& settings);
GroomSource GenerateProceduralGroom(const ProceduralGroomSettings& settings, ProceduralGroomShape shape);

} // namespace br::hair
