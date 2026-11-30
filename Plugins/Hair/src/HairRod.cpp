#include "Hair/HairRod.h"

#include "Hair/HairRodShared.h"

#include <algorithm>
#include <cmath>

namespace br::hair {

namespace {

    Float3 RestDirection(std::span<const Float3> x, std::size_t k, Float3 fallback) { return HairSfNormalize(x[k + 1] - x[k], fallback); }

    // Point j's rows at the groomed shape: every frame the identity in groom space, no shifts, rest twist 0.
    HairRodRows GroomedRows(std::span<const Float3> x, std::size_t j, Float3 fallback)
    {
        const HairQuat identity = HairQuatIdentity();
        return HairMakeRodRows(x[j], x[j - 1], x[j - 2], identity, RestDirection(x, j - 2, fallback), identity, RestDirection(x, j - 1, fallback),
            x[j] - x[j - 1], Float3{}, 0.0f, 0.0f, fallback);
    }

    Float3 BendVector(const HairRodRows& rows, Float4 lambda) { return rows.own.r0 * lambda.x + rows.own.r1 * lambda.y; }

    constexpr float kPi = 3.14159265358979f;

} // namespace

GroomPhysicalMaterial ClampPhysicalMaterial(const GroomPhysicalMaterial& material)
{
    GroomPhysicalMaterial m = material;
    m.fibreRadius = std::clamp(m.fibreRadius, 1.0e-7f, 1.0e-2f);
    m.fibreDensity = std::clamp(m.fibreDensity, 1.0f, 1.0e5f);
    m.youngsModulus = std::clamp(m.youngsModulus, 1.0e3f, 1.0e13f);
    m.shearRatio = std::clamp(m.shearRatio, 1.0e-3f, 10.0f);
    m.fibreCount = std::clamp(m.fibreCount, 1.0f, 1.0e7f);
    m.bondingExponent = std::clamp(m.bondingExponent, 1.0f, 2.0f);
    m.staticFriction = std::clamp(m.staticFriction, 0.0f, 10.0f);
    m.kineticFriction = std::clamp(m.kineticFriction, 0.0f, m.staticFriction);
    m.drag = std::clamp(m.drag, 0.0f, 1.0e3f);
    m.twistBondingExponent = m.twistBondingExponent <= 0.0f ? 0.0f : std::clamp(m.twistBondingExponent, 1.0f, 2.0f);
    m.pad1 = m.pad2 = 0.0f;
    return m;
}

HairDragCoefficients DragCoefficientsOf(const GroomPhysicalMaterial& material, const HairMedium& medium)
{
    const GroomPhysicalMaterial m = ClampPhysicalMaterial(material);
    const float density = std::clamp(medium.density, 0.0f, 1.0e5f);
    const float viscosity = std::clamp(medium.viscosity, 1.0e-7f, 1.0e3f);
    const float lambda = m.fibreDensity * kPi * m.fibreRadius * m.fibreRadius;
    HairDragCoefficients c;
    c.viscousRate = viscosity / lambda;
    c.reynoldsPerSpeed = density * 2.0f * m.fibreRadius / viscosity;
    c.buoyancy = medium.buoyancy ? density / m.fibreDensity : 0.0f;
    c.addedMass = medium.addedMass ? density / m.fibreDensity : 0.0f;
    return c;
}

float GuideLinearDensity(const GroomPhysicalMaterial& material)
{
    const GroomPhysicalMaterial m = ClampPhysicalMaterial(material);
    return m.fibreCount * m.fibreDensity * kPi * m.fibreRadius * m.fibreRadius;
}

float GuideBendStiffness(const GroomPhysicalMaterial& material)
{
    const GroomPhysicalMaterial m = ClampPhysicalMaterial(material);
    const double r2 = static_cast<double>(m.fibreRadius) * m.fibreRadius;
    return static_cast<float>(std::pow(static_cast<double>(m.fibreCount), m.bondingExponent) * m.youngsModulus * kPi * r2 * r2 / 4.0);
}

RodCompliances RodCompliancesOf(const GroomPhysicalMaterial& material)
{
    const GroomPhysicalMaterial m = ClampPhysicalMaterial(material);
    const double reference = static_cast<double>(HAIR_ROD_REFERENCE_LENGTH);
    RodCompliances c;
    c.bendCompliance = static_cast<float>(static_cast<double>(GuideLinearDensity(m)) / GuideBendStiffness(m) * reference * reference * reference * reference);
    // GJ / EI = 2 G / E for a fibre; with twist bonded by b_t and bend by b, times N^(b_t - b).
    const float twistExponent = m.twistBondingExponent > 0.0f ? m.twistBondingExponent : m.bondingExponent;
    c.twistRatio = static_cast<float>(2.0 * m.shearRatio * std::pow(static_cast<double>(m.fibreCount), static_cast<double>(twistExponent - m.bondingExponent)));
    return c;
}

bool SolveRodRest(std::span<const Float3> points, Float3 gravity, Float3 fallback, RodRest& rest)
{
    const std::size_t n = points.size();
    rest = {};
    if (n < 3u) return false;
    rest.bend.assign(n, {});
    rest.tensions.assign(n, 0.0f);
    rest.twists.assign(n, 0.0f);
    std::vector<HairRodRows> rows(n);
    std::vector<Float4> lambda(n);
    for (std::size_t j = 2; j < n; ++j) rows[j] = GroomedRows(points, j, fallback);
    for (std::size_t j = n; j-- > 2;) {
        // Joint j-1's twist: frame j-1 balances it against joint j's and point j+1's bend torque.
        float twist = j + 1 < n ? lambda[j + 1].w * Length(points[j + 1] - points[j]) : 0.0f;
        if (j + 1 < n) twist -= HairRodTwistTorque(rows[j + 1].direction, rows[j + 1].goal, BendVector(rows[j + 1], lambda[j + 1]));
        rest.twists[j] = twist;
        const float scaled = twist / std::max(Length(points[j] - points[j - 1]), 1.0e-12f); // the row is multiplied by the length
        Float3 rhs = Float3{} - gravity - rows[j].own.r3 * scaled;
        if (j + 1 < n) rhs = rhs - HairGrad4Apply(rows[j + 1].parent, lambda[j + 1]);
        if (j + 2 < n) rhs = rhs - HairGrad4Apply(rows[j + 2].grand, lambda[j + 2]);
        lambda[j] = Float4{ Dot(rows[j].own.r0, rhs), Dot(rows[j].own.r1, rhs), Dot(rows[j].own.r2, rhs), scaled };
        rest.bend[j] = BendVector(rows[j], lambda[j]);
        rest.tensions[j] = -lambda[j].z;
    }
    return true;
}

RodRestResidual RodRestResidualAt(std::span<const Float3> points, Float3 gravity, Float3 fallback, const RodRest& rest)
{
    const std::size_t n = points.size();
    RodRestResidual residual;
    if (n < 3u) return residual;
    std::vector<Float3> force(n, gravity);
    std::vector<float> torque(n, 0.0f); // by frame
    for (std::size_t j = 2; j < n; ++j) {
        const HairRodRows rows = GroomedRows(points, j, fallback);
        const float length = std::max(Length(points[j] - points[j - 1]), 1.0e-12f);
        const Float4 lambda{ Dot(rows.own.r0, rest.bend[j]), Dot(rows.own.r1, rest.bend[j]), -rest.tensions[j], rest.twists[j] / length };
        force[j] = force[j] + HairGrad4Apply(rows.own, lambda);
        if (j - 1 >= 2) force[j - 1] = force[j - 1] + HairGrad4Apply(rows.parent, lambda);
        if (j - 2 >= 2) force[j - 2] = force[j - 2] + HairGrad4Apply(rows.grand, lambda);
        // Frame j-2 carries this point's goal; joint j-1 turns frame j-1 one way and frame j-2 the other.
        torque[j - 2] += HairRodTwistTorque(rows.direction, rows.goal, BendVector(rows, lambda));
        torque[j - 1] += rest.twists[j];
        torque[j - 2] -= rest.twists[j];
    }
    for (std::size_t j = 2; j < n; ++j) residual.force = std::max(residual.force, Length(force[j]));
    for (std::size_t k = 1; k + 1 < n; ++k) residual.torque = std::max(residual.torque, std::abs(torque[k]));
    return residual;
}

std::vector<float> RodStiffening(std::span<const Float3> points, const GroomPhysicalMaterial& material, float metresPerUnit, float safety)
{
    const std::size_t n = points.size();
    std::vector<float> factors(n, 1.0f);
    if (n < 3u || safety <= 0.0f) return factors;
    const double q = static_cast<double>(GuideLinearDensity(material)) * kRodBuildGravity; // N/m
    const double stiffness = GuideBendStiffness(material);                                  // N m^2
    // From the tip: the strand beyond joint j-1 is segments j-1 .. n-2, each its length's mass at its middle.
    double length = 0.0, moment = 0.0; // metres of strand beyond, and their sum of length times height
    for (std::size_t j = n; j-- > 2;) {
        const double l = Length(points[j] - points[j - 1]) * static_cast<double>(metresPerUnit);
        length += l;
        moment += l * 0.5 * (points[j].y + points[j - 1].y) * static_cast<double>(metresPerUnit);
        const double h = moment / length - points[j - 1].y * static_cast<double>(metresPerUnit);
        if (h <= 0.0) continue;
        const double needed = 0.5 * q * length * h * h;
        factors[j] = static_cast<float>(std::max(1.0, safety * needed / stiffness));
    }
    return factors;
}

void PackRodRest(const RodRest& rest, std::vector<HairGuideRodRest>& rows)
{
    for (std::size_t j = 0; j < rest.bend.size(); ++j) rows.push_back({ rest.bend[j], rest.tensions[j], rest.twists[j], 0.0f, 0.0f, 0.0f });
}

RodRest UnpackRodRest(std::span<const HairGuideRodRest> rows)
{
    RodRest rest;
    for (const HairGuideRodRest& row : rows) {
        rest.bend.push_back(row.bend);
        rest.tensions.push_back(row.tension);
        rest.twists.push_back(row.twist);
    }
    return rest;
}

} // namespace br::hair
