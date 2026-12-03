#pragma once

#include "Hair/HairGPUTypes.h"
#include "Hair/HairMath.h"

#include <memory>
#include <span>
#include <vector>

namespace br::hair {

// The build gravity: rest states are solved for this, along the groom's -Y.
inline constexpr float kRodBuildGravity = 9.81f;

// The physical material of a groom's guides, in SI, from which the rod solver's compliances come (docs/hair.md, "The
// physical material"). A guide stands for `fibreCount` fibres of radius `fibreRadius`: its mass is N times a fibre's, and
// its bend stiffness N^b times a fibre's, b the bonding exponent between 1 (N loose fibres, each bending on its own) and
// 2 (a bonded bundle of N, whose second moment of area goes with N^2): the authored "styling stiffness". Twist goes as
// bend does (GJ / EI = 2 G / E for a round fibre). Friction is Coulomb's against the colliders; drag the rate, per unit
// mass, at which a point's velocity goes to the air's. Kept in the .groom file (GroomFileHeader).
//
// The defaults are today's rod solver (rod_bend_compliance 1e-6 s^2, GJ / EI 0.7): a keratin fibre (E 3.5 GPa, radius
// 40 um, 1300 kg/m^3, G / E 0.35, a Poisson ratio of 3/7) standing for 100 fibres bonded with b = 1.4839, which is
// 9.29e-6 s^2 * 100^(1 - b) = 1.0e-6 s^2. Friction coefficients are recalled for hair on skin, not measured.
struct GroomPhysicalMaterial {
    float fibreRadius = 40.0e-6f;    // m
    float fibreDensity = 1300.0f;    // kg/m^3
    float youngsModulus = 3.5e9f;    // Pa
    float shearRatio = 0.35f;        // G / E
    float fibreCount = 100.0f;       // N, fibres a guide stands for (>= 1)
    float bondingExponent = 1.4839f; // b, in [1, 2]
    float staticFriction = 0.4f;     // mu_s
    float kineticFriction = 0.3f;    // mu_k (<= mu_s)
    float drag = 3.0f;               // 1/s
    // b_t: the twist stiffness goes with N^b_t times a fibre's; 0 (the default) means b. Step S4a: a bundle of loose
    // fibres twisted about its axis twists each fibre on its own (b_t = 1) even where friction between them bonds their
    // bending. (Step S4e did not make 1 the default: at GJ / EI 0.075 the frames' Newton steps stop converging on a strand
    // pulled out of shape; docs/hair.md, "The physical material".)
    float twistBondingExponent = 0.0f;
    float pad1 = 0.0f;
    float pad2 = 0.0f;
    bool operator==(const GroomPhysicalMaterial&) const = default;
};
static_assert(sizeof(GroomPhysicalMaterial) == 48u);

// The material with every field in range (radius, density, modulus, ratio and count positive, b in [1, 2], 0 <= mu_k <=
// mu_s, drag >= 0, b_t 0 or in [1, 2]).
GroomPhysicalMaterial ClampPhysicalMaterial(const GroomPhysicalMaterial& material);

// Stage 4 M0 (docs/hair.md, "Physical drag and media (M0)"): the fluid hair moves through, in SI. Air and water are the
// presets (the writeup's section 5). Buoyancy is the fluid's weight of the fibre's volume; added mass (an option, for
// water) is a cylinder's in potential flow across it, rho_f pi r^2 per length (coefficient 1), and none along it.
struct HairMedium {
    float density = 1.2f;     // rho_f, kg/m^3
    float viscosity = 1.8e-5f; // mu, Pa s
    bool buoyancy = true;
    bool addedMass = false;
    bool operator==(const HairMedium&) const = default;
};
inline constexpr HairMedium kHairMediumAir{ 1.2f, 1.8e-5f, true, false };
inline constexpr HairMedium kHairMediumWater{ 998.0f, 1.0e-3f, true, false };

// What the drag (HairDragShared.h) takes from a material and a medium, per unit mass of one fibre (the guide's N cancels):
// mu / lambda (1/s, lambda = rho_h pi r^2), rho_f d / mu (s/m: Re per m/s), rho_f / rho_h (the share of gravity buoyancy
// takes off), and the added mass across over the fibre's mass (0 without it).
struct HairDragCoefficients {
    float viscousRate = 0.0f;
    float reynoldsPerSpeed = 0.0f;
    float buoyancy = 0.0f;
    float addedMass = 0.0f;
    // Step S10a: the drag's exposure, the share of its fibres' isolated drag a lock takes (GroomDragExposure; hair.medium
    // exposure). It scales the drag rates only (viscousRate's other use, the fibre's mass, is the fibre's own).
    float exposure = 1.0f;
    bool operator==(const HairDragCoefficients&) const = default;
};
HairDragCoefficients DragCoefficientsOf(const GroomPhysicalMaterial& material, const HairMedium& medium);

// What the rod solver takes from a material: its bend rows' compliance at segments of HAIR_ROD_REFERENCE_LENGTH (1 cm),
// rho A l^4 / EI with the guide's mass and stiffness, so N^(1 - b) * 4 rho / (E r^2) * 1e-8 m^4 (s^2), and GJ / EI.
struct RodCompliances {
    float bendCompliance = 0.0f;
    float twistRatio = 0.0f;
};
RodCompliances RodCompliancesOf(const GroomPhysicalMaterial& material);
// The guide's mass per length (kg/m) and its bend stiffness EI (N m^2): N rho pi r^2 and N^b E pi r^4 / 4.
float GuideLinearDensity(const GroomPhysicalMaterial& material);
float GuideBendStiffness(const GroomPhysicalMaterial& material);

// The sag-free rest state of a guide for the `rod` solver (hairRod.hlsli; docs/hair.md, "The rod solver").
//
// The rod solver's constraints at point i >= 2 are four rows over the point, its parent and its grandparent
// (HairRodShared.h): the two bend rows (the rest offset carried by the parent segment's material frame), the stretch row
// of segment (i-1, i) and the twist row of joint i-1. Its frames' turns about their segments are not points: they are
// at the energy's minimum over them (quasistatic twist), so each frame's turn balances the twist rows of its two
// joints against the bend rows whose goal it carries. A strand held at its root is statically determinate, so the solve
// walks from the tip: at point j the twist multiplier of joint j-1 is the
// one of joint j plus the bend torque on frame j-1 (from point j+1's bend rows), then a 3x3 orthonormal system gives
// point j's bend multipliers and its segment's tension from its weight and every other row's force on it. The rest
// frames are the groomed strand's Bishop frames, so at the groomed shape every frame is the identity in groom space and
// every joint's twist is 0.
//
// At run time the rest state moves each rest offset by alpha_b times `bend`, shortens each rest length by the stretch
// rows' compliance times `tension`, and sets each joint's rest twist to alpha_t times `twist`: the groomed shape is then
// the solve's fixed point and the twist step's minimum. All three scale with gravity's magnitude.

struct RodRest {
    std::vector<Float3> bend;    // by point: the bend rows' multipliers as a groom-space vector; zero for j < 2
    std::vector<float> tensions; // by point: segment (j-1, j), positive pulling; zero for j < 2
    std::vector<float> twists;   // by point: joint j-1's twist multiplier (per radian of twist); zero for j < 2
};

// Solves a guide's groom-space points (at least 3) for gravity `gravity` (per unit mass); `fallback` is the root's normal.
bool SolveRodRest(std::span<const Float3> points, Float3 gravity, Float3 fallback, RodRest& rest);

// The largest force per unit mass left at a free point, and the largest generalized force left on a frame's turn,
// when the rest state's multipliers and gravity are added at the groomed shape: what the statics did not balance.
struct RodRestResidual {
    float force = 0.0f;
    float torque = 0.0f;
};
RodRestResidual RodRestResidualAt(std::span<const Float3> points, Float3 gravity, Float3 fallback, const RodRest& rest);

// Local stiffening (step S4a; a build-time criterion, which step S4b's stability check of the inverse replaces): the
// factor each point's rows need on their bend and twist stiffness so that the strand beyond the joint they bend (point
// j's rows bend joint j-1) does not buckle under its own weight. Where the weight W of the strand beyond a joint has its
// centre a height h above the joint, that part leans on the joint like a column on its foot; an upright clamped column
// buckles under its own weight at EI = q L^3 / 7.84 = 0.51 W h^2 (h = L / 2) and under a tip load at EI = 4 P L^2 / pi^2
// = 0.41 W h^2, so the joint needs EI >= 0.5 W h^2. Factor max(1, safety * 0.5 W h^2 / EI) with W and EI the guide's
// (`material`; each segment's mass at its middle), groom-space lengths times `metresPerUnit`, up +Y; 1 where
// h <= 0 (the strand beyond hangs from the joint). Rows 0 and 1 get 1.
std::vector<float> RodStiffening(std::span<const Float3> points, const GroomPhysicalMaterial& material, float metresPerUnit, float safety);

// ---------------------------------------------------------------------------------------------------------------------
// Step S4b: the regularized rest-state inverse and the stability check (HairRodInverse.cpp; docs/hair.md, "The rest
// state").
//
// The inverse (after Takahashi and Batty 2025) solves for the rest state in the rod's own rest parameters, the same
// RodRest the walk above gives (bend, tension and twist multipliers per unit gravity, so the runtime's rest offsets, rest
// lengths and rest twists are compliance times them), and in addition for the reactions of the colliders the groomed
// shape lies on: a point within `contactDistance` of a collider's surface may lean on it with a normal reaction n >= 0
// and a tangential one within static friction of it. A strand held at its root is statically determinate for any loads,
// so for any reactions the walk balances it exactly and its multipliers are linear in the reactions: the force residual
// of Takahashi and Batty's objective is then zero by construction, and what is minimized over the reactions, by
// Gauss-Newton with exact Jacobians, a line search and penalties for the bounds and the friction cone (raised in three
// stages), is the regularizer: the rest change (each joint's rest move over its segment and rest twist in radians, each
// rest length's change over its length) from the plain rest state. Where the head or a shoulder can carry hair it does,
// and the rows carry only what is left. Rest moves the bounds cannot hold are held at them, as the runtime holds them,
// and what that leaves unbalanced is the residual reported. Without colliders it is the walk's answer.

// A capsule in groom space (a sphere when a == b); or (step S8a) a mesh's signed distance field in groom space, built on the
// CPU (HairMeshField.h, which defines RodMeshField), when `field` is set: the inverse then sees the mesh as it sees a capsule
// (its gradient the normal).
struct RodMeshField;
struct RodCollider {
    Float3 a{};
    Float3 b{};
    float radius = 0.0f;
    std::shared_ptr<const RodMeshField> field;
};

struct RodInverseSettings {
    float metresPerUnit = 1.0f;      // groom-space units to metres (the entity's scale)
    float margin = 0.002f;           // m: the runtime's collision margin (hair.sim collision_margin)
    float contactDistance = 0.003f;  // m: points within this of a collider's surface plus the margin may lean on it
    float staticFriction = 0.4f;     // mu_s: how much tangential reaction a normal one allows
    float regularization = 1.0f;     // weight of the rest change (radians and strains) against the bounds' and cone's penalties
    float maxShift = 0.25f;          // a rest offset's move, over its segment's length (HAIR_ROD_MAX_REST_SHIFT)
    float maxTwist = 0.25f;          // a rest twist, radians (HAIR_ROD_MAX_REST_TWIST)
    float maxLengthChange = 0.01f;   // a rest length's change over the length
    float penalty = 1.0e8f;          // weight of a bound's or the cone's violation (over its limit; reactions over g), last stage
    int iterations = 30;             // Gauss-Newton steps at most
    bool stiffenToBounds = false;    // ApplyRodInverse: stiffen the rows of points past a bound by boundFactor, and solve again
    RodCompliances compliances;      // the material's (RodCompliancesOf): bounds and weights are in its rest changes
    // Step S7: the mean rest chord of the whole guide (groom units) when the points are only its part past its pins; 0: theirs.
    float materialLength = 0.0f;
};

struct RodInverseStats {
    float forceResidual = 0.0f;    // m/s^2: the largest force per unit mass left at a free point once the bounds hold the rest moves
    float torqueResidual = 0.0f;   // the largest generalized force left on a frame's turn, over g l, likewise
    float largestShift = 0.0f;     // the largest rest offset move the balance asks, over its segment (above maxShift: held there)
    float largestTwist = 0.0f;     // radians, likewise
    float contactShare = 0.0f;     // the share of the strand's free points' weight the colliders' normal reactions carry
    float prestressShare = 1.0f;   // the sum of |bend| over the walk's (1: as the walk; 0: no bend prestress)
    int iterations = 0;            // Gauss-Newton steps taken
    int contactPoints = 0;         // points that may lean on a collider
    int boundsActive = 0;          // rest moves or twists past their bounds (held there)
    // By point: the stiffness factor on its rows that would bring its rest move and rest twist within their bounds (1
    // where they are; the rows' compliance divides by it, so the asked move does too). Local stiffening where the inverse
    // finds the rest state not realizable (RodInverseSettings::stiffenToBounds).
    std::vector<float> boundFactor;
};

// Solves a guide's groom-space points (at least 3) for `gravity` (per unit mass, groom space); `fallback` is the root's
// normal; `stiffness` the rows' local stiffening factors by point (empty: 1). Starts from the walk (SolveRodRest).
bool SolveRodRestInverse(std::span<const Float3> points, Float3 gravity, Float3 fallback, std::span<const RodCollider> colliders,
    const RodInverseSettings& settings, std::span<const float> stiffness, RodRest& rest, RodInverseStats& stats);

// The stability check (step S4b): the rest state released at the solver's substep on the CPU (HairRodCpu.h's substep, the
// shader's text) with the shape pull off, then perturbed, for each guide; where the groomed shape does not hold, the rows
// of the joints that bent most are stiffened (Hsu et al. 2023's local stiffening) and it is tried again.
struct RodStabilitySettings {
    float metresPerUnit = 1.0f;
    float substepSeconds = 1.0f / 240.0f; // the production substep
    float releaseSeconds = 0.75f;         // released from the groomed shape at rest
    float perturbSeconds = 0.75f;         // then kicked (`kick` m/s at the tip across the strand, less toward the root)
    float kick = 0.05f;
    float driftTolerance = 0.002f;        // m: the largest point's distance from the groomed shape a stable guide keeps
    float speedTolerance = 0.02f;         // m/s: the fastest point at the end of each phase
    float margin = 0.002f;
    int rounds = 4;                       // stiffening rounds at most (each doubles the worst joints' stiffness)
    float maxFactor = 16.0f;              // stiffening's largest factor
    bool stick = true;                    // hair.sim rod_stick
    GroomPhysicalMaterial material;
};

struct RodStabilityResult {
    float releaseDrift = 0.0f;   // m: the largest point's distance from the groomed shape after the release
    float perturbedDrift = 0.0f; // after the perturbation
    float endSpeed = 0.0f;       // m/s: the fastest point at the end
    float largestFactor = 1.0f;  // stiffening's largest factor on the guide
    int stiffenedRows = 0;       // rows with a factor above 1
    int rounds = 0;              // stiffening rounds taken
    bool stable = false;         // within the tolerances at the end (else the best try is kept and its drift recorded)
};

// Checks one guide (groom-space points, its rest state, its root normal, the colliders in groom space) and writes the
// stiffness factors by point it needs into `stiffness` (resized to the point count; 1 where none is needed).
RodStabilityResult RodStabilityCheck(std::span<const Float3> points, const RodRest& rest, Float3 fallback, std::span<const RodCollider> colliders,
    const RodStabilitySettings& settings, std::vector<float>& stiffness);

// ---------------------------------------------------------------------------------------------------------------------
// Step S17e: the fast solver's sag-free rest state (HairFastRest.cpp; docs/hair.md, "The fast solver").
//
// The fast solver's bend constraint at point i >= 2 is C = x_i - x_{i-1} - o_i, o_i the rest offset turned with the parent
// segment (HairRodShared.h's HairFastBendRow), solved exactly once a substep (one linearised XPBD step). Its fixed point at rest
// under gravity g is the groomed shape when J^T mu = -g at every free point (mu the multipliers over h^2, J the constraints'
// gradient there: I at the point, -(I + M_i) at the parent, M_i at the grandparent) and each rest offset is moved by its
// compliance times its multiplier, o_i = (P_i - P_{i-1}) + alpha_i mu_i. Held at its root the strand is statically determinate:
// the walk from the tip gives mu_j = -g + (I + M_{j+1})^T mu_{j+1} - M_{j+2}^T mu_{j+2}. M_i depends on o_i (the moved offset),
// so the walk is repeated until the moves settle. Points 0 and 1 are the root; pinned points need nothing (the walk balances
// every free point whatever holds the others). At run time each rest offset moves by alpha_i times `bend`, times gravity over
// the build gravity (HairRodRestShift, with the rod's cap): the same convention as RodRest::bend.
struct FastRestSettings {
    float metresPerUnit = 1.0f;  // groom-space units to metres
    float bendCompliance = 0.0f; // s^2, the material's at 1 cm (RodCompliancesOf)
    float materialLength = 0.0f; // the guide's mean rest chord (groom units) when the points are only its part past its pins; 0: theirs
    float maxShift = 0.25f;      // a rest offset's move over its segment's length (HAIR_ROD_MAX_REST_SHIFT)
    bool stiffenToBounds = true; // stiffen the rows whose move is past the bound until it fits (as the rod's stiffen_to_bounds)
    int iterations = 12;         // walks at most
};

struct FastRestStats {
    float largestShift = 0.0f;  // the largest move the balance asks, over its segment (before any stiffening)
    float forceResidual = 0.0f; // m/s^2: the largest force per unit mass left at a free point once the cap holds the moves
    float largestFactor = 1.0f; // stiffening's largest factor
    int stiffenedRows = 0;
    int walks = 0;
};

// Solves a guide's groom-space points (at least 3) for `gravity` (per unit mass, groom space); `fallback` is the root's normal.
// `stiffness` (by point; resized, 1 where empty) holds the rows' stiffness factors: where it starts and, with stiffenToBounds,
// the factors after. `bend` gets the multipliers by point (zero for j < 2).
bool SolveFastRest(std::span<const Float3> points, Float3 gravity, Float3 fallback, const FastRestSettings& settings, std::vector<float>& stiffness,
    std::vector<Float3>& bend, FastRestStats& stats);

// Appends one HairGuideRodRest row per point; and back.
void PackRodRest(const RodRest& rest, std::vector<HairGuideRodRest>& rows);
RodRest UnpackRodRest(std::span<const HairGuideRodRest> rows);

} // namespace br::hair
