// Step S4b's tests of the rod solver (docs/hair.md, "Rest-state inverse and pull-off gate (S4b)"): energy conservation of
// the elastic forces (the bend rows as the exact gradient of the bend energy against step S0's Gauss-Newton rows), the
// regularized rest-state inverse (residuals, bounds, contact reactions), and the stability check with local stiffening.
// Run from HairCoreTests.cpp's main() (HAIR_ROD_REST_ONLY=1 runs these alone). HAIR_ROD_ENERGY_SECONDS sets the energy
// runs' length (10 s).

#include "Hair/GroomBuilder.h"
#include "Hair/HairRod.h"
#include "Hair/HairRodCpu.h"
#include "Hair/HairRodShared.h"
#include "Hair/ProceduralGroom.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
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

    constexpr float kHead = 0.09f;
    constexpr float kPi = 3.14159265358979f;

    // hair_stress.cs's combed groom in metres on the 9 cm head (25 cm, leaving the scalp at 15 degrees toward the back
    // and down, lying on the head under its droop), or the radial straight groom (exit 90 degrees).
    ProceduralGroomSettings Combed(std::uint32_t strands, float exitDegrees = 15.0f, float length = 0.25f, std::uint32_t seed = 14u)
    {
        ProceduralGroomSettings g;
        g.strandCount = strands;
        g.pointsPerStrand = 33u;
        g.seed = seed;
        g.strandLength = length;
        g.droop = 6.0f;
        g.capRadius = kHead;
        g.exitAngleRadians = exitDegrees * kPi / 180.0f;
        g.combDirection = Float3{ 0.0f, -0.4f, 1.0f };
        return g;
    }

    struct Guide {
        std::vector<Float3> points;
        Float3 normal;
        RodRest rest;
    };

    BuiltGroom Build(const ProceduralGroomSettings& g, std::uint32_t level, std::uint32_t guides)
    {
        GroomBuildSettings build;
        build.maxVertexLevel = level;
        build.minVertexLevel = level;
        build.maxGuideCount = guides;
        BuiltGroom groom;
        std::string error;
        CHECK(BuildGroom(GenerateGroomOnSphereCap(g), nullptr, build, groom, &error));
        return groom;
    }

    std::vector<Guide> GuidesOf(const BuiltGroom& groom)
    {
        std::vector<Guide> guides;
        std::size_t row = 0u;
        for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
            const std::uint32_t strandIndex = groom.guideStrandIndices[rank];
            const HairStrandRecord& record = groom.strands[strandIndex];
            const HairClusterHeader& cluster = groom.clusters[record.clusterIndex];
            const std::uint32_t count = HairStrandPointCount(cluster.vertexLevel);
            Guide guide;
            for (std::uint32_t i = 0; i < count; ++i) guide.points.push_back(DecodeHairPointPosition(cluster, groom.points[record.pointOffset + i]));
            guide.normal = groom.rootBindings[strandIndex].restNormal;
            guide.rest = UnpackRodRest(std::span<const HairGuideRodRest>(groom.guideRodRest).subspan(row, count));
            row += count;
            guides.push_back(std::move(guide));
        }
        return guides;
    }

    Strand StrandOf(const Guide& guide)
    {
        Strand s;
        s.rest = guide.points;
        s.rod = guide.rest;
        s.normal = guide.normal;
        s.x = s.previous = s.rigid = s.rest;
        s.frames.assign(s.rest.size() - 1, HairQuatIdentity());
        ResetFrames(s);
        s.reaction.assign(s.rest.size(), 0.0f);
        return s;
    }

    // The strand's energy per unit mass of a point (every point a unit mass standing for rho A l): kinetic (the velocity
    // over the last substep), gravitational and elastic (each row's value squared over twice its compliance, the frames
    // as the substep left them).
    double Energy(const Strand& strand, const RodSettings& s)
    {
        const int n = static_cast<int>(strand.x.size());
        double e = 0.0;
        for (int j = 2; j < n; ++j) {
            const Float3 v = (strand.x[j] - strand.previous[j]) * (1.0f / s.substepSeconds);
            e += 0.5 * Dot(v, v) - Dot(s.gravity, strand.x[j]);
            const HairRodRows rows = Rows(strand, j, s);
            const double bend = BendCompliance(strand, j, s);
            e += 0.5 * (static_cast<double>(rows.value.x) * rows.value.x + static_cast<double>(rows.value.y) * rows.value.y) / bend;
            e += 0.5 * static_cast<double>(rows.value.z) * rows.value.z / HAIR_ROD_STRETCH_COMPLIANCE;
            e += 0.5 * static_cast<double>(rows.value.w) * rows.value.w * s.twistRatio / bend;
        }
        return e;
    }

    // The free points turned about the root by `angle` about the horizontal axis across the strand (pulled out of shape;
    // the frames follow), at rest.
    void PullOut(Strand& strand, float angle)
    {
        const Float3 chord = strand.x.back() - strand.x[0];
        const Float3 axis = HairSfNormalize(Cross(chord, Float3{ 0.0f, 1.0f, 0.0f }), Float3{ 1.0f, 0.0f, 0.0f });
        const HairQuat turn = HairQuatAxisAngle(axis, angle);
        for (std::size_t j = 2; j < strand.x.size(); ++j) strand.x[j] = strand.x[1] + HairQuatRotate(turn, strand.x[j] - strand.x[1]);
        strand.previous = strand.x;
        ResetFrames(strand);
    }

    // -----------------------------------------------------------------------------------------------------------------
    // 1. Energy conservation: no drag, no contact, no pull, the sag-free rest state on, a guide pulled 50 degrees out of
    // shape and let go. A conservative force with a stable implicit step can only lose energy (backward Euler's damping);
    // a non-conservative one can gain it.

    struct EnergyRun {
        double gain = 0.0;  // the largest E(t) - E(0), over the energy the release had to give (E(0) - E at the groomed shape)
        double final = 0.0; // E(end) - E(0), likewise
        bool finite = true;
    };

    EnergyRun RunEnergy(const Guide& guide, RodSettings s, float seconds)
    {
        Strand rest = StrandOf(guide);
        const double restEnergy = Energy(rest, s);
        Strand strand = rest;
        PullOut(strand, 50.0f * kPi / 180.0f);
        // Settle the frames onto the pulled shape (quasistatic twist) before measuring.
        for (int k = 0; k < 8; ++k) UpdateFrames(strand, s, k > 2);
        const double start = Energy(strand, s);
        const double scale = std::max(start - restEnergy, 1.0e-9);
        EnergyRun run;
        const int steps = static_cast<int>(seconds / s.substepSeconds);
        for (int k = 0; k < steps; ++k) {
            Substep(strand, s, Float3{});
            const double e = Energy(strand, s);
            if (!std::isfinite(e)) {
                run.finite = false;
                break;
            }
            run.gain = std::max(run.gain, (e - start) / scale);
            run.final = (e - start) / scale;
        }
        return run;
    }

    void TestEnergyConservation()
    {
        const float seconds = std::getenv("HAIR_ROD_ENERGY_SECONDS") ? static_cast<float>(std::atof(std::getenv("HAIR_ROD_ENERGY_SECONDS"))) : 10.0f;
        std::printf("rod S4b: energy of a free guide pulled 50 deg out of its sag-free rest shape, no drag, no contact, no pull, %.0f s at 1/240 s\n",
            static_cast<double>(seconds));
        struct Config {
            const char* name;
            std::uint32_t level;
            float exit;
            float twistScale; // on GJ / EI (0.107: a twist bonding exponent of 1 at the defaults)
        };
        const Config configs[] = {
            { "combed, 9 points (3 cm segments)", 3u, 15.0f, 1.0f },
            { "combed, 9 points, b_t 1", 3u, 15.0f, 0.107f },
            { "combed, 33 points", 5u, 15.0f, 1.0f },
            { "radial, 9 points", 3u, 90.0f, 1.0f },
            { "radial, 33 points", 5u, 90.0f, 1.0f },
        };
        for (const Config& config : configs) {
            const BuiltGroom groom = Build(Combed(256u, config.exit), config.level, 8u);
            const std::vector<Guide> guides = GuidesOf(groom);
            for (const int form : { 0, 1, 2 }) {
                const bool exact = form != 0; // step S4c's fold-aware rows (form 2) are exact too
                RodSettings s;
                s.shapeCompliance = 0.0f;
                s.damping = 0.0f;
                s.head = false;
                s.contactSolve = false;
                s.twistRatio *= config.twistScale;
                s.exactBend = form == 1;
                s.foldBend = form == 2;
                double worstGain = 0.0, worstFinal = -1e30, bestFinal = 1e30;
                bool finite = true;
                for (const Guide& guide : guides) {
                    const EnergyRun run = RunEnergy(guide, s, seconds);
                    worstGain = std::max(worstGain, run.gain);
                    worstFinal = std::max(worstFinal, run.final);
                    bestFinal = std::min(bestFinal, run.final);
                    finite = finite && run.finite;
                }
                std::printf("  %-36s %-13s largest gain over the start %.4f of the released energy; at the end %+.3f to %+.3f%s\n", config.name,
                    form == 2 ? "fold-aware" : exact ? "exact rows" : "Gauss-Newton", worstGain, bestFinal, worstFinal, finite ? "" : " (NOT FINITE)");
                // With the exact rows the energy stays bounded by where it started (to 1% of what the release gave).
                if (exact) {
                    CHECK(finite);
                    CHECK(worstGain < 0.01);
                }
            }
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // 2. The inverse.

    void TestInverse()
    {
        std::printf("rod S4b: the rest-state inverse\n");
        RodInverseSettings settings;
        settings.compliances = RodCompliancesOf(GroomPhysicalMaterial{});
        // a) No colliders: the walk's answer.
        {
            const std::vector<Guide> guides = GuidesOf(Build(Combed(512u, 90.0f), 5u, 32u));
            float residual = 0.0f, share = 0.0f;
            int iterations = 0;
            for (const Guide& guide : guides) {
                RodRest rest;
                RodInverseStats stats;
                CHECK(SolveRodRestInverse(guide.points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, guide.normal, {}, settings, {}, rest, stats));
                residual = std::max(residual, std::max(stats.forceResidual, stats.torqueResidual * kRodBuildGravity));
                share = std::max(share, std::abs(stats.prestressShare - 1.0f));
                iterations = std::max(iterations, stats.iterations);
                const RodRestResidual check = RodRestResidualAt(guide.points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, guide.normal, rest);
                CHECK(check.force < 1.0e-2f);
                CHECK(stats.boundsActive == 0);
            }
            std::printf("  no colliders (radial, 33 points, 32 guides): residual %.2e m/s^2, prestress off the walk's by %.2e, %d iterations at most\n",
                static_cast<double>(residual), static_cast<double>(share), iterations);
            CHECK(residual < 1.0e-2f);
            CHECK(share < 1.0e-2f);
        }
        // b) The combed groom on the head: points near the scalp lean on it, the rows carry less, nothing violates its bound.
        {
            const RodCollider head{ Float3{}, Float3{}, kHead };
            for (const std::uint32_t level : { 3u, 5u }) {
                const std::vector<Guide> guides = GuidesOf(Build(Combed(512u), level, 32u));
                float residual = 0.0f, shift = 0.0f, walkShift = 0.0f;
                double prestress = 0.0, contact = 0.0;
                int contacts = 0, iterations = 0, bounded = 0;
                for (const Guide& guide : guides) {
                    RodRest rest;
                    RodInverseStats stats;
                    CHECK(SolveRodRestInverse(guide.points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, guide.normal, std::span<const RodCollider>(&head, 1),
                        settings, {}, rest, stats));
                    RodInverseStats walk;
                    RodRest walkRest;
                    RodInverseSettings none = settings;
                    SolveRodRestInverse(guide.points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, guide.normal, {}, none, {}, walkRest, walk);
                    // A guide whose rest moves its bounds hold back (the cap the runtime has too) is not balanced there: its residual is reported, not checked.
                    if (stats.boundsActive == 0) residual = std::max(residual, stats.forceResidual);
                    shift = std::max(shift, stats.largestShift);
                    walkShift = std::max(walkShift, walk.largestShift);
                    prestress += stats.prestressShare;
                    contact += stats.contactShare;
                    contacts += stats.contactPoints;
                    iterations = std::max(iterations, stats.iterations);
                    bounded += stats.boundsActive > 0 ? 1 : 0;
                }
                std::printf("  combed on the head, %u points, 32 guides: %d points may lean on it; prestress %.3f of the walk's (mean), weight on the head "
                            "%.3f; residual %.2e m/s^2 (guides within their bounds); largest rest move asked %.3f of a segment (walk %.3f); %d iterations at most; %d guides at a bound\n",
                    level == 3u ? 9u : 33u, contacts, prestress / guides.size(), contact / guides.size(), static_cast<double>(residual),
                    static_cast<double>(shift), static_cast<double>(walkShift), iterations, bounded);
                CHECK(contacts > 0);
                CHECK(contact > 0.0);
                CHECK(prestress / guides.size() <= 1.001);
                CHECK(residual < 2.0e-2f);
                CHECK(shift <= walkShift * 1.001f);
            }
        }
        // c) Bounds: a 25 cm strand held out level, of one real fibre (b 1): the walk's rest moves are far past the cap; the
        // inverse keeps them within it and says what it could not balance.
        {
            Guide guide;
            for (int j = 0; j < 17; ++j) guide.points.push_back(Float3{ 0.25f * j / 16.0f, 0.0f, 0.0f });
            guide.normal = Float3{ 1.0f, 0.0f, 0.0f };
            GroomPhysicalMaterial fibre;
            fibre.fibreCount = 1.0f;
            fibre.bondingExponent = 1.0f;
            RodInverseSettings soft = settings;
            soft.compliances = RodCompliancesOf(fibre);
            RodRest rest;
            RodInverseStats stats;
            CHECK(SolveRodRestInverse(guide.points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, guide.normal, {}, soft, {}, rest, stats));
            std::printf("  a level 25 cm single fibre: largest rest move asked %.3f of a segment (cap %.2f), twist %.3f rad, "
                        "residual %.3f m/s^2, %d bounds active, %d iterations\n",
                static_cast<double>(stats.largestShift), static_cast<double>(soft.maxShift), static_cast<double>(stats.largestTwist),
                static_cast<double>(stats.forceResidual), stats.boundsActive, stats.iterations);
            CHECK(stats.boundsActive > 0);
            CHECK(stats.forceResidual > 0.1f);
            // Stiffened by the factors the inverse asks for (stiffenToBounds), the same strand is balanced within its bounds.
            RodRest stiffRest;
            RodInverseStats stiff;
            CHECK(SolveRodRestInverse(guide.points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, guide.normal, {}, soft, stats.boundFactor, stiffRest, stiff));
            float largest = 1.0f;
            for (float f : stats.boundFactor) largest = std::max(largest, f);
            std::printf("    stiffened by the factors it asks (up to x%.1f, a %.0f um fibre): largest rest move %.3f, residual %.2e m/s^2, %d bounds active\n",
                static_cast<double>(largest), 40.0 * std::sqrt(static_cast<double>(largest)), static_cast<double>(stiff.largestShift),
                static_cast<double>(stiff.forceResidual), stiff.boundsActive);
            CHECK(stiff.boundsActive == 0);
            CHECK(stiff.forceResidual < 2.0e-2f);        }
        // d) Cost: a whole combed groom's guides (2,000 strands; every guide of every level).
        {
            BuiltGroom groom = Build(Combed(2000u), 5u, 4096u);
            const RodCollider head{ Float3{}, Float3{}, kHead };
            const RodInverseApplyStats stats = ApplyRodInverse(groom, std::span<const RodCollider>(&head, 1), settings, nullptr);
            std::printf("  ApplyRodInverse on %u guides: %.3f s, %.1f iterations mean (%u most), residual %.2e m/s^2, %u contact points, %u guides bounded, "
                        "prestress %.3f of the walk's, weight on the head %.3f\n",
                stats.guides, static_cast<double>(stats.inverseSeconds), static_cast<double>(stats.iterationsMean), stats.iterationsMax,
                static_cast<double>(stats.forceResidualMax), stats.contactPoints, stats.boundedGuides, static_cast<double>(stats.prestressShareMean),
                static_cast<double>(stats.contactShareMean));
            CHECK(stats.forceResidualMax < 2.0e-2f);
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // 3. The stability check.

    void TestStability()
    {
        std::printf("rod S4b: the stability check (release then a kick, the pull off, static friction in the solve, exact bend rows)\n");
        RodStabilitySettings settings;
        settings.material.twistBondingExponent = 1.0f;
        // a) A strand hanging straight down: stable, nothing to stiffen.
        {
            Guide guide;
            for (int j = 0; j < 17; ++j) guide.points.push_back(Float3{ 0.0f, -0.25f * j / 16.0f, 0.0f });
            guide.normal = Float3{ 0.0f, -1.0f, 0.0f };
            CHECK(SolveRodRest(guide.points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, guide.normal, guide.rest));
            std::vector<float> stiffness;
            const RodStabilityResult r = RodStabilityCheck(guide.points, guide.rest, guide.normal, {}, settings, stiffness);
            std::printf("  hanging 25 cm: drift %.2f / %.2f mm, end speed %.1f mm/s, %d rows stiffened, stable %d\n", 1e3 * r.releaseDrift, 1e3 * r.perturbedDrift,
                1e3 * r.endSpeed, r.stiffenedRows, r.stable ? 1 : 0);
            CHECK(r.stable);
            CHECK(r.stiffenedRows == 0);
        }
        // b) A 15 cm strand rising at 60 degrees from a clamp, of 100 loose fibres (b 1, 40 um; self-supporting upright to
        // 9.5 cm): the sag-free rest state is an equilibrium the strand cannot keep; stiffening the joints that give holds it.
        {
            Guide guide;
            const Float3 dir = HairSfNormalize(Float3{ 0.5f, 0.866f, 0.0f }, Float3{ 0, 1, 0 });
            for (int j = 0; j < 17; ++j) guide.points.push_back(dir * (0.15f * j / 16.0f));
            guide.normal = dir;
            CHECK(SolveRodRest(guide.points, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, guide.normal, guide.rest));
            RodStabilitySettings soft = settings;
            soft.material.bondingExponent = 1.0f;
            soft.rounds = 0;
            std::vector<float> none;
            const RodStabilityResult before = RodStabilityCheck(guide.points, guide.rest, guide.normal, {}, soft, none);
            soft.rounds = 8;
            soft.maxFactor = 64.0f;
            std::vector<float> stiffness;
            const RodStabilityResult after = RodStabilityCheck(guide.points, guide.rest, guide.normal, {}, soft, stiffness);
            std::printf("  rising 15 cm at 60 deg, b 1: without stiffening drift %.1f / %.1f mm (stable %d); stiffened %d rows up to x%.0f in %d rounds: "
                        "drift %.2f / %.2f mm, end speed %.1f mm/s (stable %d)\n",
                1e3 * before.releaseDrift, 1e3 * before.perturbedDrift, before.stable ? 1 : 0, after.stiffenedRows, after.largestFactor, after.rounds,
                1e3 * after.releaseDrift, 1e3 * after.perturbedDrift, 1e3 * after.endSpeed, after.stable ? 1 : 0);
            CHECK(!before.stable);
            CHECK(after.stiffenedRows > 0);
            CHECK(std::max(after.releaseDrift, after.perturbedDrift) < 0.5f * std::max(before.releaseDrift, before.perturbedDrift));
            CHECK(static_cast<int>(stiffness.size()) == 17);
        }
        // c) The combed groom on the head, inverse then check, 32 guides of 9 and of 33 points.
        {
            const RodCollider head{ Float3{}, Float3{}, kHead };
            for (const std::uint32_t level : { 3u, 5u }) {
                BuiltGroom groom = Build(Combed(512u), level, 32u);
                RodInverseSettings inverse;
                inverse.compliances = RodCompliancesOf(settings.material);
                const RodInverseApplyStats stats = ApplyRodInverse(groom, std::span<const RodCollider>(&head, 1), inverse, &settings);
                std::printf("  combed on the head, %u points: %u of %u guides unstable; %u guides / %u of %u rows stiffened (x%.0f at most); release drift "
                            "median %.2f p95 %.2f max %.2f mm, perturbed %.2f / %.2f / %.2f mm; %.2f s\n",
                    level == 3u ? 9u : 33u, stats.unstable, stats.checked, stats.stiffenedGuides, stats.stiffenedRows, stats.rows,
                    static_cast<double>(stats.largestFactor), 1e3 * stats.releaseDriftMedian, 1e3 * stats.releaseDriftP95, 1e3 * stats.releaseDriftMax,
                    1e3 * stats.perturbedDriftMedian, 1e3 * stats.perturbedDriftP95, 1e3 * stats.perturbedDriftMax, static_cast<double>(stats.stabilitySeconds));
                CHECK(stats.checked == stats.guides);
            }
        }
    }

} // namespace

int RunHairRodRestTests()
{
    const auto start = std::chrono::steady_clock::now();
    if (!std::getenv("HAIR_ROD_REST_SKIP_ENERGY")) TestEnergyConservation();
    TestInverse();
    TestStability();
    std::printf("rod S4b tests: %.1f s\n", std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count());
    return g_failures;
}
