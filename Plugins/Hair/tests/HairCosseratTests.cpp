// Step S2 of the simulation rework (docs/hair.md, "The Cosserat solver" and "Cosserat prototype measurements (S2)"):
// checks of the `cosserat` solver's arithmetic (HairCosseratShared.h) on its CPU substep (HairCosseratCpu.h). Run from
// HairCoreTests.cpp's main() (HAIR_COS_ONLY=1 runs these alone). The physics suite's cosserat rows are in
// HairRodPhysicsTests.cpp, the contact tests' in HairRodContactTests.cpp, the stress reproductions' in HairRodTests.cpp.
//
// - The orientation update is the minimizer of a segment's energy over its quaternion (the paper's local problem, eq. 8):
//   no unit quaternion near it has less energy; with the exact lambda it is unit before the normalization.
// - The sag-free rest state: at the groomed shape, under the build gravity, every free point's force and every free
//   frame's torque balance (the orientation update leaves the frames where they are), and a strand started there stays.

#include "Hair/GroomBuilder.h"
#include "Hair/HairCosseratShared.h"
#include "Hair/ProceduralGroom.h"
#include "HairCosseratCpu.h"
#include "HairRodCpu.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace br::hair;
using namespace br::hair::rodcpu;

namespace {

    int g_failures = 0;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::cerr << __FILE__ << "(" << __LINE__ << "): check failed: " #condition "\n"; \
            ++g_failures; \
        } \
    } while (false)

    // A segment's local energy over its quaternion q (stretch and shear, and both joints'), as the paper's eq. 8.
    double LocalEnergy(HairQuat q, Float3 delta, float length, Float3 e, float stretch, HairQuat before, HairQuat restBefore, float jointBefore,
        HairQuat after, HairQuat restAfter, float jointAfter)
    {
        const Float3 d = HairQuatRotate(q, e);
        const Float3 c = delta * (1.0f / length) - d;
        double energy = 0.5 * stretch * length * Dot(c, c);
        const auto joint = [](HairQuat a, HairQuat b, HairQuat rest, float k) {
            const HairQuat r = HairQuatMul(HairQuatConjugate(a), b);
            const double plus = (r.v.x - rest.v.x) * (r.v.x - rest.v.x) + (r.v.y - rest.v.y) * (r.v.y - rest.v.y) + (r.v.z - rest.v.z) * (r.v.z - rest.v.z) +
                (r.w - rest.w) * (r.w - rest.w);
            const double minus = (r.v.x + rest.v.x) * (r.v.x + rest.v.x) + (r.v.y + rest.v.y) * (r.v.y + rest.v.y) + (r.v.z + rest.v.z) * (r.v.z + rest.v.z) +
                (r.w + rest.w) * (r.w + rest.w);
            return 0.5 * k * std::min(plus, minus);
        };
        energy += joint(before, q, restBefore, jointBefore);
        energy += joint(q, after, restAfter, jointAfter);
        return energy;
    }

    HairQuat RandomQuat(std::mt19937& random, float spread)
    {
        std::normal_distribution<float> normal(0.0f, 1.0f);
        const Float3 axis = HairSfNormalize(Float3{ normal(random), normal(random), normal(random) }, Float3{ 1.0f, 0.0f, 0.0f });
        return HairQuatAxisAngle(axis, spread * normal(random));
    }

    void TestFrameUpdate()
    {
        std::mt19937 random(7u);
        int worse = 0, samples = 0;
        double worstUnit = 0.0, worstApproxUnit = 0.0, worstGain = 0.0;
        for (int trial = 0; trial < 400; ++trial) {
            const float length = 0.01f;
            const float bend = 1.0e-2f;
            const float stretch = HairCosseratStretchStiffness(bend, trial % 2 == 0 ? 1.0f : 0.05f, length);
            const float joint = HairCosseratJointStiffness(bend, length, length);
            const Float3 e = HairSfNormalize(Float3{ 0.2f, -1.0f, 0.1f }, Float3{ 0.0f, 1.0f, 0.0f });
            const HairQuat base = RandomQuat(random, 1.0f);
            const HairQuat before = HairQuatMul(base, RandomQuat(random, 0.3f));
            const HairQuat after = HairQuatMul(base, RandomQuat(random, 0.3f));
            const HairQuat restBefore = RandomQuat(random, 0.1f), restAfter = RandomQuat(random, 0.1f);
            const Float3 delta = HairQuatRotate(HairQuatMul(base, RandomQuat(random, 0.4f)), e) * (length * (1.0f + 0.05f * static_cast<float>(trial % 3)));
            const HairQuat current = HairQuatMul(base, RandomQuat(random, 0.2f));
            const Float3 v = delta * (-2.0f * stretch);
            HairQuat b = HairCosseratBendPull(before, restBefore, false, current, joint);
            const HairQuat ahead = HairCosseratBendPull(after, restAfter, true, current, joint);
            b = HairQuatMake(b.v + ahead.v, b.w + ahead.w);
            for (int exact : { 0, 8 }) {
                const HairQuat q = HairCosseratFrame(v, e, b, current, exact);
                const double energy = LocalEnergy(q, delta, length, e, stretch, before, restBefore, joint, after, restAfter, joint);
                // No nearby unit quaternion does better than the exact update (the approximate one is a nearby material, so
                // it is only checked for being close).
                if (exact > 0) {
                    for (int probe = 0; probe < 24; ++probe) {
                        const HairQuat near = HairQuatNormalize(HairQuatMul(RandomQuat(random, 0.02f), q));
                        const double other = LocalEnergy(near, delta, length, e, stretch, before, restBefore, joint, after, restAfter, joint);
                        worstGain = std::max(worstGain, (energy - other) / std::max(std::abs(energy), 1.0e-12));
                        worse += other < energy - 1.0e-5 * std::abs(energy) ? 1 : 0;
                        ++samples;
                    }
                }
                // The unnormalized q(lambda)'s norm (with lambda from the fixed point it is 1).
                const float vSize = Length(v) * Length(e), bSize = std::sqrt(HairCosseratQuatDot(b, b));
                const HairQuat vbe = HairQuatMul(HairQuatMul(HairQuatMake(v, 0.0f), b), HairQuatMake(e, 0.0f));
                float lambda = vSize + bSize;
                for (int step = 0; step < exact; ++step) {
                    const HairQuat qq = HairQuatMake(vbe.v + b.v * lambda, vbe.w + b.w * lambda);
                    lambda = std::sqrt(std::sqrt(HairCosseratQuatDot(qq, qq)) + vSize * vSize);
                }
                const HairQuat raw = HairQuatMake(vbe.v + b.v * lambda, vbe.w + b.w * lambda);
                const double norm = std::sqrt(HairCosseratQuatDot(raw, raw)) / (static_cast<double>(lambda) * lambda - static_cast<double>(vSize) * vSize);
                (exact > 0 ? worstUnit : worstApproxUnit) = std::max(exact > 0 ? worstUnit : worstApproxUnit, std::abs(norm - 1.0));
            }
        }
        std::printf("cosserat S2: orientation update: %d of %d nearby unit quaternions more than 1e-5 below the exact update's local energy "
                    "(largest %.1e of it: float); |q(lambda)| - 1 largest %.2e exact (8 fixed-point steps), %.2e with the paper's approximation\n",
            worse, samples, worstGain, worstUnit, worstApproxUnit);
        CHECK(worse == 0);
        CHECK(worstUnit < 1.0e-3);
    }

    std::vector<Strand> StressGuides(ProceduralHairStyle style, std::uint32_t points, float amplitude, float count, std::uint32_t seed,
        std::uint32_t level, std::uint32_t guides)
    {
        ProceduralGroomSettings g;
        g.strandCount = 600u;
        g.pointsPerStrand = points;
        g.style = style;
        g.seed = seed;
        g.strandLength = 0.25f;
        g.waveAmplitude = amplitude;
        g.waveCount = count;
        g.droop = 6.0f;
        g.capRadius = 0.09f;
        GroomBuildSettings build;
        // Guides at their strands' resolution, as these tests were written (the builder's defaults resample them since step S5).
        build.guideSegmentsPerTurn = 0.0f;
        build.guideBindShapeWeight = 0.0f;
        build.maxVertexLevel = build.minVertexLevel = level;
        build.maxGuideCount = guides;
        BuiltGroom groom;
        CHECK(BuildGroom(GenerateGroomOnSphereCap(g), nullptr, build, groom));
        std::vector<Strand> strands;
        for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
            const std::uint32_t strandIndex = groom.guideStrandIndices[rank];
            const std::vector<Float3> guideRest = GuideRestPoints(groom, rank); // step S4f: the guide's own rest points
            const std::uint32_t n = static_cast<std::uint32_t>(guideRest.size());
            Strand strand;
            for (std::uint32_t i = 0; i < n; ++i) strand.rest.push_back(guideRest[i]);
            strand.normal = groom.rootBindings[strandIndex].restNormal;
            strand.x = strand.previous = strand.rigid = strand.rest;
            strand.reaction.assign(n, 0.0f);
            strand.frames.assign(n - 1, HairQuatIdentity());
            strands.push_back(std::move(strand));
        }
        return strands;
    }

    // At the groomed shape with every frame the identity (groom space = world): the largest force per unit mass on a free
    // point (stretch forces and gravity) and the largest turn the orientation update makes.
    void RestResidual(const Strand& strand, const RodSettings& s, const CosseratSettings& c, float& force, float& turn)
    {
        const int n = static_cast<int>(strand.rest.size());
        const CosseratRest rest = CosseratRestOf(strand, s, c);
        force = turn = 0.0f;
        for (int i = 2; i < n; ++i) {
            Float3 f = s.gravity * CosseratMass(strand, i);
            f = f + HairCosseratStretchForce(strand.rest[i - 1], strand.rest[i], CosseratDirector(strand, rest, i - 1), SegmentLength(strand, i - 1),
                        CosseratStretch(strand, i - 1, s, c), -1.0f);
            if (i + 1 < n) {
                f = f + HairCosseratStretchForce(strand.rest[i], strand.rest[i + 1], CosseratDirector(strand, rest, i), SegmentLength(strand, i),
                            CosseratStretch(strand, i, s, c), 1.0f);
            }
            force = std::max(force, Length(f) / CosseratMass(strand, i));
        }
        for (int k = 1; k + 1 < n; ++k) {
            const Float3 v = (strand.rest[k + 1] - strand.rest[k]) * (-2.0f * CosseratStretch(strand, k, s, c));
            HairQuat b = HairCosseratBendPull(strand.frames[k - 1], rest.joint[k - 1], false, strand.frames[k], CosseratJoint(strand, k - 1, s));
            if (k + 2 < n) {
                const HairQuat ahead = HairCosseratBendPull(strand.frames[k + 1], rest.joint[k], true, strand.frames[k], CosseratJoint(strand, k, s));
                b = HairQuatMake(b.v + ahead.v, b.w + ahead.w);
            }
            const HairQuat q = HairCosseratFrame(v, RestDirection(strand, k) - rest.sigma[k], b, strand.frames[k], 0);
            turn = std::max(turn, 2.0f * Length(HairQuatMul(HairQuatConjugate(strand.frames[k]), q).v));
        }
    }

    void TestRestState()
    {
        struct Groom {
            const char* name;
            ProceduralHairStyle style;
            std::uint32_t points, seed, level;
            float amplitude, count;
        };
        const Groom grooms[] = {
            { "straight", ProceduralHairStyle::Straight, 33u, 11u, 5u, 0.0f, 0.0f },
            { "wavy", ProceduralHairStyle::Wavy, 33u, 12u, 5u, 0.006f, 5.0f },
            { "curly", ProceduralHairStyle::Curly, 65u, 13u, 6u, 0.005f, 8.0f },
        };
        for (const Groom& groom : grooms) {
            const std::vector<Strand> strands = StressGuides(groom.style, groom.points, groom.amplitude, groom.count, groom.seed, groom.level, 32u);
            RodSettings s;
            s.shapeCompliance = 0.0f;
            CosseratSettings c;
            float force = 0.0f, turn = 0.0f, sigma = 0.0f, joint = 0.0f;
            for (const Strand& strand : strands) {
                float f, t;
                RestResidual(strand, s, c, f, t);
                force = std::max(force, f);
                turn = std::max(turn, t);
                const CosseratRest rest = CosseratRestOf(strand, s, c);
                for (const Float3& v : rest.sigma) sigma = std::max(sigma, Length(v));
                for (const HairQuat& q : rest.joint) joint = std::max(joint, 2.0f * Length(q.v));
            }
            // A plain rest state for comparison: what the prestress takes out.
            RodSettings plain = s;
            plain.restForces = false;
            float plainForce = 0.0f, plainTurn = 0.0f;
            for (const Strand& strand : strands) {
                float f, t;
                RestResidual(strand, plain, c, f, t);
                plainForce = std::max(plainForce, f);
                plainTurn = std::max(plainTurn, t);
            }
            std::printf("cosserat S2: %s, %zu guides of %zu points, sag-free rest state: largest director prestress %.4f, rest joint turn %.4f rad; "
                        "at the groomed shape force left %.2e m/s^2 (plain rest state %.2e), the orientation update's turn %.2e rad (plain %.2e)\n",
                groom.name, strands.size(), strands.front().rest.size(), sigma, joint, force, plainForce, turn, plainTurn);
            // Each point carries two stretch forces of about g L / l each that differ by its weight: float leaves ~1e-7 of them.
            CHECK(force < 5.0e-3f * 9.81f);
            CHECK(turn < 1.0e-3f);
        }
    }

} // namespace

int RunHairCosseratTests()
{
    TestFrameUpdate();
    TestRestState();
    return g_failures;
}
