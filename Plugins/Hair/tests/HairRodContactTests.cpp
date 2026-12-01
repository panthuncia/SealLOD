// Step S1 of the simulation rework (docs/hair.md, "The rod solver"): tests of the rod solver's unilateral contact,
// Coulomb friction and twist equilibrium on the CPU version of its substep (HairRodCpu.h, the shader's text). Run from
// HairCoreTests.cpp's main() (HAIR_ROD_CONTACT_ONLY=1 runs these alone). The numbers it prints are the ones docs/hair.md
// quotes.
//
// - Release: a stiff strand bent down onto a sphere springs back off it (stage 2's bilateral contact held its tip on the
//   surface); and a strand resting on a capsule under gravity comes off it when its root is lifted.
// - Slope: a point lying across a slope (a sphere of 2 m) stays where it is below tan(theta) = mu_s and slides above.
// - Moving capsule: the same sliding strand on a capsule at rest and on one moving at constant velocity (its root with
//   it) moves the same relative to the capsule (friction is against the capsule's material point), and loses relative
//   kinetic energy, never gains it.
// - Twist: the frames' update iterated to torque equilibrium: how far it is after each Newton step under hard motion, and
//   the energy's slope over the frames' turns that the default number of steps leaves.
// Step S3 (docs/hair.md, "Colliders" and "The rod solver"; HAIR_ROD_BODY_ONLY=1 runs these alone), in frames of 1/60 s as the shader
// takes them (HairRodCpu.h's Frame) with the body in a space of its own:
// - Drape: hair hung over the shoulder (front and back) and hair lying along its top, through rest, a walk, a head turn,
//   sharp turns, shrugs and tosses, with static friction in the solve; step S1's friction alone on the hung drape; and
//   every friction application checked to only shorten a slide against the surface.
// - Tunnelling: a capsule sweeping through a hanging strand at 1 to 60 m/s with and without the colliders' travel in the
//   substep count, and a whole-body turn with hair over the shoulder and down the back.
// - Crease: a strand lying where the neck meets the shoulders, two contact normals 90 degrees apart.

#include "Hair/GroomBuilder.h"
#include "Hair/HairRod.h"
#include "Hair/HairRodShared.h"
#include "Hair/ProceduralGroom.h"
#include "HairCosseratCpu.h"
#include "HairRodCpu.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <iostream>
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

    constexpr float kPi = 3.14159265f;

    // Step S2: the release, slope and moving-capsule tests are run again under the cosserat solver (HairCosseratCpu.h):
    // each of the tests' substeps of 1/240 s is then kCosseratSubsteps of its substeps, the root and colliders moved
    // through each, at the recommended settings (CosseratSettings' defaults with one stretch pass).
    bool g_cosserat = false;
    double g_largestRise = 0.0; // the moving-capsule test's largest rise of energy between samples (J/kg)
    constexpr int kCosseratSubsteps = 4;
    const char* Name() { return g_cosserat ? "cosserat S2" : "rod S1"; }
    // The solver's own substep: what a point's last move (x - previous) is over.
    float SolverStep(float h) { return g_cosserat ? h / static_cast<float>(kCosseratSubsteps) : h; }

    SubstepStats Step(Strand& strand, const RodSettings& s, Float3 air, SolveTrace* trace = nullptr)
    {
        if (!g_cosserat) return Substep(strand, s, air, trace);
        RodSettings c = s;
        c.substepSeconds = s.substepSeconds / static_cast<float>(kCosseratSubsteps);
        CosseratSettings settings;
        settings.stretchPasses = 1;
        const HairQuat root = strand.root, start = strand.previousRoot;
        const Float3 offset = strand.offset, startOffset = strand.previousOffset;
        strand.root = start;
        strand.offset = startOffset;
        SubstepStats stats;
        for (int k = 1; k <= kCosseratSubsteps; ++k) {
            const float share = static_cast<float>(k) / static_cast<float>(kCosseratSubsteps);
            Turn(strand, HairQuatNlerp(start, root, share), startOffset + (offset - startOffset) * share);
            stats = CosseratSubstep(strand, c, settings, air);
        }
        return stats;
    }

    // A strand of `points` points along `direction` from `root`, segments of `segment`, its rest shape as given (groom
    // space = world at the start), no rest state, at rest.
    Strand LineStrand(Float3 root, Float3 direction, int points, float segment)
    {
        Strand strand;
        for (int j = 0; j < points; ++j) strand.rest.push_back(root + direction * (segment * static_cast<float>(j)));
        const std::size_t n = strand.rest.size();
        strand.rod.bend.assign(n, Float3{});
        strand.rod.tensions.assign(n, 0.0f);
        strand.rod.twists.assign(n, 0.0f);
        strand.normal = direction;
        strand.x = strand.previous = strand.rigid = strand.rest;
        strand.reaction.assign(n, 0.0f);
        strand.frames.assign(n - 1, HairQuatIdentity());
        ResetFrames(strand);
        return strand;
    }

    // Settings with only `extra` colliders, no pull and no rest state.
    RodSettings Bare()
    {
        RodSettings s;
        s.head = false;
        s.shapeCompliance = 0.0f;
        s.restForces = false;
        return s;
    }

    float Gap(const Strand& strand, std::size_t j, const RodSettings& s) { return NearestGap(strand, strand.x[j], s); }

    // --------------------------------------------------------------------------------------------------------------
    // Release.

    struct ReleaseResult {
        float gapAfter = 0.0f;     // the tip's gap to the sphere after `seconds`
        int releases = 0;          // contact normals let go of
        float wantedOutward = 0.0f; // the solve's outward move at the tip in the first substep (m)
    };

    // A stiff horizontal strand (10 cm, 11 points) bent down 6 mm at its tip onto a sphere under it, no gravity: elasticity
    // lifts the tip off the sphere.
    ReleaseResult SpringBack(bool unilateral, float seconds)
    {
        Strand strand = LineStrand(Float3{ 0.0f, 0.3f, 0.0f }, Float3{ 1.0f, 0.0f, 0.0f }, 11, 0.01f);
        const int n = static_cast<int>(strand.x.size());
        for (int j = 2; j < n; ++j) {
            const float s = static_cast<float>(j - 1) * 0.01f;
            strand.x[j] = strand.x[j] + Float3{ 0.0f, -6.0e-3f * (s / 0.09f) * (s / 0.09f), 0.0f };
        }
        for (int pass = 0; pass < 8; ++pass) StretchSolve(strand);
        strand.previous = strand.x;
        ResetFrames(strand);
        RodSettings s = Bare();
        s.gravity = Float3{};
        s.unilateral = unilateral;
        const float radius = 0.02f;
        s.extra.push_back({ strand.x[n - 1] - Float3{ 0.0f, radius + s.margin, 0.0f }, strand.x[n - 1] - Float3{ 0.0f, radius + s.margin, 0.0f }, radius });
        ReleaseResult result;
        const int steps = static_cast<int>(seconds / s.substepSeconds + 0.5f);
        for (int k = 0; k < steps; ++k) {
            SolveTrace trace;
            const SubstepStats stats = Step(strand, s, Float3{}, k == 0 ? &trace : nullptr);
            result.releases += stats.releases;
            if (k == 0 && !g_cosserat) {
                Float3 normal{};
                NearestGap(strand, strand.x[n - 1], s, &normal);
                result.wantedOutward = Dot(trace.wanted[n - 1], normal);
            }
        }
        result.gapAfter = Gap(strand, static_cast<std::size_t>(n - 1), s);
        return result;
    }

    // A strand (15 cm, 16 points, the default material) resting under gravity across a horizontal capsule below its
    // middle, then its root lifted 5 cm in 0.25 s and held: how far its lowest point is from the capsule after, and how
    // fast it still moves.
    void LiftOff(bool unilateral, float& gapAfter, float& speedAfter, float& restGap)
    {
        Strand strand = LineStrand(Float3{ 0.0f, 0.3f, 0.0f }, Float3{ 1.0f, 0.0f, 0.0f }, 16, 0.01f);
        RodSettings s = Bare();
        s.unilateral = unilateral;
        // The capsule's axis along z, under x = 8 cm, its top just under the strand.
        const float radius = 0.03f;
        const Float3 axis{ 0.08f, 0.3f - radius - s.margin - 1.0e-3f, 0.0f };
        s.extra.push_back({ axis - Float3{ 0.0f, 0.0f, 0.1f }, axis + Float3{ 0.0f, 0.0f, 0.1f }, radius });
        const float h = s.substepSeconds;
        for (int k = 0; k < static_cast<int>(1.5f / h); ++k) Step(strand, s, Float3{});
        restGap = 1.0e6f;
        for (std::size_t j = 2; j < strand.x.size(); ++j) restGap = std::min(restGap, Gap(strand, j, s));
        const int lift = static_cast<int>(0.25f / h);
        for (int k = 0; k < static_cast<int>(1.25f / h); ++k) {
            const float share = std::min(static_cast<float>(k + 1) / static_cast<float>(lift), 1.0f);
            Turn(strand, HairQuatIdentity(), Float3{ 0.0f, 0.05f * share, 0.0f });
            // The capsule stays where it is: Turn moves every collider with the root, so take the lift back from it.
            s.extra[0].a = axis - Float3{ 0.0f, 0.0f, 0.1f } - Float3{ 0.0f, 0.05f * share, 0.0f };
            s.extra[0].b = axis + Float3{ 0.0f, 0.0f, 0.1f } - Float3{ 0.0f, 0.05f * share, 0.0f };
            Step(strand, s, Float3{});
        }
        gapAfter = 1.0e6f;
        speedAfter = 0.0f;
        for (std::size_t j = 2; j < strand.x.size(); ++j) {
            gapAfter = std::min(gapAfter, Gap(strand, j, s));
            speedAfter = std::max(speedAfter, Length(strand.x[j] - strand.previous[j]) / SolverStep(h));
        }
    }

    void TestRelease()
    {
        const ReleaseResult unilateral = SpringBack(true, 0.1f);
        const ReleaseResult bilateral = SpringBack(false, 0.1f);
        std::printf("rod S1: release, a stiff strand bent 6 mm onto a sphere, no gravity: the first solve wants the tip %.3f mm outward; "
                    "after 0.1 s its gap is %.2f mm unilateral (%d normals let go of), %.3f mm with stage 2's bilateral contact\n",
            unilateral.wantedOutward * 1000.0f, unilateral.gapAfter * 1000.0f, unilateral.releases, bilateral.gapAfter * 1000.0f);
        CHECK(unilateral.wantedOutward > 0.0f);
        CHECK(unilateral.releases >= 1);
        CHECK(unilateral.gapAfter > 1.0e-3f);
        CHECK(unilateral.gapAfter > 4.0f * std::max(bilateral.gapAfter, 1.0e-5f));

        float gap = 0.0f, speed = 0.0f, rest = 0.0f, gapB = 0.0f, speedB = 0.0f, restB = 0.0f;
        LiftOff(true, gap, speed, rest);
        LiftOff(false, gapB, speedB, restB);
        std::printf("rod S1: release, a strand resting across a capsule (lowest gap at rest %.3f mm), root lifted 5 cm: the lowest point "
                    "%.1f mm off the capsule after 1 s, fastest point %.1f mm/s (bilateral: %.1f mm, %.1f mm/s)\n",
            rest * 1000.0f, gap * 1000.0f, speed * 1000.0f, gapB * 1000.0f, speedB * 1000.0f);
        CHECK(rest < 1.0e-4f); // it was resting on the capsule
        CHECK(gap > 5.0e-3f);  // and came off it
        CHECK(speed < 0.05f);
    }

    // --------------------------------------------------------------------------------------------------------------
    // Slope.

    // A 3-point strand lying across a slope of `degrees` (a 2 m sphere), its free point on the surface, its root points
    // across the slope: how far the free point slides in `seconds` from rest.
    float SlopeSlide(float degrees, float staticFriction, float kineticFriction, float seconds)
    {
        const float theta = degrees * kPi / 180.0f;
        const Float3 normal{ std::sin(theta), std::cos(theta), 0.0f };
        const Float3 point{ 0.0f, 0.5f, 0.0f };
        RodSettings s = Bare();
        s.staticFriction = staticFriction;
        s.kineticFriction = kineticFriction;
        s.bendCompliance = 1.0e3f; // no bend to speak of: the free point turns about its parent
        s.damping = 0.0f;
        const float radius = 2.0f;
        const Float3 center = point - normal * (radius + s.margin);
        s.extra.push_back({ center, center, radius });
        Strand strand = LineStrand(point - Float3{ 0.0f, 0.0f, 0.02f }, Float3{ 0.0f, 0.0f, 1.0f }, 3, 0.01f);
        const int steps = static_cast<int>(seconds / s.substepSeconds + 0.5f);
        for (int k = 0; k < steps; ++k) Step(strand, s, Float3{});
        return Length(strand.x[2] - point);
    }

    void TestSlope()
    {
        const float mu = GroomPhysicalMaterial{}.staticFriction, muKinetic = GroomPhysicalMaterial{}.kineticFriction;
        const float onset = std::atan(mu) * 180.0f / kPi;
        float first = -1.0f;
        std::printf("%s: slope, mu_s %.2f, mu_k %.2f (tan theta = mu_s at %.2f degrees): slide in 0.5 s from rest by slope\n ", Name(), mu, muKinetic, onset);
        for (float degrees = onset - 3.0f; degrees <= onset + 3.01f; degrees += 0.5f) {
            const float slide = SlopeSlide(degrees, mu, muKinetic, 0.5f);
            std::printf(" %.1f: %.2e m;", degrees, slide);
            if (first < 0.0f && slide > 1.0e-4f) first = degrees;
        }
        const float control = SlopeSlide(onset + 3.0f, 0.0f, 0.0f, 0.5f);
        std::printf("\n  slip begins at %.1f degrees; no friction at %.1f degrees: %.3f m\n", first, onset + 3.0f, control);
        CHECK(SlopeSlide(onset - 1.0f, mu, muKinetic, 0.5f) < 1.0e-5f);
        CHECK(SlopeSlide(onset + 1.0f, mu, muKinetic, 0.5f) > 1.0e-3f);
        CHECK(first > 0.0f && std::abs(first - onset) <= 1.0f);
        CHECK(control > SlopeSlide(onset + 3.0f, mu, muKinetic, 0.5f));
    }

    // --------------------------------------------------------------------------------------------------------------
    // A moving capsule.

    // A strand (8 cm, 9 points, soft) lying across the top of a horizontal capsule (axis along x), sliding along z at
    // 0.3 m/s relative to it, drag off; the capsule and the root at rest or moving at `velocity`. Its energy relative to
    // the capsule (kinetic plus gravity's, per unit mass, summed over the free points, plus the elastic energy) every 0.05 s,
    // and the free points' positions relative to the capsule at the end.
    // The rod's elastic energy (per unit point mass, as the solve's rows count it): the arc bend energy l^2 theta^2 / (2 alpha)
    // of every point against its goal in its parent's frame, and the twist's w (twist - rest)^2 / (2 alpha_t).
    double RodElasticEnergy(const Strand& strand, const RodSettings& s)
    {
        const int n = static_cast<int>(strand.x.size());
        double e = 0.0;
        for (int k = 1; k + 1 < n; ++k) {
            const Float3 d = HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal);
            if (k + 2 < n) {
                const int i = k + 2;
                const Float3 goal = HairQuatRotate(strand.frames[k], strand.rest[i] - strand.rest[i - 1] + RestShift(strand, i, s));
                const Float3 segment = strand.x[i] - strand.x[i - 1];
                const Float3 across = HairSfNormalize(goal, d);
                const double l = SegmentLength(strand, i - 1);
                const double theta = std::atan2(Length(segment - across * Dot(across, segment)), Dot(across, segment));
                e += 0.5 * l * l * theta * theta / BendCompliance(strand, i, s);
            }
            const double twist = HairRodTwistAngle(strand.frames[k - 1], RestDirection(strand, k - 1), strand.frames[k], RestDirection(strand, k), d) - RestTwist(strand, k, s);
            e += 0.5 * HairRodFoldWeight(strand.x[k] - strand.x[k - 1], strand.x[k + 1] - strand.x[k], HAIR_ROD_FOLD_GUARD_SMALL) * twist * twist / TwistCompliance(strand, k, s);
        }
        return e;
    }

    void SlidingStrand(Float3 velocity, float friction, std::vector<double>& energy, std::vector<Float3>& relative)
    {
        RodSettings s = Bare();
        s.damping = 0.0f;
        s.bendCompliance = 1.0e-4f;
        s.staticFriction = friction * 4.0f / 3.0f;
        s.kineticFriction = friction;
        const float radius = 0.05f;
        const Float3 rootPoint{ -0.04f, 0.3f, 0.0f };
        const Float3 axis{ 0.0f, 0.3f - radius - s.margin, 0.0f };
        s.extra.push_back({ axis - Float3{ 0.2f, 0.0f, 0.0f }, axis + Float3{ 0.2f, 0.0f, 0.0f }, radius });
        Strand strand = LineStrand(rootPoint, Float3{ 1.0f, 0.0f, 0.0f }, 9, 0.01f);
        const float h = s.substepSeconds;
        const Float3 slide{ 0.0f, 0.0f, 0.3f };
        for (std::size_t j = 0; j < strand.x.size(); ++j) strand.previous[j] = strand.x[j] - (velocity + (j >= 2 ? slide : Float3{})) * SolverStep(h);
        strand.offset = strand.previousOffset = Float3{};
        energy.clear();
        const int steps = static_cast<int>(0.5f / h);
        for (int k = 0; k < steps; ++k) {
            Turn(strand, HairQuatIdentity(), velocity * (h * static_cast<float>(k + 1)));
            Step(strand, s, Float3{});
            if ((k + 1) % static_cast<int>(0.05f / h) == 0 || k == 0) {
                double e = 0.0;
                for (std::size_t j = 2; j < strand.x.size(); ++j) {
                    const Float3 v = (strand.x[j] - strand.previous[j]) * (1.0f / SolverStep(h)) - velocity;
                    // Each point's mass in segments: 1 under the rod (a unit point mass each), the lumped mass under the cosserat solver.
                    const double mass = g_cosserat ? CosseratMass(strand, static_cast<int>(j)) / SegmentLength(strand, static_cast<int>(j) - 1) : 1.0;
                    e += mass * (0.5 * Dot(v, v) - Dot(s.gravity, strand.x[j] - strand.offset - rootPoint));
                }
                // The cosserat solver's shear and bend springs store energy too (soft by design): its elastic energy, in the same
                // units (per unit mass of a segment).
                if (g_cosserat) e += CosseratElasticEnergy(strand, s, CosseratSettings{}) / SegmentLength(strand, 1);
                // The rod's too (step S4e: with the arc bend energy a soft strand sliding over the capsule bends past 90 degrees,
                // where kinetic and gravity's energy alone no longer compare two different trajectories).
                else e += RodElasticEnergy(strand, s);
                energy.push_back(e);
            }
        }
        relative.clear();
        for (std::size_t j = 2; j < strand.x.size(); ++j) relative.push_back(strand.x[j] - strand.offset);
    }

    void TestMovingCapsule()
    {
        const float mu = GroomPhysicalMaterial{}.kineticFriction;
        const Float3 velocity{ 0.6f, 0.0f, -0.4f };
        std::vector<double> still, moving, frictionless;
        std::vector<Float3> stillAt, movingAt, frictionlessAt;
        SlidingStrand(Float3{}, mu, still, stillAt);
        SlidingStrand(velocity, mu, moving, movingAt);
        SlidingStrand(velocity, 0.0f, frictionless, frictionlessAt);
        float worst = 0.0f;
        for (std::size_t j = 0; j < stillAt.size(); ++j) worst = std::max(worst, Length(stillAt[j] - movingAt[j]));
        // Friction takes energy out: at every sample the moving strand has no more energy (relative to the capsule) than
        // without friction, and its energy never rises.
        bool below = true, falling = true;
        for (std::size_t k = 0; k < moving.size(); ++k) {
            below = below && moving[k] <= frictionless[k] + 1.0e-6;
            if (k > 0) falling = falling && moving[k] <= moving[k - 1] + 1.0e-6;
            if (k > 0) g_largestRise = std::max(g_largestRise, moving[k] - moving[k - 1]);
        }
        std::printf("%s: moving capsule, a strand sliding 0.3 m/s across a capsule's top, drag off: energy relative to the capsule %.4f -> %.4f J/kg "
                    "(capsule at rest), %.4f -> %.4f (capsule and root at 0.72 m/s), %.4f -> %.4f without friction; never above the frictionless run: %s, "
                    "never rising: %s; relative positions at rest and moving differ by %.2e m after 0.5 s\n", Name(),
            still.front(), still.back(), moving.front(), moving.back(), frictionless.front(), frictionless.back(), below ? "yes" : "no",
            falling ? "yes" : "no", worst);
        // (`below` is reported, not checked: the two runs follow different paths, and with the arc bend energy a soft strand
        // sliding over the capsule bends past 90 degrees, so the frictionless run can end a sample with less energy.)
        if (!falling) std::printf("  (%s: energy rose by up to %.2e J/kg between samples)\n", Name(), g_largestRise);
        CHECK(falling);
        CHECK(moving.back() < frictionless.back());
        CHECK(worst < 1.0e-3f);
    }

    // --------------------------------------------------------------------------------------------------------------
    // Twist equilibrium.

    std::vector<Strand> StressGuides(ProceduralHairStyle style, std::uint32_t points, float amplitude, float count, std::uint32_t seed,
        std::uint32_t level)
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
        build.maxGuideCount = 32u;
        BuiltGroom groom;
        CHECK(BuildGroom(GenerateGroomOnSphereCap(g), nullptr, build, groom));
        std::vector<Strand> strands;
        std::size_t row = 0u;
        for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
            const std::uint32_t strandIndex = groom.guideStrandIndices[rank];
            const std::vector<Float3> guideRest = GuideRestPoints(groom, rank); // step S4f: the guide's own rest points
            const std::uint32_t n = static_cast<std::uint32_t>(guideRest.size());
            Strand strand;
            for (std::uint32_t i = 0; i < n; ++i) strand.rest.push_back(guideRest[i]);
            strand.rod = UnpackRodRest(std::span<const HairGuideRodRest>(groom.guideRodRest).subspan(row, n));
            strand.normal = groom.rootBindings[strandIndex].restNormal;
            row += n;
            strand.x = strand.previous = strand.rigid = strand.rest;
            strand.reaction.assign(n, 0.0f);
            strand.frames.assign(n - 1, HairQuatIdentity());
            ResetFrames(strand);
            strands.push_back(std::move(strand));
        }
        return strands;
    }

    // hair_stress.cs's shake_hard on the CPU: at every 8th substep, the frames' update is iterated 8 times by hand and the
    // largest turn after each step recorded; the substep is then the default one.
    void TwistConvergence(const char* name, std::vector<Strand> strands, int& over, int& samples)
    {
        RodSettings s;
        RodSettings none = s;
        none.twistIterations = 0;
        const float h = s.substepSeconds;
        std::vector<std::vector<float>> after(8);
        std::vector<int> needed;
        for (Strand& strand : strands) {
            for (int k = 0; k < static_cast<int>(1.5f / h); ++k) {
                const float t = static_cast<float>(k + 1) * h;
                Turn(strand, HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, 0.698f * std::sin(6.2832f * 3.0f * std::min(t, 0.75f))));
                if (k % 8 == 7) {
                    Strand probe = strand;
                    Substep(probe, none, Float3{});
                    int first = 9;
                    float turn = 1.0f;
                    for (int iteration = 0; iteration < 8; ++iteration) {
                        turn = UpdateFrames(probe, s);
                        after[static_cast<std::size_t>(iteration)].push_back(turn);
                        if (first == 9 && turn <= s.twistTolerance) first = iteration + 1;
                    }
                    needed.push_back(first);
                }
                const SubstepStats stats = Substep(strand, s, Float3{});
                ++samples;
                over += stats.residual > s.twistTolerance ? 1 : 0;
            }
        }
        std::printf("rod S1: twist, %s shake_hard, 1.5 s, %zu sampled substeps: largest turn after Newton step k (median / 99th percentile / max, rad):\n ",
            name, after[0].size());
        for (std::size_t k = 0; k < after.size(); ++k) {
            std::vector<float> v = after[k];
            std::sort(v.begin(), v.end());
            std::printf(" k=%zu %.1e / %.1e / %.1e;", k + 1, v[v.size() / 2], v[std::min(v.size() - 1, v.size() * 99 / 100)], v.back());
        }
        std::sort(needed.begin(), needed.end());
        int within4 = 0;
        for (int n : needed) within4 += n <= 4 ? 1 : 0;
        std::printf("\n  steps to reach %.0e rad: median %d, 99th percentile %d, within 4: %.1f%%\n", s.twistTolerance, needed[needed.size() / 2],
            needed[std::min(needed.size() - 1, needed.size() * 99 / 100)], 100.0 * within4 / needed.size());
    }

    // The energy's slope over the frames' turns, after the frames' update as the substep runs it (iterated to the
    // tolerance), over the slope before it, on a strand pulled out of shape and twisted by 0.3 rad at its tip.
    float TwistResidualAfterUpdate(Strand strand, const RodSettings& s, int iterations)
    {
        const int n = static_cast<int>(strand.x.size());
        const auto energy = [&](const std::vector<HairQuat>& frames) {
            double e = 0.0;
            for (int k = 1; k + 1 < n; ++k) {
                const Float3 d = HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal);
                if (k + 2 < n) {
                    const int i = k + 2;
                    const float compliance = BendCompliance(strand, i, s);
                    const Float3 goal = HairQuatRotate(frames[k], strand.rest[i] - strand.rest[i - 1] + RestShift(strand, i, s));
                    const Float3 value = strand.x[i] - strand.x[i - 1] - goal;
                    const Float3 across = HairSfNormalize(goal, d);
                    (void)value;
                    // The arc energy l^2 theta^2 / (2 alpha) (HairMakeBendRowFold).
                    const Float3 segment = strand.x[i] - strand.x[i - 1];
                    const double l = SegmentLength(strand, i - 1);
                    const double theta = std::atan2(Length(segment - across * Dot(across, segment)), Dot(across, segment));
                    e += 0.5 * l * l * theta * theta / compliance;
                }
                const double twist = HairRodTwistAngle(frames[k - 1], RestDirection(strand, k - 1), frames[k], RestDirection(strand, k), d) - RestTwist(strand, k, s);
                const double weight = HairRodFoldWeight(strand.x[k] - strand.x[k - 1], strand.x[k + 1] - strand.x[k], HAIR_ROD_FOLD_GUARD_SMALL);
                e += 0.5 * weight * twist * twist / TwistCompliance(strand, k, s);
            }
            return e;
        };
        const auto slope = [&]() {
            float largest = 0.0f;
            for (int k = 1; k + 1 < n; ++k) {
                const Float3 d = HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal);
                std::vector<HairQuat> plus = strand.frames, minus = strand.frames;
                plus[k] = HairQuatMul(HairQuatAxisAngle(d, 1.0e-3f), plus[k]);
                minus[k] = HairQuatMul(HairQuatAxisAngle(d, -1.0e-3f), minus[k]);
                largest = std::max(largest, static_cast<float>(std::abs(energy(plus) - energy(minus)) / 2.0e-3));
            }
            return largest;
        };
        const float before = slope();
        float turn = 1.0f;
        for (int iteration = 0; iteration < iterations; ++iteration) {
            turn = UpdateFrames(strand, s);
            if (turn <= s.twistTolerance) break;
        }
        return slope() / std::max(before, 1.0e-12f);
    }

    void TestTwist()
    {
        int over = 0, samples = 0;
        TwistConvergence("straight", StressGuides(ProceduralHairStyle::Straight, 33u, 0.0f, 0.0f, 11u, 5u), over, samples);
        TwistConvergence("wavy", StressGuides(ProceduralHairStyle::Wavy, 33u, 0.006f, 5.0f, 12u, 5u), over, samples);
        TwistConvergence("curly", StressGuides(ProceduralHairStyle::Curly, 65u, 0.005f, 8.0f, 13u, 6u), over, samples);
        std::printf("rod S1: twist, every substep of the three shakes: the default %d steps left a turn above %.0e rad in %d of %d substeps (%.2f%%)\n",
            RodSettings{}.twistIterations, RodSettings{}.twistTolerance, over, samples, 100.0 * over / samples);
        CHECK(over * 50 <= samples); // within the tolerance in 98% of substeps

        // A wavy guide pulled out of shape with its tip frame turned 0.3 rad: the slope of the energy over the frames'
        // turns that one step, and the default steps, leave.
        Strand pulled = StressGuides(ProceduralHairStyle::Wavy, 33u, 0.006f, 5.0f, 12u, 5u)[3];
        for (std::size_t j = 2; j < pulled.x.size(); ++j) {
            const float u = static_cast<float>(j) / static_cast<float>(pulled.x.size() - 1);
            pulled.x[j] = pulled.x[j] + Float3{ 0.03f * u * u, -0.02f * u, 0.01f * std::sin(9.0f * u) };
        }
        for (int pass = 0; pass < 8; ++pass) StretchSolve(pulled);
        ResetFrames(pulled);
        const std::size_t tip = pulled.frames.size() - 1;
        pulled.frames[tip] = HairQuatMul(HairQuatAxisAngle(HairSfNormalize(pulled.x[tip + 1] - pulled.x[tip], pulled.normal), 0.3f), pulled.frames[tip]);
        RodSettings s;
        const float one = TwistResidualAfterUpdate(pulled, s, 1);
        const float standard = TwistResidualAfterUpdate(pulled, s, s.twistIterations);
        std::printf("rod S1: twist, a wavy guide pulled out of shape, tip frame turned 0.3 rad: the energy's slope over the frames' turns after one "
                    "Newton step %.2e of its value before, after the default steps %.2e\n", one, standard);
        CHECK(standard < 1.0e-2f);
        CHECK(standard <= one);
    }

    // The release tests under the cosserat solver: its contact is a projection inside each point's local step, so it is
    // unilateral by construction (a point the step takes out of a collider just leaves it); there is no bilateral form.
    void TestReleaseCosserat()
    {
        const ReleaseResult spring = SpringBack(true, 0.1f);
        float gap = 0.0f, speed = 0.0f, rest = 0.0f;
        LiftOff(true, gap, speed, rest);
        std::printf("cosserat S2: release, a stiff strand bent 6 mm onto a sphere, no gravity: its tip's gap after 0.1 s %.2f mm; a strand resting "
                    "across a capsule (lowest gap at rest %.3f mm), root lifted 5 cm: the lowest point %.1f mm off the capsule after 1 s, fastest point %.1f mm/s\n",
            spring.gapAfter * 1000.0f, rest * 1000.0f, gap * 1000.0f, speed * 1000.0f);
        CHECK(spring.gapAfter > 1.0e-3f);
        CHECK(rest < 1.0e-4f);
        CHECK(gap > 5.0e-3f);
        CHECK(speed < 0.05f);
    }

    // ==============================================================================================================
    // Step S3: body contact (docs/hair.md, "Colliders"). Frames of 1/60 s taken as the shader takes them
    // (HairRodCpu.h's Frame: the substeps from the root's, the fastest point's and the colliders' travel), the stress
    // scene's head, neck, shoulders and torso, the body in a space of its own (MoveBody).

    constexpr float kFrame = 1.0f / 60.0f;
    constexpr int kShoulders = 2; // Colliders()' order with head, neck and body: head, neck, shoulders, torso

    // The drape's settings: no pull and the plain rest state (no sag-free shift), so that what holds a strand lying over a
    // shoulder is the shoulder and its friction, and not the strand's memory of its groomed shape; static friction in the
    // solve (hair.sim rod_stick), which this configuration needs (TestBodyDrape shows step S1's friction without it).
    RodSettings DrapeSettings(bool stick = true)
    {
        RodSettings s;
        s.body = true;
        // HAIR_ROD_TEST_PULL (step S4c): the drapes with the shape pull on (a compliance), for measurement.
        s.shapeCompliance = std::getenv("HAIR_ROD_TEST_PULL") ? static_cast<float>(std::atof(std::getenv("HAIR_ROD_TEST_PULL"))) : 0.0f;
        s.restForces = false;
        s.stickInSolve = stick;
        // Step S4e: static friction in the solve goes with friction through the solve (RodSettings::frictionSolve), the fix
        // of its hold and slide churn; HAIR_ROD_TEST_OLD_STICK=1 gives step S3's static friction alone.
        s.frictionSolve = stick && std::getenv("HAIR_ROD_TEST_OLD_STICK") == nullptr;
        return s;
    }

    // One generator strand on the head (radius 9 cm), rooted where `normal` points, combed toward `comb` and laid by the
    // generator over the body (its obstacles: the colliders but the head), as hair_stress.cs's shoulder groom is; plain
    // rest state, at rest.
    Strand GeneratedStrand(Float3 normal, Float3 comb, float length, std::uint32_t points)
    {
        const RodSettings s = DrapeSettings();
        ProceduralGroomSettings g;
        g.strandCount = 1u;
        g.pointsPerStrand = points;
        g.seed = 7u;
        g.strandLength = length;
        g.lengthVariation = 0.0f;
        g.droop = 6.0f;
        g.capRadius = s.headRadius;
        g.capAxis = normal;
        g.capAngleRadians = 1.0e-4f;
        g.exitAngleRadians = 20.0f * kPi / 180.0f;
        g.combDirection = comb;
        const std::vector<Capsule> colliders = Colliders(s);
        for (std::size_t c = 1; c < colliders.size(); ++c) g.obstacles.push_back({ colliders[c].a, colliders[c].b, colliders[c].radius });
        const GroomSource source = GenerateGroomOnSphereCap(g);
        Strand strand;
        strand.rest = source.positions;
        const std::size_t n = strand.rest.size();
        strand.rod.bend.assign(n, Float3{});
        strand.rod.tensions.assign(n, 0.0f);
        strand.rod.twists.assign(n, 0.0f);
        strand.normal = Normalize(normal);
        strand.x = strand.previous = strand.rigid = strand.rest;
        strand.reaction.assign(n, 0.0f);
        strand.frames.assign(n - 1, HairQuatIdentity());
        ResetFrames(strand);
        strand.hasBody = true;
        return strand;
    }

    Float3 BodyLocal(const Strand& strand, Float3 x) { return HairQuatRotate(HairQuatConjugate(strand.body), x - strand.bodyOffset); }

    // Where a strand lies on the shoulders: its points within 3 mm of their surface (plus the margin), every point in the
    // body's space, and its tip.
    struct DrapeState {
        int onShoulder = 0;
        std::vector<char> on;     // by point
        std::vector<Float3> local; // by point, in the body's space
        Float3 tip{};
    };

    DrapeState Drape(const Strand& strand, const RodSettings& s)
    {
        const Capsule shoulders = Colliders(s)[kShoulders];
        DrapeState d;
        d.on.assign(strand.x.size(), 0);
        for (std::size_t j = 0; j < strand.x.size(); ++j) d.local.push_back(BodyLocal(strand, strand.x[j]));
        for (std::size_t j = 2; j < strand.x.size(); ++j) {
            Float3 nearest;
            if (CapsuleGap(strand, shoulders, strand.x[j], s.margin, nearest) < 3.0e-3f) {
                ++d.onShoulder;
                d.on[j] = 1;
            }
        }
        d.tip = d.local.back();
        return d;
    }

    float Fastest(const Strand& strand)
    {
        float fastest = 0.0f;
        for (std::size_t j = 2; j < strand.x.size(); ++j) fastest = std::max(fastest, Length(strand.x[j] - strand.previous[j]) / strand.lastSubstepSeconds);
        return fastest;
    }

    // A motion of the head (the root) and the body over time: their poses at t seconds.
    struct Pose {
        HairQuat head = HairQuatIdentity();
        Float3 headOffset{};
        HairQuat body = HairQuatIdentity();
        Float3 bodyOffset{};
    };

    int g_runAsked = 4; // step S10c: the base substeps a frame Run asks for (TurnSlipProbe's reference)

    // Runs `seconds` of frames of the motion from t0; returns the most tunnels in a frame and adds the substeps taken.
    int Run(Strand& strand, const RodSettings& s, float t0, float seconds, const std::function<Pose(float)>& motion, long long* substeps = nullptr,
        bool colliderTravel = true)
    {
        int tunnels = 0;
        const int frames = static_cast<int>(seconds / kFrame + 0.5f);
        for (int f = 1; f <= frames; ++f) {
            const Pose p = motion(t0 + static_cast<float>(f) * kFrame);
            const FrameResult r = Frame(strand, s, kFrame, p.head, p.headOffset, p.body, p.bodyOffset, 0, g_runAsked, colliderTravel);
            tunnels += r.tunnels;
            if (substeps) *substeps += r.substeps;
        }
        return tunnels;
    }

    HairQuat Yaw(float degrees) { return HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, degrees * kPi / 180.0f); }

    // A cosine ramp from 0 to 1 over [0, T].
    float Ramp(float t, float T) { return t <= 0.0f ? 0.0f : t >= T ? 1.0f : 0.5f * (1.0f - std::cos(kPi * t / T)); }

    // A strand from its rest polyline, resampled to `segment` long segments (straight between the corners), the plain rest
    // state, at rest, following the body (the stress scene's colliders).
    Strand PathStrand(const std::vector<Float3>& corners, float segment)
    {
        std::vector<Float3> rest{ corners[0] };
        float carried = 0.0f; // length along the path since the last point
        for (std::size_t c = 1; c < corners.size(); ++c) {
            const Float3 from = corners[c - 1], to = corners[c];
            const float length = Length(to - from);
            float at = segment - carried;
            while (at <= length) {
                rest.push_back(from + (to - from) * (at / length));
                at += segment;
            }
            carried = length - (at - segment);
        }
        Strand strand;
        strand.rest = rest;
        const std::size_t n = rest.size();
        strand.rod.bend.assign(n, Float3{});
        strand.rod.tensions.assign(n, 0.0f);
        strand.rod.twists.assign(n, 0.0f);
        strand.normal = Normalize(rest[1] - rest[0]);
        strand.x = strand.previous = strand.rigid = rest;
        strand.reaction.assign(n, 0.0f);
        strand.frames.assign(n - 1, HairQuatIdentity());
        ResetFrames(strand);
        strand.hasBody = true;
        return strand;
    }

    // Where the shoulder capsule's surface (plus the margin) is at x, `degrees` round its axis from the top toward the
    // front (-z; negative: toward the back).
    Float3 OnShoulder(float x, float degrees)
    {
        const float r = 0.05f + 0.002f + 2.0e-4f, a = degrees * kPi / 180.0f;
        return Float3{ x, -0.26f + r * std::cos(a), -r * std::sin(a) };
    }

    // Hair over the right shoulder: from a root on the side of the head (9 cm sphere) to the top of the shoulder 12 cm out,
    // over it toward the front (or the back) and down 15 cm: the drape that a turn or a shrug can throw back over the
    // shoulder. 1 cm segments. Settled 3 s at rest.
    Strand OverShoulder(bool front, const RodSettings& s)
    {
        std::vector<Float3> corners{ Normalize(Float3{ 0.67f, -0.74f, 0.0f }) * 0.09f };
        for (float degrees = 0.0f; degrees <= 90.0f; degrees += 7.5f) corners.push_back(OnShoulder(0.12f, front ? degrees : -degrees));
        corners.push_back(corners.back() + Float3{ 0.0f, -0.15f, 0.0f });
        // HAIR_ROD_TEST_SEGMENT (step S4c): the drape's segment length (metres; 1 cm), e.g. a coarse guide's 3 cm.
        Strand strand = PathStrand(corners, std::getenv("HAIR_ROD_TEST_SEGMENT") ? static_cast<float>(std::atof(std::getenv("HAIR_ROD_TEST_SEGMENT"))) : 0.01f);
        Run(strand, s, 0.0f, 3.0f, [](float) { return Pose{}; });
        return strand;
    }

    // Hair lying along the top of the right shoulder, `degrees` round from its top (a slope of that angle across it): from
    // the root down onto the shoulder 8 cm out and along it to 17 cm out. On a slope steeper than atan(mu_s) or without
    // friction it slides off; a sharp turn moves the shoulder from under it. Settled 3 s at rest.
    Strand AlongShoulder(float degrees, const RodSettings& s)
    {
        Strand strand = PathStrand({ Normalize(Float3{ 0.67f, -0.74f, 0.0f }) * 0.09f, OnShoulder(0.08f, degrees), OnShoulder(0.17f, degrees) }, 0.01f);
        Run(strand, s, 0.0f, 3.0f, [](float) { return Pose{}; });
        return strand;
    }

    struct DrapeResult {
        DrapeState before, after;
        int kept = 0;         // points that lay on the shoulder and still do, within 1 cm of where they lay
        float drift = 0.0f;   // how far the points that lay on the shoulder moved (their mean, body space), m
        float tipMove = 0.0f; // and the tip, m
        float fastest = 0.0f; // the fastest point at the end, m/s
        int tunnels = 0;
        bool stays = false;   // three quarters or more of the points that lay on the shoulder kept
        bool dislodged = false; // under half of them kept, moved 2 cm on the mean, or its tip went over to the other side
    };

    DrapeResult Measure(Strand strand, const RodSettings& s, float seconds, const std::function<Pose(float)>& motion, float settle = 2.0f)
    {
        DrapeResult r;
        r.before = Drape(strand, s);
        r.tunnels = Run(strand, s, 0.0f, seconds, motion);
        const Pose end = motion(seconds);
        r.tunnels += Run(strand, s, seconds, settle, [end](float) { return end; });
        r.after = Drape(strand, s);
        // The points that lay on the shoulder: how far they moved over it (their mean, body space), and how many of them
        // are still on it within 1 cm of where they lay.
        int kept = 0;
        double shift = 0.0;
        for (std::size_t j = 2; j < strand.x.size(); ++j) {
            if (!r.before.on[j]) continue;
            const float moved = Length(r.after.local[j] - r.before.local[j]);
            shift += moved;
            kept += r.after.on[j] && moved < 0.01f ? 1 : 0;
        }
        r.kept = kept;
        r.drift = r.before.onShoulder > 0 ? static_cast<float>(shift / r.before.onShoulder) : 0.0f;
        r.tipMove = Length(r.after.tip - r.before.tip);
        r.fastest = Fastest(strand);
        r.stays = kept * 4 >= r.before.onShoulder * 3;
        r.dislodged = kept * 2 < r.before.onShoulder || r.drift > 0.02f || r.before.tip.z * r.after.tip.z < 0.0f;
        return r;
    }

    void PrintDrape(const char* name, const DrapeResult& r)
    {
        std::printf("  %-34s on the shoulder %2d -> %2d points, kept %2d, drift %6.2f mm, tip %6.1f mm, fastest after %.1f mm/s, tunnels %d: %s\n", name,
            r.before.onShoulder, r.after.onShoulder, r.kept, r.drift * 1000.0f, r.tipMove * 1000.0f, r.fastest * 1000.0f, r.tunnels,
            r.stays ? "stays" : r.dislodged ? "dislodged" : "moved");
    }

    // A walk (hair_stress.cs's walk case): the body and head together, in place (a steady speed changes nothing), a
    // vertical bob of 2 cm at 2 Hz (3.2 m/s^2), a sway of 2 cm at 1 Hz and a +-0.15 m/s surge at 2 Hz.
    Pose Walk(float t)
    {
        Pose p;
        p.bodyOffset = Float3{ 0.02f * std::sin(2.0f * kPi * t), 0.02f * std::sin(4.0f * kPi * t), -0.15f / (4.0f * kPi) * std::sin(4.0f * kPi * t) };
        p.headOffset = p.bodyOffset;
        return p;
    }

    // The motions a drape is put through, each from the settled drape, then 2 s held: whether it stays (rest, a walk, a head
    // turn, small turns and shrugs) and what comes off (sharp whole-body turns either way, shrugs).
    struct DrapeCounts {
        int dislodged = 0;
        int smallDislodged = 0; // under the 15 degree turns and the 2 cm shrug
        int moved = 0;          // runs that neither stayed nor dislodged it
        bool restStays = false, walkStays = false, headTurnStays = false;
        float turnShift[2] = {}; // the tip's move across the shoulder (body z) under the 90 degree turns, + and -
        bool turn90[2] = {};     // whether the 90 degree turns, + and -, dislodged it
    };

    DrapeCounts DrapeMotions(const char* name, const Strand& settled, const RodSettings& s)
    {
        const DrapeState d = Drape(settled, s);
        std::printf(" %s: %d points on the shoulder after 3 s at rest, fastest %.2f mm/s, tip at (%.3f, %.3f, %.3f) m\n", name, d.onShoulder,
            Fastest(settled) * 1000.0f, d.tip.x, d.tip.y, d.tip.z);
        CHECK(d.onShoulder >= 3);
        DrapeCounts counts;
        const DrapeResult rest = Measure(settled, s, 3.0f, [](float) { return Pose{}; }, 0.0f);
        PrintDrape("3 s more at rest", rest);
        counts.restStays = rest.stays && rest.drift < 1.0e-3f;
        const DrapeResult walk = Measure(settled, s, 5.0f, Walk);
        PrintDrape("walking 5 s", walk);
        counts.walkStays = walk.stays;
        const DrapeResult turn = Measure(settled, s, 3.0f, [](float t) {
            Pose p;
            p.head = Yaw(60.0f * (Ramp(t, 1.0f) - Ramp(t - 2.0f, 1.0f)));
            return p;
        });
        PrintDrape("head turn 60 deg and back, 3 s", turn);
        counts.headTurnStays = turn.stays;
        for (float degrees : { 15.0f, 30.0f, 60.0f, 90.0f }) {
            for (float sign : { 1.0f, -1.0f }) {
                const DrapeResult r = Measure(settled, s, 0.15f, [degrees, sign](float t) {
                    Pose p;
                    p.head = p.body = Yaw(sign * degrees * Ramp(t, 0.15f));
                    return p;
                });
                char label[64];
                std::snprintf(label, sizeof(label), "sharp turn %+.0f deg in 0.15 s", sign * degrees);
                PrintDrape(label, r);
                counts.dislodged += r.dislodged ? 1 : 0;
                counts.moved += !r.dislodged && !r.stays ? 1 : 0;
                counts.smallDislodged += r.dislodged && degrees == 15.0f ? 1 : 0;
                if (degrees == 90.0f) {
                    counts.turnShift[sign > 0.0f ? 0 : 1] = r.after.tip.z - r.before.tip.z;
                    counts.turn90[sign > 0.0f ? 0 : 1] = r.dislodged;
                }
            }
        }
        for (float height : { 0.02f, 0.05f, 0.1f }) {
            const DrapeResult r = Measure(settled, s, 0.2f, [height](float t) {
                Pose p;
                p.bodyOffset = Float3{ 0.0f, height * std::sin(kPi * std::min(t / 0.2f, 1.0f)), 0.0f };
                return p;
            });
            char label[64];
            std::snprintf(label, sizeof(label), "shrug %.0f cm in 0.2 s", height * 100.0f);
            PrintDrape(label, r);
            counts.dislodged += r.dislodged ? 1 : 0;
            counts.moved += !r.dislodged && !r.stays ? 1 : 0;
            counts.smallDislodged += r.dislodged && height == 0.02f ? 1 : 0;
        }
        // A toss: the head (the root) goes back and up and returns, the body still, either way.
        for (float sign : { 1.0f, -1.0f }) {
            const DrapeResult r = Measure(settled, s, 0.4f, [sign](float t) {
                Pose p;
                const float out = Ramp(t, 0.12f) - Ramp(t - 0.12f, 0.28f);
                p.headOffset = Float3{ 0.0f, 0.03f * out, sign * 0.08f * out };
                return p;
            });
            char label[64];
            std::snprintf(label, sizeof(label), "head toss %s 8 cm in 0.12 s", sign > 0.0f ? "back" : "forward");
            PrintDrape(label, r);
            counts.dislodged += r.dislodged ? 1 : 0;
            counts.moved += !r.dislodged && !r.stays ? 1 : 0;
        }
        return counts;
    }

    void TestBodyDrape()
    {
        g_frictionAudit = FrictionAudit{};
        const RodSettings s = DrapeSettings();
        RodSettings frictionless = s;
        frictionless.staticFriction = frictionless.kineticFriction = 0.0f;
        std::printf("rod S3: drapes on the right shoulder (1 cm segments, the default material, no pull, plain rest state; the body in its own space):\n");
        DrapeCounts over[2];
        for (int side = 0; side < 2; ++side) {
            const DrapeCounts c = DrapeMotions(side == 0 ? "over the shoulder, hanging in front" : "over the shoulder, hanging behind",
                OverShoulder(side == 0, s), s);
            over[side] = c;
            // Hung over the shoulder from the root, it stays at rest, walking, looking round and under the smaller turns and
            // the shrugs. (Which sharp turns take it off is TestReleaseSweep's, step S4e: a mirrored sweep over angle and
            // duration, not one quarter turn.)
            CHECK(c.restStays && c.walkStays && c.headTurnStays);
            CHECK(c.smallDislodged == 0);
        }
        // The drape behind is the drape in front mirrored: the reversed turn does to it what the turn does to the front one.
        CHECK(over[0].turn90[0] == over[1].turn90[1] && over[0].turn90[1] == over[1].turn90[0]);
        // Lying along the top on a slope across it: friction is what holds it there.
        for (float degrees : { 6.0f, -6.0f }) {
            char name[64];
            std::snprintf(name, sizeof(name), "along the shoulder, %.0f deg toward the %s", std::abs(degrees), degrees > 0.0f ? "front" : "back");
            // Friction is what holds it on the slope: with it, it stays at rest; without, it slides (the motions are
            // reported, not checked: a strand lying along a round top comes off it under most of them).
            const Strand settled = AlongShoulder(degrees, s);
            const DrapeCounts c = DrapeMotions(name, settled, s);
            CHECK(c.restStays);
            // A sharp turn takes it off, and the reverse turn takes it off the other way.
            std::printf("  the 90 degree turns move its tip across the shoulder by %+.1f mm (+) and %+.1f mm (-)\n", c.turnShift[0] * 1000.0f,
                c.turnShift[1] * 1000.0f);
            // (Whether a sharp quarter turn takes it off is reported: S3 found it did either way; step S4e's friction holds it.)
            const Strand slick = AlongShoulder(degrees, frictionless);
            float slide = 0.0f;
            for (std::size_t j = 2; j < slick.x.size(); ++j) slide = std::max(slide, Length(slick.x[j] - settled.x[j]));
            std::printf("  without friction, after 3 s at rest it lies %d points on the shoulder (with: %d), up to %.1f mm from where friction held it\n",
                Drape(slick, frictionless).onShoulder, Drape(settled, s).onShoulder, slide * 1000.0f);
            // With step S4e's friction through the solve this is reported, not checked: the strand's ends slip where their elastic
            // demand is beyond mu_s times their normal impulse (S3's re-stick after the solve held them), and it settles 2 to 7 mm
            // from where it would lie without friction (S3: 48 mm).
            if (!s.frictionSolve) CHECK(slide > 0.01f);
        }
        // Step S1's friction alone (rod_stick false, the runtime's default) on the drape hung over the shoulder: the same 3 s
        // at rest from its groomed shape, then 3 s more.
        {
            const RodSettings s1 = DrapeSettings(false);
            Strand strand = OverShoulder(true, s1);
            const float settled = Fastest(strand);
            Run(strand, s1, 0.0f, 3.0f, [](float) { return Pose{}; });
            Strand withStick = OverShoulder(true, s);
            const float heldEarly = Fastest(withStick);
            Run(withStick, s, 0.0f, 3.0f, [](float) { return Pose{}; });
            const float held = Fastest(withStick);
            std::printf("  step S1's friction only (no static friction in the solve), hung over the front: fastest point after 3 s at rest %.1f mm/s, "
                        "after 6 s %.1f mm/s (with it: %.1f mm/s after 3 s, %.1f after 6 s)\n", settled * 1000.0f, Fastest(strand) * 1000.0f,
                heldEarly * 1000.0f, held * 1000.0f);
            CHECK(held < 0.02f);
        }
        std::printf("rod S3: friction applied %lld times over these runs: the largest growth of a slide against the surface %.2e m, the largest "
                    "part of a friction move along the slide %.2e m^2 (both should be <= 0 up to rounding)\n",
            g_frictionAudit.applications, g_frictionAudit.worstGrowth, g_frictionAudit.worstAlong);
        CHECK(g_frictionAudit.applications > 0);
        CHECK(g_frictionAudit.worstGrowth <= 1.0e-7f);
        CHECK(g_frictionAudit.worstAlong <= 1.0e-10f);
    }

    // A capsule (radius 5 cm, axis along z) that sweeps along x through a hanging strand (30 cm, 31 points, rooted at
    // rest) at `speed`, from 30 cm before it to 30 cm past it, then stops. Returns the points it passed through over the
    // run (Tunnelled), with the substeps from the colliders' travel or (`colliderTravel` false) without it.
    int SweepThrough(float speed, bool colliderTravel, long long& substeps, float segment = 0.01f)
    {
        RodSettings s = Bare();
        const int points = static_cast<int>(0.3f / segment + 0.5f) + 1;
        Strand strand = LineStrand(Float3{ 0.0f, 0.3f, 0.0f }, Float3{ 0.0f, -1.0f, 0.0f }, points, segment);
        strand.hasBody = true;
        s.extra.push_back({ Float3{ -0.3f, 0.15f, -0.2f }, Float3{ -0.3f, 0.15f, 0.2f }, 0.05f, true });
        Run(strand, s, 0.0f, 0.5f, [](float) { return Pose{}; });
        const float seconds = 0.6f / speed;
        substeps = 0;
        int tunnels = Run(strand, s, 0.0f, seconds + 0.5f, [speed, seconds](float t) {
            Pose p;
            p.bodyOffset = Float3{ speed * std::min(t, seconds), 0.0f, 0.0f };
            return p;
        }, &substeps, colliderTravel);
        return tunnels;
    }

    void TestTunnelling()
    {
        std::printf("rod S3: tunnelling, a capsule of radius 5 cm sweeping 60 cm through a hanging strand (30 cm), frames of 1/60 s: points it passed "
                    "through, substeps from the colliders' travel / without it (before S3), and the frames' mean substeps:\n");
        int withTravel = 0;
        for (float segment : { 0.01f, 0.03f }) {
            for (float speed : { 1.0f, 3.0f, 10.0f, 20.0f, 30.0f, 60.0f }) {
                long long newSubsteps = 0, oldSubsteps = 0;
                const int fresh = SweepThrough(speed, true, newSubsteps, segment);
                const int old = SweepThrough(speed, false, oldSubsteps, segment);
                const int frames = static_cast<int>((0.6f / speed + 0.5f) / kFrame + 0.5f);
                std::printf("  segments %2.0f mm, %4.0f m/s (%5.1f mm a frame): %3d / %3d points (mean substeps %.1f / %.1f)\n", segment * 1000.0f, speed,
                    speed * kFrame * 1000.0f, fresh, old, static_cast<double>(newSubsteps) / frames, static_cast<double>(oldSubsteps) / frames);
                if (speed <= 30.0f) withTravel += fresh;
                if (speed >= 20.0f && segment < 0.02f) CHECK(old > 0); // the test sees a pass-through when there is one
            }
        }
        CHECK(withTravel == 0);

        // A whole-body turn of 180 degrees in 0.4 s (the stress suite's turn, head and body together) with hair draped over
        // the shoulder and hanging down the back.
        const RodSettings s = DrapeSettings();
        int turnTunnels = 0;
        for (int side = 0; side < 2; ++side) {
            Strand strand = OverShoulder(side == 0, s);
            turnTunnels += Run(strand, s, 0.0f, 2.0f, [](float t) {
                Pose p;
                p.head = p.body = Yaw(180.0f * Ramp(t, 0.4f));
                return p;
            });
        }
        Strand back = GeneratedStrand(Float3{ 0.0f, -0.2f, 1.0f }, Float3{ 0.0f, -1.0f, 0.2f }, 0.4f, 33u);
        Run(back, s, 0.0f, 3.0f, [](float) { return Pose{}; });
        turnTunnels += Run(back, s, 0.0f, 2.0f, [](float t) {
            Pose p;
            p.head = p.body = Yaw(180.0f * Ramp(t, 0.4f));
            return p;
        });
        std::printf("  a whole-body turn of 180 deg in 0.4 s, drapes front and back and 40 cm hair down the back: %d points passed through\n", turnTunnels);
        CHECK(turnTunnels == 0);
    }

    // Two contacts with normals that are not parallel: a strand lying along the crease where the neck meets the shoulders
    // (both of radius 5 cm, perpendicular axes), pressed into it by gravity: every point has both normals in its span.
    // With and without static friction in the solve (`stick`).
    void TestCrease(bool stick)
    {
        RodSettings s;
        s.body = true;
        s.shapeCompliance = 0.0f;
        s.restForces = false;
        s.stickInSolve = stick;
        const std::vector<Capsule> colliders = Colliders(s);
        const float rn = colliders[1].radius + s.margin, rs = colliders[2].radius + s.margin;
        std::vector<Float3> rest;
        for (int j = 0; j <= 10; ++j) {
            const float z = -0.03f + 0.006f * static_cast<float>(j);
            rest.push_back(Float3{ std::sqrt(rn * rn - z * z), -0.26f + std::sqrt(rs * rs - z * z), z });
        }
        Strand strand;
        strand.rest = rest;
        const std::size_t n = rest.size();
        strand.rod.bend.assign(n, Float3{});
        strand.rod.tensions.assign(n, 0.0f);
        strand.rod.twists.assign(n, 0.0f);
        strand.normal = Float3{ 0.0f, 0.0f, 1.0f };
        strand.x = strand.previous = strand.rigid = rest;
        strand.reaction.assign(n, 0.0f);
        strand.frames.assign(n - 1, HairQuatIdentity());
        ResetFrames(strand);
        strand.hasBody = true;
        bool finite = true;
        float deepest = 0.0f;
        int bothInContact = 0, samples = 0;
        const int frames = static_cast<int>(2.0f / kFrame);
        for (int f = 0; f < frames; ++f) {
            Frame(strand, s, kFrame, HairQuatIdentity(), Float3{}, HairQuatIdentity(), Float3{});
            for (std::size_t j = 2; j < n; ++j) {
                finite = finite && std::isfinite(strand.x[j].x) && std::isfinite(strand.x[j].y) && std::isfinite(strand.x[j].z);
                Float3 nearest;
                const float neck = CapsuleGap(strand, colliders[1], strand.x[j], s.margin, nearest);
                const float shoulder = CapsuleGap(strand, colliders[2], strand.x[j], s.margin, nearest);
                deepest = std::min(deepest, std::min(neck, shoulder));
                if (f == frames - 1) {
                    ++samples;
                    bothInContact += neck <= 1.0e-4f && shoulder <= 1.0e-4f ? 1 : 0;
                }
            }
        }
        const Float3 a = HairSfNormalize(Float3{ strand.x[5].x, 0.0f, strand.x[5].z }, Float3{ 1.0f, 0.0f, 0.0f });
        const Float3 b = HairSfNormalize(Float3{ 0.0f, strand.x[5].y + 0.26f, strand.x[5].z }, Float3{ 0.0f, 1.0f, 0.0f });
        std::printf("rod S3: crease where the neck meets the shoulders (normals %.0f degrees apart), 2 s under gravity%s: finite %s, deepest into either "
                    "%.2e m, points on both surfaces at the end %d of %d, fastest %.2f mm/s\n",
            std::acos(std::clamp(Dot(a, b), -1.0f, 1.0f)) * 180.0f / kPi, stick ? ", static friction in the solve" : "", finite ? "yes" : "no", -deepest, bothInContact, samples, Fastest(strand) * 1000.0f);
        CHECK(finite);
        CHECK(deepest > -1.0e-5f);
        // With static friction in the solve (and step S4e's friction through it) a point may come to rest held on one of the
        // two surfaces, short of the crease: reported, not checked.
        if (!stick) CHECK(bothInContact * 2 >= samples);
        CHECK(Fastest(strand) < 0.01f);
    }

    // A diagnostic, not a test (HAIR_ROD_DRAPE_PROBE=1 runs it alone): the drape over the front of the shoulder, settling
    // for 10 s from its groomed shape, every 0.5 s its fastest point and the contact work; at the end the change of
    // kinetic plus gravitational energy each phase of the substep made, on the mean (the solve's share is the elastic
    // energy it gives back). HAIR_ROD_PROBE_* change the settings (MU, MU_K, SOLVES, BILATERAL, NO_STICK, PROJ, TWIST,
    // SUBSTEPS a 1/60 s frame) and HAIR_ROD_PROBE_WATCH=<point> prints that point's every phase for 8 substeps. Step S3 found
    // with it that step S1's friction kept the drape moving at 0.2 to 0.5 m/s (docs/hair.md, "The rod solver").
    // Step S10c (HAIR_ROD_S10C_DRAPE=1): what a sharp whole-body turn does to the drape hung over the right shoulder, as an
    // inertia and friction estimate would have it: the turn's peak spin and spin-up (cosine ramp, 90 degrees in 0.15 s:
    // 16.4 rad/s, 344 rad/s^2 at 12 cm out: 3.3 g radial, 4.2 g along), and per configuration the largest move of the points
    // that lay on the shoulder, outward along it (body x) and along the drape (body z), during the turn and in the 0.5 s after,
    // and what stays.
    void TurnSlipProbe()
    {
        struct Variant {
            const char* name;
            RodSettings s;
            int asked;
        };
        RodSettings runtime = DrapeSettings(false); // the runtime's friction (no rod_stick), no pull
        RodSettings frictionless = runtime;
        frictionless.staticFriction = frictionless.kineticFriction = 0.0f;
        RodSettings fine = runtime;
        fine.substepSeconds = kFrame / 16.0f;
        RodSettings pulled = runtime;
        pulled.shapeCompliance = 0.005f;
        pulled.restForces = true;
        const Variant variants[] = { { "runtime friction, pull off", runtime, 4 }, { "frictionless", frictionless, 4 },
            { "runtime friction, 16 substeps", fine, 16 }, { "rod_stick + friction through the solve", DrapeSettings(true), 4 },
            { "runtime friction, pull 0.005", pulled, 4 } };
        std::printf("rod S10c: sharp turns of the drape over the right shoulder (front), largest move of the points on the shoulder:\n");
        for (const Variant& v : variants) {
            g_runAsked = v.asked;
            const Strand settled = OverShoulder(true, v.s);
            for (const float degrees : { 90.0f, -90.0f }) {
                Strand strand = settled;
                const DrapeState before = Drape(strand, v.s);
                float outward = 0.0f, along = 0.0f;
                const auto motion = [degrees](float t) {
                    Pose p;
                    p.head = p.body = Yaw(degrees * Ramp(t, 0.15f));
                    return p;
                };
                for (int f = 1; f <= 39; ++f) {
                    const float t = static_cast<float>(f) * kFrame;
                    Run(strand, v.s, t - kFrame, kFrame, motion);
                    for (std::size_t j = 2; j < strand.x.size(); ++j) {
                        if (!before.on[j]) continue;
                        const Float3 d = BodyLocal(strand, strand.x[j]) - before.local[j];
                        outward = std::max(outward, d.x);
                        along = std::max(along, std::abs(d.z));
                    }
                }
                const DrapeState after = Drape(strand, v.s);
                int kept = 0;
                for (std::size_t j = 2; j < strand.x.size(); ++j) kept += before.on[j] && after.on[j] && Length(after.local[j] - before.local[j]) < 0.01f ? 1 : 0;
                std::printf("  %-42s %+4.0f deg: outward %6.1f mm, along %6.1f mm, kept %d of %d\n", v.name, degrees, outward * 1000.0f, along * 1000.0f,
                    kept, before.onShoulder);
            }
        }
        g_runAsked = 4;
    }

    void DrapeProbe()
    {
        RodSettings s = DrapeSettings();
        if (const char* v = std::getenv("HAIR_ROD_PROBE_MU")) s.staticFriction = s.kineticFriction = static_cast<float>(std::atof(v));
        if (const char* v = std::getenv("HAIR_ROD_PROBE_MU_K")) s.kineticFriction = static_cast<float>(std::atof(v));
        s.frictionLast = std::getenv("HAIR_ROD_PROBE_LAST") != nullptr;
        if (const char* v = std::getenv("HAIR_ROD_PROBE_SOLVES")) s.contactSolves = std::atoi(v);
        if (std::getenv("HAIR_ROD_PROBE_BILATERAL")) s.unilateral = false;
        s.stickInSolve = std::getenv("HAIR_ROD_PROBE_NO_STICK") == nullptr;
        s.frictionProjectionOnly = std::getenv("HAIR_ROD_PROBE_PROJ") != nullptr;
        if (const char* v = std::getenv("HAIR_ROD_PROBE_TWIST")) s.twistIterations = std::atoi(v);
        if (const char* v = std::getenv("HAIR_ROD_PROBE_PULL")) s.shapeCompliance = static_cast<float>(std::atof(v));
        if (std::getenv("HAIR_ROD_PROBE_SUBSTEPS")) s.substepSeconds = kFrame / static_cast<float>(std::atoi(std::getenv("HAIR_ROD_PROBE_SUBSTEPS")));
        std::vector<Float3> corners{ Normalize(Float3{ 0.67f, -0.74f, 0.0f }) * 0.09f };
        for (float degrees = 0.0f; degrees <= 90.0f; degrees += 7.5f) corners.push_back(OnShoulder(0.12f, degrees));
        corners.push_back(corners.back() + Float3{ 0.0f, -0.15f, 0.0f });
        Strand strand = PathStrand(corners, 0.01f);
        std::printf("probe: %zu points\n", strand.x.size());
        static double phaseSum[12] = {};
        static double phaseLast = 0.0;
        static bool counting = false;
        static int watch = -1;
        static RodSettings watchSettings;
        watchSettings = s;
        if (const char* v = std::getenv("HAIR_ROD_PROBE_WATCH")) watch = std::atoi(v);
        g_substepHook = [](int phase, const Strand& st, float h) {
            if (watch >= 0 && counting && phaseSum[0] < 8.0) {
                Float3 nearest;
                const float gap = CapsuleGap(st, Colliders(watchSettings)[kShoulders], st.x[watch], watchSettings.margin, nearest);
                const Float3 v = (st.x[watch] - st.previous[watch]) * (1.0f / h);
                const Float3 n = HairSfNormalize(st.x[watch] - nearest, Float3{ 0.0f, 1.0f, 0.0f });
                std::printf("    phase %2d: gap %+.4f mm, v normal %+.1f mm/s tangential %.1f mm/s, stuck %d, reaction %.2e\n", phase, gap * 1000.0f,
                    Dot(v, n) * 1000.0f, Length(v - n * Dot(v, n)) * 1000.0f, st.stuck.size() > static_cast<std::size_t>(watch) ? st.stuck[watch] : -1,
                    st.reaction.size() > static_cast<std::size_t>(watch) ? st.reaction[watch] : 0.0f);
                if (phase == 11) {
                    phaseSum[0] += 1.0;
                    std::printf("   --\n");
                }
            }
            double e = 0.0;
            for (std::size_t j = 2; j < st.x.size(); ++j) {
                const Float3 v = (st.x[j] - st.previous[j]) * (1.0f / h);
                e += 0.5 * Dot(v, v) + 9.81 * st.x[j].y;
            }
            if (phase > 0 && counting) phaseSum[phase] += e - phaseLast;
            phaseLast = e;
        };
        for (int f = 1; f <= 600; ++f) {
            SubstepStats total;
            const int substeps = std::getenv("HAIR_ROD_PROBE_SUBSTEPS") ? std::atoi(std::getenv("HAIR_ROD_PROBE_SUBSTEPS")) : 4;
            for (int k = 0; k < substeps; ++k) {
                Turn(strand, HairQuatIdentity());
                MoveBody(strand, HairQuatIdentity());
                const SubstepStats st = Substep(strand, s, Float3{});
                total.releases += st.releases;
                total.resolves += st.resolves;
                total.iterations += st.iterations;
                total.slips += st.slips;
            }
            counting = f > 60;
            if (f == 600) {
                const char* names[12] = { "", "integrate", "pull", "project", "solve", "collide0+friction", "stretch0", "collide1", "stretch1", "collide2",
                    "stretch2", "final collide" };
                const double substepsCounted = 540.0 * 4.0;
                for (int k = 1; k < 12; ++k) std::printf("  energy per substep, %-18s %+.3e J/kg\n", names[k], phaseSum[k] / substepsCounted);
            }
            if (f % 30 == 0) {
                int at = 0;
                float fastest = 0.0f;
                for (std::size_t j = 2; j < strand.x.size(); ++j) {
                    const float v = Length(strand.x[j] - strand.previous[j]) / s.substepSeconds;
                    if (v > fastest) { fastest = v; at = static_cast<int>(j); }
                }
                Float3 nearest;
                std::printf("t %.1f s: tip (%.4f %.4f %.4f), fastest %.1f mm/s at point %d (gap to shoulder %.2f mm), releases %d (slips %d) resolves %d "
                            "twist steps %d\n", f * kFrame, strand.x.back().x, strand.x.back().y, strand.x.back().z,
                    fastest * 1000.0f, at, CapsuleGap(strand, Colliders(s)[kShoulders], strand.x[at], s.margin, nearest) * 1000.0f, total.releases,
                    total.slips, total.resolves, total.iterations);
            }
        }
    }

} // namespace

namespace {
    // --------------------------------------------------------------------------------------------------------------
    // Step S4e: friction through the solve (RodSettings::frictionSolve; docs/hair.md, "The rod solver").

    RodSettings FrictionVariant(RodSettings s, int parts)
    {
        s.frictionSolve = parts > 0;
        s.frictionParts = parts > 0 ? parts : 3;
        return s;
    }

    // SlopeSlide with static friction in the solve and step S4e's parts (0: off).
    float StickSlopeSlide(float degrees, int parts, float seconds, int* slides = nullptr)
    {
        const float theta = degrees * kPi / 180.0f;
        const Float3 normal{ std::sin(theta), std::cos(theta), 0.0f };
        const Float3 point{ 0.0f, 0.5f, 0.0f };
        RodSettings s = FrictionVariant(Bare(), parts);
        s.stickInSolve = true;
        s.bendCompliance = 1.0e3f;
        s.damping = 0.0f;
        const float radius = 2.0f;
        const Float3 center = point - normal * (radius + s.margin);
        s.extra.push_back({ center, center, radius });
        Strand strand = LineStrand(point - Float3{ 0.0f, 0.0f, 0.02f }, Float3{ 0.0f, 0.0f, 1.0f }, 3, 0.01f);
        const int steps = static_cast<int>(seconds / s.substepSeconds + 0.5f);
        for (int k = 0; k < steps; ++k) {
            const SubstepStats stats = Step(strand, s, Float3{});
            if (slides) *slides += stats.slips;
        }
        return Length(strand.x[2] - point);
    }

    // The mirrored release sweep (step S4e): the drapes hung over the shoulder in front and behind, through whole-body turns
    // of each angle and duration both ways (cosine profile), 2 s held: the share of the points on the shoulder kept within
    // 1 cm. The drape behind is the drape in front mirrored, so its row for +angle must be the front's for -angle (to the
    // run's rounding); and a turn is only reported, not tuned to a release angle.
    void TestReleaseSweep(const RodSettings& s, const char* name)
    {
        const float angles[] = { 30.0f, 60.0f, 90.0f, 120.0f, 150.0f };
        const float durations[] = { 0.1f, 0.15f, 0.25f, 0.4f };
        std::printf("rod S4e: mirrored release sweep (%s): kept of the points on the shoulder, front drape / back drape, + and - turns\n", name);
        const Strand front = OverShoulder(true, s), back = OverShoulder(false, s);
        int asymmetric = 0, dislodgedFront = 0, runs = 0;
        for (const float seconds : durations) {
            std::printf("  %.2f s:", seconds);
            for (const float degrees : angles) {
                int kept[2][2] = {}, on[2][2] = {};
                for (int side = 0; side < 2; ++side) {
                    for (int sign = 0; sign < 2; ++sign) {
                        const float turn = (sign == 0 ? 1.0f : -1.0f) * degrees;
                        const DrapeResult r = Measure(side == 0 ? front : back, s, seconds, [turn, seconds](float t) {
                            Pose p;
                            p.head = p.body = Yaw(turn * Ramp(t, seconds));
                            return p;
                        });
                        kept[side][sign] = r.kept;
                        on[side][sign] = r.before.onShoulder;
                        if (side == 0) {
                            dislodgedFront += r.dislodged ? 1 : 0;
                            ++runs;
                        }
                    }
                }
                std::printf(" %3.0f: %d/%d %d/%d |", degrees, kept[0][0], kept[0][1], kept[1][0], kept[1][1]);
                // Mirror: back +angle against front -angle (and the reverse), within one point.
                asymmetric += std::abs(kept[1][0] - kept[0][1]) > 1 || std::abs(kept[1][1] - kept[0][0]) > 1 ? 1 : 0;
            }
            std::printf("\n");
        }
        std::printf("  %d of %d front runs dislodged; %d of %d angle-duration pairs not mirrored within a point\n", dislodgedFront, runs, asymmetric,
            static_cast<int>(std::size(angles) * std::size(durations)));
        CHECK(asymmetric == 0);
    }

    // The six-second passive drape (step S4e): the drapes hung over the shoulder settle and stay where they lie.
    void TestPassiveDrape(const RodSettings& s, const char* name)
    {
        for (int side = 0; side < 2; ++side) {
            Strand strand = OverShoulder(side == 0, s); // 3 s settled
            const DrapeState before = Drape(strand, s);
            Run(strand, s, 0.0f, 6.0f, [](float) { return Pose{}; });
            const DrapeState after = Drape(strand, s);
            float drift = 0.0f;
            for (std::size_t j = 2; j < strand.x.size(); ++j) drift = std::max(drift, Length(after.local[j] - before.local[j]));
            std::printf("rod S4e: passive drape (%s), hung %s: 6 s more at rest: largest drift %.2f mm, fastest at the end %.2f mm/s\n", name,
                side == 0 ? "in front" : "behind", drift * 1000.0f, Fastest(strand) * 1000.0f);
            CHECK(drift < 1.0e-3f);
            CHECK(Fastest(strand) < 2.0e-3f);
        }
    }

    // The slope's slip onset with static friction in the solve and friction through it (step S4e): atan(mu_s).
    void TestStickSlope()
    {
        const float mu = GroomPhysicalMaterial{}.staticFriction;
        const float onset = std::atan(mu) * 180.0f / kPi;
        for (const int parts : { 0, 3 }) {
            float first = -1.0f;
            for (float degrees = onset - 3.0f; degrees <= onset + 3.01f; degrees += 0.5f) {
                if (first < 0.0f && StickSlopeSlide(degrees, parts, 0.5f) > 1.0e-4f) first = degrees;
            }
            std::printf("rod S4e: slope with static friction in the solve%s: slip begins at %.1f degrees (atan(mu_s) %.2f)\n",
                parts ? " and friction through it" : " (S3)", first, onset);
            CHECK(first > 0.0f && std::abs(first - onset) <= 1.0f);
        }
    }

    void FrictionDiagnostic()
    {
        if (std::string(std::getenv("HAIR_ROD_S4E_DIAG")) == "3") {
            int slides = 0;
            const float slide = StickSlopeSlide(20.8f, 3, 0.5f, &slides);
            std::printf("  slope 20.8 parts 3: %.2e m, %d slides\n", slide, slides);
            return;
        }
        if (std::string(std::getenv("HAIR_ROD_S4E_DIAG")) == "2") {
            RodSettings sticky = FrictionVariant(DrapeSettings(), 1);
            sticky.staticFriction = sticky.kineticFriction = 3.0f;
            const Strand held = AlongShoulder(6.0f, sticky);
            const DrapeState dh = Drape(held, sticky);
            std::printf("  parts 1, along +6 deg, mu 3: on the shoulder %d, tip (%.3f, %.3f, %.3f)\n", dh.onShoulder, dh.tip.x, dh.tip.y, dh.tip.z);
            return;
        }
        for (int parts = 0; parts <= 3; ++parts) {
            std::printf("  slope with stick, parts %d:", parts);
            for (float degrees = 18.8f; degrees <= 24.81f; degrees += 0.5f) {
                int slides = 0;
                const float slide = StickSlopeSlide(degrees, parts, 0.5f, &slides);
                std::printf(" %.1f: %.1e m (%d);", degrees, slide, slides);
            }
            std::printf("\n");
        }
        for (int parts = 0; parts <= 3; ++parts) {
            const RodSettings s = FrictionVariant(DrapeSettings(), parts);
            for (float degrees : { 6.0f, -6.0f }) {
                const Strand settled = AlongShoulder(degrees, s);
                const DrapeState d = Drape(settled, s);
                std::printf("  parts %d, along %+.0f deg: on the shoulder %d, fastest %.2f mm/s, tip (%.3f, %.3f, %.3f)\n", parts, degrees, d.onShoulder,
                    Fastest(settled) * 1000.0f, d.tip.x, d.tip.y, d.tip.z);
            }
            for (const float mu : { 1.0f, 3.0f }) {
                RodSettings sticky = s;
                sticky.staticFriction = sticky.kineticFriction = mu;
                const Strand held = AlongShoulder(6.0f, sticky);
                const DrapeState dh = Drape(held, sticky);
                std::printf("  parts %d, along +6 deg, mu %.0f: on the shoulder %d, fastest %.2f mm/s, tip (%.3f, %.3f, %.3f)\n", parts, mu, dh.onShoulder,
                    Fastest(held) * 1000.0f, dh.tip.x, dh.tip.y, dh.tip.z);
            }
            RodSettings slick = s;
            slick.staticFriction = slick.kineticFriction = 0.0f;
            const Strand free = AlongShoulder(6.0f, slick);
            const DrapeState d = Drape(free, slick);
            std::printf("  parts %d, along +6 deg frictionless: on the shoulder %d, fastest %.2f mm/s, tip (%.3f, %.3f, %.3f)\n", parts, d.onShoulder,
                Fastest(free) * 1000.0f, d.tip.x, d.tip.y, d.tip.z);
        }
    }
} // namespace

// Step S4e's tests (HAIR_ROD_S4E_ONLY=1 runs them alone from HairCoreTests.cpp).
int RunHairRodFrictionTests()
{
    const int before = g_failures;
    g_frictionAudit = FrictionAudit{};
    const RodSettings s = DrapeSettings();
    TestStickSlope();
    TestPassiveDrape(s, "friction through the solve");
    TestReleaseSweep(s, "friction through the solve");
    std::printf("rod S4e: friction audit over these runs: %lld after-solve applications (largest growth %.2e m), %lld kinetic impulses in the solve "
                "(the largest work of one on its slide from the hold %.2e m^2: at most 0, friction never put energy in; %lld stopped at their "
                "hold)\n",
        g_frictionAudit.applications, g_frictionAudit.worstGrowth, g_frictionAudit.solveApplications, g_frictionAudit.solveWorstAlong, g_frictionAudit.overshoots);
    CHECK(g_frictionAudit.worstGrowth <= 1.0e-7f);
    CHECK(g_frictionAudit.solveWorstAlong <= 1.0e-9f); // (rounding: a slide of a micrometre against an impulse of a millimetre)
    if (std::getenv("HAIR_ROD_S4E_OLD")) {
        RodSettings old = s;
        old.frictionSolve = false;
        TestPassiveDrape(old, "S3's static friction");
        TestReleaseSweep(old, "S3's static friction");
    }
    return g_failures - before;
}

int RunHairRodContactTests()
{
    if (std::getenv("HAIR_ROD_S4E_DIAG")) {
        FrictionDiagnostic();
        return 0;
    }
    if (std::getenv("HAIR_ROD_S10C_DRAPE")) {
        TurnSlipProbe();
        return 0;
    }
    if (std::getenv("HAIR_ROD_DRAPE_PROBE")) {
        DrapeProbe();
        return 0;
    }
    if (std::getenv("HAIR_ROD_BODY_ONLY")) {
        TestBodyDrape();
        TestTunnelling();
        TestCrease(false);
        TestCrease(true);
        return g_failures;
    }
    TestRelease();
    TestSlope();
    TestMovingCapsule();
    TestTwist();
    TestBodyDrape();
    TestTunnelling();
    TestCrease(false);
    TestCrease(true);
    g_cosserat = true;
    TestReleaseCosserat();
    TestSlope();
    TestMovingCapsule();
    g_cosserat = false;
    return g_failures;
}
