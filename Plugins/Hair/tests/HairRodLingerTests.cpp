// Step S4c's tests of the rod solver (docs/hair.md, "Lingering fixes (S4c)"), on the CPU version of its substep
// (HairRodCpu.h, the shader's text). Run from HairCoreTests.cpp's main() (HAIR_ROD_S4C_ONLY=1 runs these alone).
//
// Contact admission (RodSettings::admitContacts, hair.sim rod_admit): a free point that a solve takes into a collider is
// a contact row of the next solve, with its gap.
// - A contact the solve creates: a strand whose bend pulls it down onto a sphere just under it, from rest: how deep the
//   last solve of a substep leaves a point inside (what the projections then push out), with and without admission.
// - The same onto a sphere that moves under the strand, onto the crease of two capsules, and with a solve budget of one
//   and two (the retry budget spent).
// Fold-aware bend (RodSettings::foldBend, hair.sim rod_fold):
// - Escape: a guide folded back at its first free joint (170 degrees), no gravity: the old bend energy has a minimum at
//   the reversal and keeps it there; the arc energy brings it forward.
// - Entry: a free strand of the radial stress groom in strong gusting wind (the case that tore before the twist row had
//   its guard): strain, folding, and that nothing becomes non-finite.

#include "Hair/GroomBuilder.h"
#include "Hair/HairRod.h"
#include "Hair/HairRodCpu.h"
#include "Hair/HairRodShared.h"
#include "Hair/ProceduralGroom.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <span>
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

    // A strand from `rest` (groom space = world), the plain rest state, at `x` (default: the rest shape), at rest.
    Strand MakeStrand(const std::vector<Float3>& rest, const std::vector<Float3>* x = nullptr)
    {
        Strand strand;
        strand.rest = rest;
        const std::size_t n = rest.size();
        strand.rod.bend.assign(n, Float3{});
        strand.rod.tensions.assign(n, 0.0f);
        strand.rod.twists.assign(n, 0.0f);
        strand.normal = Normalize(rest[1] - rest[0]);
        strand.x = x ? *x : rest;
        strand.previous = strand.x;
        strand.rigid = rest;
        strand.reaction.assign(n, 0.0f);
        strand.frames.assign(n - 1, HairQuatIdentity());
        ResetFrames(strand);
        return strand;
    }

    RodSettings Bare()
    {
        RodSettings s;
        s.head = false;
        s.shapeCompliance = 0.0f;
        s.restForces = false;
        s.admitContacts = false;
        s.foldBend = false;
        return s;
    }

    float Fastest(const Strand& strand, float h)
    {
        float fastest = 0.0f;
        for (std::size_t j = 2; j < strand.x.size(); ++j) fastest = std::max(fastest, Length(strand.x[j] - strand.previous[j]) / h);
        return fastest;
    }

    bool Finite(const Strand& strand)
    {
        for (const Float3& p : strand.x) {
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
        }
        return true;
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Contact admission.

    // A horizontal strand (11 points, 1 cm segments) whose rest shape curves down (its tip 4 cm under its root's line),
    // started straight and at rest, no gravity: the solve pulls it down toward its rest shape, onto colliders put just
    // under it. Runs `seconds` and reports the solve's penetration (the largest, over the substeps), contact events, and
    // the fastest point at the end.
    struct AdmitRun {
        float penetration = 0.0f;   // deepest a point ended a substep's last solve inside a collider
        float endPenetration = 0.0f; // deepest a point ended a substep inside one (after the projections)
        int admissions = 0, releases = 0, resolves = 0, substeps = 0;
        float fastest = 0.0f;
        float lowest = 0.0f; // the lowest point's height at the end
        bool finite = true;
    };

    std::vector<Float3> CurvedRest(int points, float segment, float drop)
    {
        std::vector<Float3> rest;
        for (int j = 0; j < points; ++j) {
            const float u = static_cast<float>(j) / static_cast<float>(points - 1);
            rest.push_back(Float3{ segment * static_cast<float>(j), 0.3f - drop * u * u, 0.0f });
        }
        // Back to segments of `segment` along the curve.
        for (int pass = 0; pass < 20; ++pass) {
            for (int j = 1; j < points; ++j) rest[j] = rest[j - 1] + Normalize(rest[j] - rest[j - 1]) * segment;
        }
        return rest;
    }

    AdmitRun BendOnto(RodSettings s, float seconds, int movingCollider = -1, Float3 velocity = Float3{})
    {
        const int points = 11;
        const float segment = 0.01f;
        std::vector<Float3> straight;
        for (int j = 0; j < points; ++j) straight.push_back(Float3{ segment * static_cast<float>(j), 0.3f, 0.0f });
        Strand strand = MakeStrand(CurvedRest(points, segment, 0.04f), &straight);
        s.gravity = Float3{};
        AdmitRun run;
        const int steps = static_cast<int>(seconds / s.substepSeconds + 0.5f);
        const std::vector<Capsule> start = s.extra;
        for (int k = 0; k < steps; ++k) {
            if (movingCollider >= 0) {
                // The collider moves (in the root's space, which stays): the solve's surface is where it is this substep.
                const Float3 shift = velocity * (s.substepSeconds * static_cast<float>(k + 1));
                s.extra[movingCollider].a = start[movingCollider].a + shift;
                s.extra[movingCollider].b = start[movingCollider].b + shift;
            }
            const SubstepStats stats = Substep(strand, s, Float3{});
            run.penetration = std::max(run.penetration, stats.solvePenetration);
            run.admissions += stats.admissions;
            run.releases += stats.releases;
            run.resolves += stats.resolves;
            for (std::size_t j = 2; j < strand.x.size(); ++j) run.endPenetration = std::max(run.endPenetration, -NearestGap(strand, strand.x[j], s));
        }
        run.substeps = steps;
        run.fastest = Fastest(strand, s.substepSeconds);
        run.lowest = 1e6f;
        for (const Float3& p : strand.x) run.lowest = std::min(run.lowest, p.y);
        run.finite = Finite(strand);
        return run;
    }

    void PrintAdmit(const char* name, const AdmitRun& off, const AdmitRun& on)
    {
        std::printf("  %-52s solve penetration %7.1f / %5.1f um, after the projections %.1f / %.1f um; admissions %d, solves a substep %.3f / %.3f; "
                    "fastest at the end %.2f / %.2f mm/s%s\n", name, 1e6 * off.penetration, 1e6 * on.penetration, 1e6 * off.endPenetration,
            1e6 * on.endPenetration, on.admissions, 1.0 + static_cast<double>(off.resolves) / off.substeps,
            1.0 + static_cast<double>(on.resolves) / on.substeps, 1e3 * off.fastest, 1e3 * on.fastest, off.finite && on.finite ? "" : " (NOT FINITE)");
    }

    void TestAdmission()
    {
        std::printf("rod S4c: contact admission (without / with), a strand whose bend pulls it down from straight onto colliders under it, no gravity:\n");
        // a) A sphere (radius 2 cm) under point 7, its surface 0.2 mm below the straight strand: the first solves take point 7
        //    several millimetres into it.
        RodSettings s = Bare();
        const float radius = 0.02f;
        const Float3 above{ 0.07f, 0.3f, 0.0f };
        const Float3 center = above - Float3{ 0.0f, radius + s.margin + 2.0e-4f, 0.0f };
        s.extra.push_back({ center, center, radius });
        RodSettings admit = s;
        admit.admitContacts = true;
        const AdmitRun off = BendOnto(s, 1.0f), on = BendOnto(admit, 1.0f);
        PrintAdmit("a sphere under the strand, 1 s:", off, on);
        CHECK(off.finite && on.finite);
        CHECK(off.penetration > 1.0e-4f); // the solve did take a point in
        CHECK(on.admissions > 0);
        CHECK(on.penetration < 0.05f * off.penetration);
        CHECK(on.endPenetration < 1.0e-6f && off.endPenetration < 1.0e-6f); // the projections leave nothing inside either way
        CHECK(on.fastest <= off.fastest + 1.0e-3f);

        // b) The sphere moving under the strand along it at 5 cm/s (the solve's surface moves).
        {
            const AdmitRun movingOff = BendOnto(s, 1.0f, 0, Float3{ 0.05f, 0.0f, 0.0f });
            const AdmitRun movingOn = BendOnto(admit, 1.0f, 0, Float3{ 0.05f, 0.0f, 0.0f });
            PrintAdmit("the sphere moving along the strand at 5 cm/s, 1 s:", movingOff, movingOn);
            CHECK(movingOff.finite && movingOn.finite);
            CHECK(movingOn.admissions > 0);
            CHECK(movingOn.penetration < 0.1f * std::max(movingOff.penetration, 1.0e-5f));
            CHECK(movingOn.endPenetration < 1.0e-6f);
        }

        // c) A crease: two capsules of radius 1.5 cm across the strand under points 6 and 8 (axes along z, 2.6 cm apart), their
        //    tops 0.2 mm under it: a point between them is taken into both.
        {
            RodSettings crease = Bare();
            const float r = 0.015f;
            for (const float x : { 0.06f, 0.087f }) {
                const Float3 axis{ x, 0.3f - r - crease.margin - 2.0e-4f - 0.004f * (x - 0.06f) / 0.027f, 0.0f };
                crease.extra.push_back({ axis - Float3{ 0.0f, 0.0f, 0.05f }, axis + Float3{ 0.0f, 0.0f, 0.05f }, r });
            }
            RodSettings creaseAdmit = crease;
            creaseAdmit.admitContacts = true;
            const AdmitRun creaseOff = BendOnto(crease, 1.0f), creaseOn = BendOnto(creaseAdmit, 1.0f);
            PrintAdmit("a crease of two capsules under the strand, 1 s:", creaseOff, creaseOn);
            CHECK(creaseOff.finite && creaseOn.finite);
            CHECK(creaseOn.admissions > 0);
            CHECK(creaseOn.penetration < 0.1f * std::max(creaseOff.penetration, 1.0e-5f));
            CHECK(creaseOn.endPenetration < 1.0e-6f);
        }

        // d) The retry budget: a capsule along the whole strand under it (every point crosses it in the same solves), with
        //    one solve a substep (admission has no next solve to go in: the same as without) and two (the second is the last).
        {
            RodSettings flat = Bare();
            const float r = 0.03f;
            const Float3 axis{ 0.05f, 0.3f - r - flat.margin - 2.0e-4f, 0.0f };
            flat.extra.push_back({ axis - Float3{ 0.1f, 0.0f, 0.0f }, axis + Float3{ 0.1f, 0.0f, 0.0f }, r });
            for (const int budget : { 1, 2, 3 }) {
                RodSettings a = flat, b = flat;
                a.contactSolves = b.contactSolves = budget;
                b.admitContacts = true;
                const AdmitRun runOff = BendOnto(a, 1.0f), runOn = BendOnto(b, 1.0f);
                char name[64];
                std::snprintf(name, sizeof(name), "a capsule along the strand, %d solve%s a substep, 1 s:", budget, budget > 1 ? "s" : "");
                PrintAdmit(name, runOff, runOn);
                CHECK(runOff.finite && runOn.finite);
                CHECK(runOn.endPenetration < 1.0e-6f);
                if (budget == 1) {
                    CHECK(runOn.admissions == 0);
                    CHECK(std::abs(runOn.penetration - runOff.penetration) < 1.0e-9f && std::abs(runOn.lowest - runOff.lowest) < 1.0e-9f);
                } else {
                    CHECK(runOn.admissions > 0);
                    CHECK(runOn.penetration <= runOff.penetration + 1.0e-6f);
                }
            }
        }
    }

    // -----------------------------------------------------------------------------------------------------------------
    // Fold-aware bend.

    // A guide of 9 points and 3 cm segments (a coarse cluster's, like the traced guides), its rest shape straight down from
    // a root on the head, folded back at its first free joint by `degrees` (the segments after it continuing from the
    // folded one), no gravity, no colliders: how far its first free segment points along its goal after `seconds`.
    float FoldedGoalCosine(RodSettings s, float degrees, float seconds, float* fastest = nullptr)
    {
        std::vector<Float3> rest;
        for (int j = 0; j < 9; ++j) rest.push_back(Float3{ 0.0f, -0.03f * static_cast<float>(j), 0.0f });
        std::vector<Float3> x = rest;
        const float a = degrees * kPi / 180.0f;
        const Float3 folded{ std::sin(a) * 0.03f, -std::cos(a) * 0.03f, 0.004f };
        for (int j = 2; j < 9; ++j) x[j] = x[j - 1] + folded * (1.0f / Length(folded) * 0.03f);
        Strand strand = MakeStrand(rest, &x);
        s.gravity = Float3{};
        const int steps = static_cast<int>(seconds / s.substepSeconds + 0.5f);
        for (int k = 0; k < steps; ++k) Substep(strand, s, Float3{});
        if (fastest) *fastest = Fastest(strand, s.substepSeconds);
        const HairRodRows rows = Rows(strand, 2, s);
        return Dot(Normalize(strand.x[2] - strand.x[1]), Normalize(rows.goal));
    }

    void TestFoldEscape()
    {
        std::printf("rod S4c: a guide folded back at its first free joint, no gravity (9 points, 3 cm segments), the first segment's cosine to its goal "
                    "after 2 s (old bend energy / fold-aware):\n ");
        for (const float degrees : { 120.0f, 150.0f, 165.0f, 170.0f, 175.0f }) {
            RodSettings old = Bare(), fold = Bare();
            fold.foldBend = true;
            float fastOld = 0.0f, fastFold = 0.0f;
            const float before = FoldedGoalCosine(old, degrees, 2.0f, &fastOld);
            const float after = FoldedGoalCosine(fold, degrees, 2.0f, &fastFold);
            std::printf(" %.0f deg: %+.3f / %+.3f (fastest %.1f / %.1f mm/s);", degrees, before, after, 1e3 * fastOld, 1e3 * fastFold);
            if (degrees >= 150.0f) CHECK(before < -0.5f); // the old energy keeps (or takes) it reversed
            CHECK(after > 0.9f);                          // the arc energy brings it forward
        }
        std::printf("\n");
    }

    // The radial straight stress groom's guides (hair_stress.cs's straight, 25 cm, on the 9 cm head, in metres), at vertex
    // level `level`, the first `count` guides.
    std::vector<Strand> RadialGuides(std::uint32_t level, std::uint32_t count)
    {
        ProceduralGroomSettings g;
        g.strandCount = 2000u;
        g.pointsPerStrand = 33u;
        g.seed = 11u;
        g.strandLength = 0.25f;
        g.droop = 6.0f;
        g.capRadius = 0.09f;
        GroomBuildSettings build;
        build.maxVertexLevel = level;
        build.minVertexLevel = level;
        build.maxGuideCount = count;
        BuiltGroom groom;
        std::string error;
        CHECK(BuildGroom(GenerateGroomOnSphereCap(g), nullptr, build, groom, &error));
        std::vector<Strand> strands;
        std::size_t row = 0u;
        for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
            const std::uint32_t strandIndex = groom.guideStrandIndices[rank];
            const HairStrandRecord& record = groom.strands[strandIndex];
            const HairClusterHeader& cluster = groom.clusters[record.clusterIndex];
            const std::uint32_t n = HairStrandPointCount(cluster.vertexLevel);
            Strand strand;
            for (std::uint32_t i = 0; i < n; ++i) strand.rest.push_back(DecodeHairPointPosition(cluster, groom.points[record.pointOffset + i]));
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

    struct WindRun {
        float strain = 0.0f;      // the largest |length / rest - 1| of a segment at a substep's end
        float folded = 1.0f;      // the smallest cosine between adjacent segments
        float goal = 1.0f;        // the smallest cosine of a segment to its goal
        float endGoal = 1.0f;     // the same at the end
        float endFastest = 0.0f;  // the fastest point at the end, m/s
        int reversedAtEnd = 0;    // guides with a segment pointing away from its goal (cosine < 0) at the end
        bool finite = true;
    };

    // hair_stress.cs's wind_gust on the CPU: 12 m/s across the head gusting by +-60% at 1 Hz for 4 s, then 3 s of still air.
    WindRun Gust(std::vector<Strand> strands, RodSettings s)
    {
        WindRun run;
        const float h = s.substepSeconds;
        const int wind = static_cast<int>(4.0f / h), still = static_cast<int>(3.0f / h);
        for (Strand& strand : strands) {
            float endGoal = 1.0f;
            for (int k = 0; k < wind + still; ++k) {
                const float t = h * static_cast<float>(k);
                const float speed = k < wind ? 12.0f * (1.0f + 0.6f * std::sin(2.0f * kPi * t)) : 0.0f;
                Substep(strand, s, Float3{ speed, 0.0f, 0.0f });
                if (!Finite(strand)) {
                    run.finite = false;
                    break;
                }
                for (std::size_t j = 2; j < strand.x.size(); ++j) {
                    const float rest = Length(strand.rest[j] - strand.rest[j - 1]);
                    run.strain = std::max(run.strain, std::abs(Length(strand.x[j] - strand.x[j - 1]) / rest - 1.0f));
                    run.folded = std::min(run.folded, Dot(Normalize(strand.x[j] - strand.x[j - 1]), Normalize(strand.x[j - 1] - strand.x[j - 2])));
                    const float goal = Dot(Normalize(strand.x[j] - strand.x[j - 1]), Normalize(Rows(strand, static_cast<int>(j), s).goal));
                    run.goal = std::min(run.goal, goal);
                    if (k == wind + still - 1) endGoal = std::min(endGoal, goal);
                }
            }
            run.endGoal = std::min(run.endGoal, endGoal);
            run.reversedAtEnd += endGoal < 0.0f ? 1 : 0;
            run.endFastest = std::max(run.endFastest, Fastest(strand, h));
        }
        return run;
    }

    void TestStrongWind()
    {
        std::printf("rod S4c: the radial straight groom's guides in hair_stress.cs's wind_gust (12 m/s +-60%% at 1 Hz, 4 s, then 3 s still), 4 substeps, "
                    "with the head and neck: old bend energy / fold-aware\n");
        for (const std::uint32_t level : { 3u, 5u }) {
            const std::vector<Strand> strands = RadialGuides(level, 24u);
            for (const float pull : { 0.005f, 0.0f }) {
                RodSettings s;
                s.shapeCompliance = pull;
                s.admitContacts = false;
                s.foldBend = false;
                RodSettings fold = s;
                fold.foldBend = true;
                const WindRun a = Gust(strands, s), b = Gust(strands, fold);
                std::printf("  %2zu guides of %2u points, pull %.4f: largest strain %.2f%% / %.2f%%, most folded joint %.0f / %.0f deg, most reversed segment %.0f / %.0f deg "
                            "from its goal; at the end %d / %d guides with a segment reversed, fastest %.1f / %.1f mm/s%s\n",
                    strands.size(), level == 3u ? 9u : 33u, pull, 100.0f * a.strain, 100.0f * b.strain, std::acos(std::clamp(a.folded, -1.0f, 1.0f)) * 180.0f / kPi,
                    std::acos(std::clamp(b.folded, -1.0f, 1.0f)) * 180.0f / kPi, std::acos(std::clamp(a.goal, -1.0f, 1.0f)) * 180.0f / kPi,
                    std::acos(std::clamp(b.goal, -1.0f, 1.0f)) * 180.0f / kPi, a.reversedAtEnd, b.reversedAtEnd, 1e3 * a.endFastest, 1e3 * b.endFastest,
                    a.finite && b.finite ? "" : " (NOT FINITE)");
                CHECK(b.finite);
                CHECK(b.strain < 0.05f);                  // nothing tears
                CHECK(b.reversedAtEnd <= a.reversedAtEnd); // and it comes back from folds at least as well
            }
        }
    }

} // namespace

int RunHairRodLingerTests()
{
    TestAdmission();
    TestFoldEscape();
    TestStrongWind();
    return g_failures;
}
