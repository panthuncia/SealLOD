// Step S10c (docs/hair.md, "S10c results"): experiments on the rod's frames step at low twist coupling. Run from
// HairCoreTests.cpp's main() (HAIR_ROD_S10C_ONLY=1 runs these alone).

#include "Hair/GroomBuilder.h"
#include "Hair/HairRod.h"
#include "Hair/HairRodShared.h"
#include "Hair/ProceduralGroom.h"
#include "HairRodCpu.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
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

    std::vector<Strand> Guides(ProceduralHairStyle style, std::uint32_t points, float amplitude, float count, std::uint32_t seed, std::uint32_t level)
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
            const std::vector<Float3> guideRest = GuideRestPoints(groom, rank);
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

    // Shakes the guides as hair_stress.cs's shake_hard; every 8th substep, after the substep's moves with no frames step,
    // iterates the frames step 8 times and records the frames energy (FramesEnergy) and the largest turn of each.
    struct Convergence {
        int probes = 0;
        int dumped = 0;
        int rises = 0;          // steps that raised the energy
        int converged4 = 0;     // probes within the tolerance after 4 steps
        int converged8 = 0;
        std::vector<float> turn8;
        std::vector<float> slope4; // the frames energy's largest slope over a turn after 4 steps, over its value before
        std::vector<float> slope8;
    };

    // The frames energy's largest slope over one frame's turn (central differences).
    float Slope(const Strand& strand, const RodSettings& s)
    {
        const int n = static_cast<int>(strand.x.size());
        float largest = 0.0f;
        for (int k = 1; k + 1 < n; ++k) {
            const Float3 d = HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal);
            std::vector<HairQuat> plus = strand.frames, minus = strand.frames;
            plus[k] = HairQuatMul(HairQuatAxisAngle(d, 1.0e-3f), plus[k]);
            minus[k] = HairQuatMul(HairQuatAxisAngle(d, -1.0e-3f), minus[k]);
            largest = std::max(largest, static_cast<float>(std::abs(FramesEnergy(strand, s, plus) - FramesEnergy(strand, s, minus)) / 2.0e-3));
        }
        return largest;
    }

    Convergence Shake(std::vector<Strand> strands, RodSettings s)
    {
        RodSettings none = s;
        none.twistIterations = 0;
        const float h = s.substepSeconds;
        Convergence c;
        for (Strand& strand : strands) {
            for (int k = 0; k < static_cast<int>(1.5f / h); ++k) {
                const float t = static_cast<float>(k + 1) * h;
                Turn(strand, HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, 0.698f * std::sin(6.2832f * 3.0f * std::min(t, 0.75f))));
                if (k % 8 == 7) {
                    Strand probe = strand;
                    Substep(probe, none, Float3{});
                    CarryFrames(probe);
                    double e = FramesEnergy(probe, s, probe.frames);
                    const float slope0 = std::max(Slope(probe, s), 1.0e-9f);
                    float turn = 1.0f;
                    int first = 99;
                    for (int iteration = 0; iteration < 8; ++iteration) {
                        turn = UpdateFrames(probe, s);
                        const double after = FramesEnergy(probe, s, probe.frames);
                        if (after > e * (1.0 + 1.0e-6) + 1.0e-12) ++c.rises;
                        e = after;
                        if (first == 99 && turn <= s.twistTolerance) first = iteration + 1;
                        if (iteration == 3) c.slope4.push_back(Slope(probe, s) / slope0);
                    }
                    c.slope8.push_back(Slope(probe, s) / slope0);
                    if (turn > 1.0e-2f && std::getenv("HAIR_S10C_DUMP") != nullptr && c.dumped < 3) {
                        ++c.dumped;
                        Strand d = strand;
                        Substep(d, none, Float3{});
                        CarryFrames(d);
                        const int n = static_cast<int>(d.x.size());
                        std::printf("   dump t=%.3f n=%d:", t, n);
                        float tt = 1.0f;
                        for (int iteration = 0; iteration < 8; ++iteration) {
                            tt = UpdateFrames(d, s);
                            std::printf(" [%.3e %.3e]", tt, FramesEnergy(d, s, d.frames));
                        }
                        std::printf("\n   joint twist / bend angle / fold w:");
                        for (int k = 1; k + 1 < n; ++k) {
                            const Float3 dir = HairSfNormalize(d.x[k + 1] - d.x[k], d.normal);
                            const float tw = HairRodTwistAngle(d.frames[k - 1], RestDirection(d, k - 1), d.frames[k], RestDirection(d, k), dir) - RestTwist(d, k, s);
                            const Float3 a = HairSfNormalize(d.x[k] - d.x[k - 1], d.normal);
                            const float w = HairRodFoldWeight(d.x[k] - d.x[k - 1], d.x[k + 1] - d.x[k], HAIR_ROD_FOLD_GUARD_SMALL);
                            std::printf(" %d:%.2f/%.2f/%.2f", k, tw, std::acos(std::clamp(Dot(a, dir), -1.0f, 1.0f)), w);
                        }
                        std::printf("\n");
                    }
                    ++c.probes;
                    c.converged4 += first <= 4 ? 1 : 0;
                    c.converged8 += first <= 8 ? 1 : 0;
                    c.turn8.push_back(turn);
                }
                Substep(strand, s, Float3{});
            }
        }
        return c;
    }

    void Report(const char* name, Convergence c)
    {
        std::sort(c.turn8.begin(), c.turn8.end());
        std::sort(c.slope4.begin(), c.slope4.end());
        std::sort(c.slope8.begin(), c.slope8.end());
        int good4 = 0, good8 = 0;
        for (float v : c.slope4) good4 += v < 1.0e-2f ? 1 : 0;
        for (float v : c.slope8) good8 += v < 1.0e-2f ? 1 : 0;
        std::printf("  %s: slope share after 4 steps median %.1e p99 %.1e max %.2f (under 1%%: %.1f%%), after 8 median %.1e p99 %.1e max %.2f (under 1%%: %.1f%%)\n", name,
            c.slope4[c.slope4.size() / 2], c.slope4[c.slope4.size() * 99 / 100], c.slope4.back(), 100.0 * good4 / c.slope4.size(), c.slope8[c.slope8.size() / 2],
            c.slope8[c.slope8.size() * 99 / 100], c.slope8.back(), 100.0 * good8 / c.slope8.size());
        std::printf("  %s: %d probes, energy rose in %d of %d steps, within 1e-4 rad after 4 steps %.1f%%, after 8 %.1f%%; turn after 8 median %.1e p99 %.1e max %.1e\n",
            name, c.probes, c.rises, c.probes * 8, 100.0 * c.converged4 / c.probes, 100.0 * c.converged8 / c.probes, c.turn8[c.turn8.size() / 2],
            c.turn8[std::min(c.turn8.size() - 1, c.turn8.size() * 99 / 100)], c.turn8.back());
    }

    void TestFramesConvergence()
    {
        const auto straight = Guides(ProceduralHairStyle::Straight, 33u, 0.0f, 0.0f, 11u, 5u);
        const auto wavy = Guides(ProceduralHairStyle::Wavy, 33u, 0.006f, 5.0f, 12u, 5u);
        const auto curly = Guides(ProceduralHairStyle::Curly, 65u, 0.005f, 8.0f, 13u, 6u);
        struct Variant { float ratio; bool search; };
        const Variant variants[] = { { RodSettings{}.twistRatio, true }, { 0.0754f, true }, { 0.0754f, false } };
        for (const Variant& v : variants) {
            RodSettings s;
            s.twistRatio = v.ratio;
            s.framesSearch = v.search;
            std::printf("rod S10c: frames step, GJ/EI %.4f, line search %s, shake_hard 1.5 s:\n", v.ratio, v.search ? "on" : "off");
            g_framesSearchCount[0] = g_framesSearchCount[1] = g_framesSearchCount[2] = 0;
            const Convergence results[] = { Shake(straight, s), Shake(wavy, s), Shake(curly, s) };
            const char* names[] = { "straight", "wavy", "curly" };
            for (int style = 0; style < 3; ++style) {
                Report(names[style], results[style]);
                if (v.search) {
                    // Within the tolerance after the shader's 4 steps in 95% of probes, and no probe left turning by
                    // half a radian after 8 (before S10c, at GJ/EI 0.075: 87.9% and 3.6 rad oscillations on straight guides).
                    CHECK(results[style].converged4 * 100 >= results[style].probes * 95);
                    CHECK(results[style].turn8.back() < 0.5f);
                }
            }
            std::printf("  line search: %lld steps searched, %lld halvings, %lld ran out\n", g_framesSearchCount[0], g_framesSearchCount[1], g_framesSearchCount[2]);
        }
    }

} // namespace

int RunHairRodFramesTests()
{
    g_failures = 0;
    TestFramesConvergence();
    return g_failures;
}
