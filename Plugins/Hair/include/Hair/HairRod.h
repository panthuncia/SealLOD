#pragma once

#include "Hair/HairGPUTypes.h"
#include "Hair/HairMath.h"

#include <span>
#include <vector>

namespace br::hair {

// The build gravity: rest states are solved for this, along the groom's -Y.
inline constexpr float kRodBuildGravity = 9.81f;

// The physical material of a groom's guides, in SI, from which the rod solver's compliances come (docs/hair.md, "Rod
// corrections (S1)"). A guide stands for `fibreCount` fibres of radius `fibreRadius`: its mass is N times a fibre's, and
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
    float pad0 = 0.0f;
    float pad1 = 0.0f;
    float pad2 = 0.0f;
    bool operator==(const GroomPhysicalMaterial&) const = default;
};
static_assert(sizeof(GroomPhysicalMaterial) == 48u);

// The material with every field in range (radius, density, modulus, ratio and count positive, b in [1, 2], 0 <= mu_k <=
// mu_s, drag >= 0).
GroomPhysicalMaterial ClampPhysicalMaterial(const GroomPhysicalMaterial& material);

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

// Appends one HairGuideRodRest row per point; and back.
void PackRodRest(const RodRest& rest, std::vector<HairGuideRodRest>& rows);
RodRest UnpackRodRest(std::span<const HairGuideRodRest> rows);

} // namespace br::hair
