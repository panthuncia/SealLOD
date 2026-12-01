#ifndef BR_HAIR_GPU_TYPES_H
#define BR_HAIR_GPU_TYPES_H

// Groom structs shared by the CPU builder and the hair shaders. This one file is meant to compile as both C++ and
// HLSL: the struct bodies use only HLSL spellings (uint, float, float3, fixed arrays), and everything C++-only sits
// behind __cplusplus. Layout is the HLSL structured-buffer layout: 4-byte scalars, no implicit padding, so every
// struct is padded by hand to a multiple of 16 bytes.
//
// First drafts for the POC: the builder step may change them. Indices are groom-relative.

#ifdef __cplusplus
#include "Hair/HairMath.h"

#include <cstdint>

namespace br::hair {

using uint = std::uint32_t;
using float3 = Float3;
#endif

#define HAIR_INVALID_INDEX 0xFFFFFFFFu
#define HAIR_MAX_STRANDS_PER_CLUSTER 64u
#define HAIR_AGGREGATE_CONTROL_POINT_COUNT 4u
#define HAIR_MAX_VERTEX_LEVEL 10u // strands have at most 2^10 + 1 points
// A guide has at most this many segments (the rod solver keeps a point bit mask in a uint2: 65 points; step S4f).
#define HAIR_MAX_GUIDE_SEGMENTS 64u

// One spatial cluster of up to HAIR_MAX_STRANDS_PER_CLUSTER strands, stored sorted by rank.
// A view draws ceil(l * (strandCount + randomOffset)) of them, l in (0,1].
struct HairClusterHeader {
    float3 boundsCenter; // bounding sphere and box share a centre, in groom rest space; they bound strand centrelines
    float boundsRadius;
    float3 boundsExtent; // box half-extents
    uint strandOffset;   // first HairStrandRecord of the cluster
    float3 quantizationOrigin; // position = quantizationOrigin + quantizationScale * (uint16 xyz)
    uint strandCount;
    float3 quantizationScale;
    float randomOffset; // delta_c in [0,1): staggers strand drops between clusters
    uint vertexLevel;   // k: every strand of the cluster has 2^k + 1 points
    uint parentIndex;   // reserved for a culling hierarchy; HAIR_INVALID_INDEX in the flat POC list
    uint pad0;
    uint pad1;
};

// One render strand. Its root binding is the HairRootBinding at the same index.
struct HairStrandRecord {
    uint pointOffset; // first HairPackedPoint of the strand; it has 2^vertexLevel + 1 of them (see its cluster)
    uint rank;        // global progressive rank, 0 = kept longest
    float width;      // widest diameter along the strand, before LOD width scaling
    uint guideIndices[3]; // guide-capable strands (by rank) this strand interpolates from, HAIR_INVALID_INDEX when unused
    float guideWeights[3]; // sum to 1; a guide-capable strand binds to itself with weight 1
    uint clusterIndex;
    // Step S7: where the strand meets its tie or bundle, as a share of its arc length (0: not tied). A render strand bound
    // to tied guides samples a guide at its own curve parameter mapped piecewise, [0, tieParameter] onto the guide's
    // [0, HairGuideConstraint::tieParameter] and the rest onto the rest, so that its tie crossing meets the guide's.
    float tieParameter;
    uint bundle; // step S7: its bundle (BuiltGroom::bundles), HAIR_INVALID_INDEX for none
};

// Step S7: ties, pins and bundles (docs/hair.md, "Ties, bundles and braids (S7)").
// A tie is a ring at a point of the groom (groom rest space) that holds the guides' points at it. Attached to the groom's
// transform (HAIR_TIE_ATTACH_TRANSFORM) the ring moves with the root frame and holds each member's tie point at its
// rigid pose: locked, the point is held as a pin; sliding, it may move along the ring's axis when the pull on it is
// more than the friction of the ring's grip. A free tie (HAIR_TIE_ATTACH_FREE) moves with its members: their tie points
// are kept within `radius` of their centroid, the ring having no mass of its own.
#define HAIR_TIE_MODE_LOCKED 0u
#define HAIR_TIE_MODE_SLIDING 1u
#define HAIR_TIE_ATTACH_TRANSFORM 0u
#define HAIR_TIE_ATTACH_FREE 1u
#define HAIR_MAX_TIES 32u // per groom: a per-instance bit mask releases them (hair.tie)
// The most member guides a free tie has: they share one wave of the simulate pass (32 lanes).
#define HAIR_MAX_FREE_TIE_MEMBERS 32u

struct HairTie {
    float3 center; // groom rest space
    float radius;  // the ring's inner radius (a free tie: how far a member's tie point may be from the members' centroid)
    float3 axis;   // unit, the direction the tied hair leaves the ring
    uint mode;     // HAIR_TIE_MODE_*
    uint attach;   // HAIR_TIE_ATTACH_*
    float staticFriction;  // sliding: Coulomb's coefficients of the ring on the hair
    float kineticFriction;
    // Sliding: the ring's grip, the normal force it presses each member with, over the guides' linear density (N per kg/m,
    // m^2/s^2): a member's friction bound is staticFriction * grip / (segment length), an acceleration of its tie point.
    float grip;
};

// Step S7: one guide's constraints, indexed by rank. `pins`: bit i - 2 of a uint2 for point i (as the rod solver's masks;
// points 0 and 1 are always kinematic): pinned points are held on their rigid pose (the root frame's) as the kinematic
// points are. `tiePoints`: the guide's points held by ties, the same bits; the k-th of them (root first) is held by tie
// `tie + k` (a guide's ties are consecutive; `tie` is HAIR_INVALID_INDEX for none). Releasing a tie (hair.tie) releases
// the pins of its members. `tieParameter`: the share of the guide's points at which the render strands bound to it meet
// their tie or bundle (HairStrandRecord::tieParameter; 0 for a bundle's rod, whose root is where its members join it).
// `radius`: a bundle's centre rod collides at the collision margin plus this.
struct HairGuideConstraint {
    uint pins[2];
    uint tiePoints[2];
    uint tie;
    float tieParameter;
    float radius;
    uint pad0;
};

// Step S7: a bundle, a centre rod standing for its member strands. Its guide is one member (guideRank) whose own geometry
// (BuiltGroom::guideRestPoints) is the rod; every member is bound to that guide alone, and follows it around the rod's
// material frames.
struct HairBundle {
    uint guideRank;
    uint memberCount;
    float radius;
    float stiffness; // the rod's rows' stiffness factor over the groom's material (HairGuideRodRest::stiffness)
};

// One strand point, quantized in its cluster's frame:
//   position = quantizationOrigin + quantizationScale * float3(xy & 0xFFFF, xy >> 16, zw & 0xFFFF)
//   diameter = strand width * (zw >> 16) / 65535
struct HairPackedPoint {
    uint xy;
    uint zw;
};

// Simulation binding of one guide-capable strand (the first Gmax ranks), indexed by rank. The groom's
// guide-strand-index array maps the same index to the strand's HairStrandRecord.
// Guide g at level k is simulated when sFrac >= level + randomOffset; otherwise it is interpolated from its parents.
struct HairGuideBinding {
    uint level;            // 0 = coarsest; level 0 guides have no parents
    uint parentIndices[3]; // guide-capable strands in level - 1, HAIR_INVALID_INDEX when unused
    float parentWeights[3];
    float randomOffset; // delta_g in [0,1): promotes guides one at a time
};

// The rod solver's sag-free rest state of one guide point (HairRod.h): one row per point of every guide, guide by guide
// in rank order (the offsets of the runtime's HairGuidePointRange). Row j (j >= 2) holds what holds point j's part of
// the groomed shape up under the build gravity (9.81 m/s^2 along the groom's -Y), per unit point mass: `bend`, the
// multiplier of point j's bend rows at rest as a groom-space vector (the solver's rest offset of point j from its parent
// is moved by the bend compliance times it, turned with the strand), `tension`, the tension of segment (j-1, j),
// positive pulling, and `twist`, the twist multiplier of joint j-1 (between segments j-2 and j-1) per radian, which sets
// the joint's rest twist. `stiffness` multiplies the bend and twist stiffness of point j's rows (local stiffening, step
// S4a: ApplyRodStiffening in GroomBuilder.h; the inverse's stiffening to its bounds; and since step S6 the guide's varied
// material, which can be below 1); 0 means 1. Step S6 (GroomVariation.h), the same in every row of a guide, 0 meaning 1:
// `friction`, the factor on the guide's static and kinetic friction (the simulate pass reads its first row's), and
// `mass`, the factor on the mass the guide brings to the collective grid (its fibres' radius squared; GuideFibreLengths).
// Rows 0 and 1 (the root's kinematic points) have no bend, tension or twist. (The two step S6 fields were padding, zero:
// a file written before reads as unvaried.)
// Step S10a: since then two halves (f16): the alignment low, the row's guide's drag exposure high (GroomDragExposure;
// HairRodRestAlignment / HairRodRestExposure in hairCommon.hlsli).
// Stage 4 M3: in the GPU's copy (Hair.GuideRodRest) `mass` holds the row's fibre alignment instead (GuideFibreAlignments in
// GroomBuilder.h: <cos^2> between the fibres and the guide's direction, for the grid's orientation tensor); the mass factor is
// already in Hair.GuideRestPoints' w, and no shader reads it as a mass.
struct HairGuideRodRest {
    float3 bend;
    float tension;
    float twist;
    float stiffness;
    float friction;
    float mass;
};

// Attachment of one strand root to the skinned scalp, transferred at import from the nearest scalp triangle.
struct HairRootBinding {
    uint joints[4];
    float weights[4];
    float3 restPosition;
    uint triangleIndex; // nearest scalp triangle, HAIR_INVALID_INDEX without a scalp mesh; unused until morph targets
    float3 restNormal;  // unit
    float barycentricU; // root = a + (b - a) * u + (c - a) * v on that triangle
    float3 restTangent; // unit, perpendicular to restNormal
    float barycentricV;
};

struct HairAggregateControlPoint {
    float3 position; // on the cluster centreline, groom rest space
    float pad0;
    float3 axisMajor; // PCA cross-section ellipse: direction scaled by the semi-axis length (two standard deviations)
    float pad1;
    float3 axisMinor;
    float pad2;
};

// Aggregate of a cluster's strands (Huang et al. 2025): what the LOD metric and a later far tier read.
struct HairClusterAggregate {
    HairAggregateControlPoint controlPoints[HAIR_AGGREGATE_CONTROL_POINT_COUNT]; // root to tip
    uint strandCount;
    float density; // strands per unit cross-section area (mean over the control points), 0 when the area is 0
    uint pad0;
    uint pad1;
};

#ifdef __cplusplus
static_assert(sizeof(HairClusterHeader) == 80u);
static_assert(sizeof(HairStrandRecord) == 48u);
static_assert(sizeof(HairPackedPoint) == 8u); // the one exception to the 16-byte rule: a plain two-uint stream
static_assert(sizeof(HairGuideBinding) == 32u);
static_assert(sizeof(HairRootBinding) == 80u);
static_assert(sizeof(HairGuideRodRest) == 32u);
static_assert(sizeof(HairAggregateControlPoint) == 48u);
static_assert(sizeof(HairTie) == 48u);
static_assert(sizeof(HairGuideConstraint) == 32u);
static_assert(sizeof(HairBundle) == 16u);
static_assert(sizeof(HairClusterAggregate) == 208u);

} // namespace br::hair
#endif

#endif // BR_HAIR_GPU_TYPES_H
