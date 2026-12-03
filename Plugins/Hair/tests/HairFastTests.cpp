// Step S17d (docs/hair.md, "The fast solver"): tests of the fast solver's CPU reference (HairFastCpu.h, hairSimulate.hlsl's
// HAIR_SOLVER_FAST substep). Run from HairCoreTests.cpp's main() (HAIR_FAST_ONLY=1 runs these alone; HAIR_FAST_STUDY=1 prints
// the calibration and stretch studies instead).

#include "Hair/GroomBuilder.h"
#include "Hair/HairFastCpu.h"
#include "Hair/HairFileReader.h"
#include "Hair/HairRod.h"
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
using namespace br::hair::fastcpu;

namespace {

    int g_failures = 0;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::cerr << __FILE__ << "(" << __LINE__ << "): check failed: " #condition "\n"; \
            ++g_failures; \
        } \
    } while (false)

    constexpr double kPi = 3.14159265358979323846;

    // The physics suite's fibre (HairRodPhysicsTests.cpp): E 3.5 GPa, radius 40 um, density 1300 kg/m^3.
    constexpr double kE = 3.5e9, kRadius = 40e-6, kDensity = 1300.0;
    double RhoAOverEI() { return 4.0 * kDensity / (kE * kRadius * kRadius); }

    Strand StraightStrand(int segments, double length)
    {
        Strand strand;
        for (int j = 0; j <= segments; ++j) strand.rest.push_back(Float3{ static_cast<float>(length * j / segments), 0.0f, 0.0f });
        const std::size_t n = strand.rest.size();
        strand.rod.bend.assign(n, Float3{});
        strand.rod.tensions.assign(n, 0.0f);
        strand.rod.twists.assign(n, 0.0f);
        strand.normal = Float3{ 1.0f, 0.0f, 0.0f };
        strand.x = strand.previous = strand.rigid = strand.rest;
        strand.reaction.assign(n, 0.0f);
        strand.frames.assign(n - 1, HairQuatIdentity());
        rodcpu::ResetFrames(strand);
        return strand;
    }

    RodSettings Bare()
    {
        RodSettings s;
        s.head = false;
        s.shapeCompliance = 0.0f;
        s.restForces = false;
        return s;
    }

    bool Finite(const Strand& strand)
    {
        for (const Float3& p : strand.x)
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
        return true;
    }

    // A horizontal 10 cm cantilever under a uniform load per unit mass, settled with drag 20 for `seconds`: the tip's deflection over
    // the theory (q rho A L^4 / 8 EI), and how far it still moved over the last second (over theory). `rhoAOverEI` 0: the physics
    // suite's fibre under the load that deflects it 1 mm in theory; else that material (rod_bend_compliance = rhoAOverEI * 1e-8)
    // under gravity.
    struct Deflection {
        double ratio = 0.0, creep = 0.0;
    };
    float g_cantileverStiffness = 1.0f; // step S17g: every row's stiffness (a bundle rod's)
    Deflection FastDeflection(int segments, const FastSettings& f, bool rod = false, int substeps = 4, double rhoAOverEI = 0.0, double seconds = 10.0)
    {
        const double length = 0.10;
        const double k = rhoAOverEI > 0.0 ? rhoAOverEI : RhoAOverEI();
        const double load = rhoAOverEI > 0.0 ? 9.81 : 8.0 * 1.0e-3 / (k * std::pow(length, 4));
        const double target = load * k * std::pow(length, 4) / 8.0;
        RodSettings s = Bare();
        s.substepSeconds = 1.0f / (60.0f * substeps);
        s.bendCompliance = static_cast<float>(k * 1.0e-8);
        s.damping = 20.0f;
        s.gravity = Float3{ 0.0f, static_cast<float>(-load), 0.0f };
        Strand strand = StraightStrand(segments, length);
        if (g_cantileverStiffness != 1.0f) strand.stiffness.assign(strand.rest.size(), g_cantileverStiffness);
        const int steps = static_cast<int>(seconds / s.substepSeconds + 0.5);
        const int second = static_cast<int>(1.0 / s.substepSeconds + 0.5);
        double before = 0.0;
        for (int k2 = 0; k2 < steps; ++k2) {
            if (rod) rodcpu::Substep(strand, s, Float3{});
            else Substep(strand, s, f);
            if (k2 == steps - second) before = strand.x.back().y;
        }
        CHECK(Finite(strand));
        return { -strand.x.back().y / target, std::abs(strand.x.back().y - before) / target };
    }

    void CalibrationStudy()
    {
        for (int material = 0; material < 2; ++material) {
            const double k = material == 0 ? 0.0 : RodCompliancesOf(GroomPhysicalMaterial{}).bendCompliance * 1.0e8;
            std::printf("fast S17d study: 10 cm cantilever, %s; tip deflection over theory after 10 s (creep over the last s) at 4 / 8 / 16 / 32 / 64 segments\n",
                material == 0 ? "the physics fibre, theory 1 mm" : "the default material under gravity (theory 12 mm)");
            auto row = [k](const char* name, const FastSettings& f, bool rod = false, int substeps = 4) {
                std::printf("  %-28s", name);
                for (int segments : { 4, 8, 16, 32, 64 }) {
                    const Deflection d = FastDeflection(segments, f, rod, substeps, k);
                    std::printf("  %7.3f (%6.3f)", d.ratio, d.creep);
                }
                std::printf("\n");
            };
            row("rod", FastSettings{}, true);
            FastSettings f;
            f.direct = false;
            f.symmetric = false;
            f.sweepFactor = 1.0f;
            row("forward factor 1 (S17c)", f);
            f.symmetric = true;
            for (float factor : { 2.0f, 1.0f }) {
                f.sweepFactor = factor;
                char name[64];
                std::snprintf(name, sizeof(name), "symmetric factor %.1f", factor);
                row(name, f);
            }
            f.sweepFactor = 1.0f;
            f.accumulate = true;
            row("symmetric+lambda factor 1", f);
            f.sweeps = 2;
            row("symmetric+lambda x2", f);
            f.accumulate = false;
            f.sweepFactor = 2.0f;
            f.sweeps = 1;
            row("symmetric f2, 8 substeps", f, false, 8);
            row("direct (S17d2)", FastSettings{});
        }
    }

    // Step S17d2: the cantilever above settled under its load, then the load and drag taken away: the tip's free oscillation, its
    // frequency (Hz, from the upward zero crossings over 4 s) and the amplitude kept after 2 s (share of the first peak).
    struct Oscillation {
        double hertz = 0.0, kept = 0.0;
    };
    Oscillation FastOscillation(int segments, const FastSettings& f, bool rod = false)
    {
        const double length = 0.10, k = RhoAOverEI();
        const double load = 8.0 * 1.0e-3 / (k * std::pow(length, 4));
        RodSettings s = Bare();
        s.bendCompliance = static_cast<float>(k * 1.0e-8);
        s.damping = 20.0f;
        s.gravity = Float3{ 0.0f, static_cast<float>(-load), 0.0f };
        Strand strand = StraightStrand(segments, length);
        const int second = static_cast<int>(1.0 / s.substepSeconds + 0.5);
        for (int k2 = 0; k2 < 6 * second; ++k2) {
            if (rod) rodcpu::Substep(strand, s, Float3{});
            else Substep(strand, s, f);
        }
        s.damping = 0.0f;
        s.gravity = Float3{};
        double previous = strand.x.back().y, first = -1.0, last = -1.0, firstPeak = 0.0, latePeak = 0.0;
        int crossings = 0;
        for (int k2 = 0; k2 < 4 * second; ++k2) {
            if (rod) rodcpu::Substep(strand, s, Float3{});
            else Substep(strand, s, f);
            const double y = strand.x.back().y, t = (k2 + 1) * s.substepSeconds;
            if (previous < 0.0 && y >= 0.0) {
                const double at = t - s.substepSeconds * y / (y - previous);
                if (first < 0.0) first = at;
                else ++crossings;
                last = at;
            }
            if (t < 0.6) firstPeak = std::max(firstPeak, std::abs(y));
            if (t > 2.0 && t < 2.6) latePeak = std::max(latePeak, std::abs(y));
            previous = y;
        }
        return { crossings > 0 ? crossings / (last - first) : 0.0, firstPeak > 0.0 ? latePeak / firstPeak : 0.0 };
    }

    // Step S17d2: the candidates for a bend stiffness independent of resolution: static deflection over the rod's (and creep), the
    // free oscillation against the rod's, and the CPU time of the bend step per point and substep.
    void ResolutionStudy()
    {
        struct Candidate {
            std::string name;
            FastSettings f;
        };
        std::vector<Candidate> candidates;
        FastSettings f;
        f.direct = false; // S17d's sweep (factor HAIR_FAST_SWEEP_FACTOR)
        const bool quick = std::getenv("HAIR_FAST_STUDY_QUICK") != nullptr;
        for (int sweeps : { 1, 2, 4, 8, 16 }) {
            if (quick && sweeps > 1) continue;
            f.sweeps = sweeps;
            candidates.push_back({ "sweeps x" + std::to_string(sweeps), f });
        }
        for (float rho : { 0.9f, 0.99f, 0.999f }) {
            for (int sweeps : { 4, 16 }) {
                if (quick) continue;
                f.sweeps = sweeps;
                f.chebyshevRho = rho;
                char name[64];
                std::snprintf(name, sizeof(name), "chebyshev %.3f x%d", rho, sweeps);
                candidates.push_back({ name, f });
            }
        }
        f.chebyshevRho = 0.0f;
        f.sweeps = 1;
        for (int levels : { 2, 3, 5 }) {
            if (quick) continue;
            f.longRange = levels;
            candidates.push_back({ "long range " + std::to_string(levels) + " levels", f });
        }
        f.longRange = 0;
        f.direct = true;
        for (float factor : { 1.0f, 2.0f }) {
            f.bendFactor = factor;
            char name[64];
            std::snprintf(name, sizeof(name), "direct factor %.0f", factor);
            candidates.push_back({ name, f });
        }
        f.bendFactor = 1.0f;
        f.newton = 2;
        candidates.push_back({ "direct factor 1, 2 solves", f });
        f.newton = 1;
        const int resolutions[] = { 4, 8, 16, 32, 64 };
        for (int material = 0; material < 2; ++material) {
            const double k = material == 0 ? 0.0 : RodCompliancesOf(GroomPhysicalMaterial{}).bendCompliance * 1.0e8;
            std::printf("fast S17d2 study: 10 cm cantilever, %s: static deflection over the rod's (creep over the last s, over theory) at 4 / 8 / 16 / 32 / 64 segments\n",
                material == 0 ? "the physics fibre" : "the default material under gravity");
            double rod[5];
            std::printf("  %-28s", "rod (over theory)");
            for (int r = 0; r < 5; ++r) {
                const Deflection d = FastDeflection(resolutions[r], FastSettings{}, true, 4, k);
                rod[r] = d.ratio;
                std::printf("  %7.3f (%6.3f)", d.ratio, d.creep);
            }
            std::printf("\n");
            for (const Candidate& c : candidates) {
                std::printf("  %-28s", c.name.c_str());
                for (int r = 0; r < 5; ++r) {
                    const Deflection d = FastDeflection(resolutions[r], c.f, false, 4, k);
                    std::printf("  %7.3f (%6.3f)", d.ratio / rod[r], d.creep);
                }
                std::printf("\n");
            }
        }
        std::printf("fast S17d2 study: free oscillation of the physics fibre cantilever (theory f1 %.3f Hz): Hz (amplitude kept after 2 s) at 4 / 8 / 16 / 32 / 64 segments\n",
            1.875 * 1.875 / (2.0 * kPi) / (0.01 * std::sqrt(RhoAOverEI())));
        auto oscillationRow = [&](const char* name, const FastSettings& fs, bool rodRow) {
            std::printf("  %-28s", name);
            for (int r : resolutions) {
                const Oscillation o = FastOscillation(r, fs, rodRow);
                std::printf("  %6.3f (%5.3f)", o.hertz, o.kept);
            }
            std::printf("\n");
        };
        oscillationRow("rod", FastSettings{}, true);
        for (const Candidate& c : candidates) {
            if (c.name == "sweeps x1" || c.name == "sweeps x16" || c.name == "chebyshev 0.990 x16" || c.name == "long range 5 levels" || c.name.rfind("direct", 0) == 0)
                oscillationRow(c.name.c_str(), c.f, false);
        }
        // CPU time of a substep's bend step per point (a 65-point strand, 20k substeps), against the whole substep's.
        std::printf("fast S17d2 study: CPU ns per point per substep (65 points): bend step / whole substep\n");
        for (const Candidate& c : candidates) {
            if (c.name != "sweeps x1" && c.name != "sweeps x2" && c.name != "sweeps x8" && c.name != "chebyshev 0.990 x16" && c.name != "long range 5 levels" &&
                c.name.rfind("direct", 0) != 0)
                continue;
            RodSettings s = Bare();
            s.bendCompliance = 1.0e-6f;
            s.gravity = Float3{ 0.0f, -9.81f, 0.0f };
            Strand strand = StraightStrand(64, 0.25);
            const int count = 20000;
            FastSettings none = c.f;
            none.direct = false;
            none.sweeps = 0;
            auto time = [&](const FastSettings& fs) {
                Strand copy = strand;
                const auto start = std::chrono::steady_clock::now();
                for (int k2 = 0; k2 < count; ++k2) Substep(copy, s, fs);
                return std::chrono::duration<double, std::nano>(std::chrono::steady_clock::now() - start).count() / (count * 65.0);
            };
            const double whole = time(c.f), without = time(none);
            std::printf("  %-28s %7.1f / %7.1f\n", c.name.c_str(), whole - without, whole);
        }
    }

    // Guides of hair_stress.cs's procedural grooms (resampled as the builder resamples them) on a 9 cm head, roots on its surface.
    std::vector<Strand> StressGuides(ProceduralHairStyle style, std::uint32_t points, float amplitude, float waves, std::uint32_t seed, int count,
        float exitDegrees = 90.0f)
    {
        ProceduralGroomSettings p;
        p.exitAngleRadians = exitDegrees * static_cast<float>(kPi) / 180.0f;
        p.style = style;
        p.strandCount = 64;
        p.pointsPerStrand = points;
        p.seed = seed;
        p.capRadius = 0.09f;
        p.droop = 6.0f;
        p.waveCount = waves;
        p.waveAmplitude = amplitude;
        const GroomSource groom = GenerateGroomOnSphereCap(p);
        std::vector<Strand> guides;
        for (int g = 0; g < count; ++g) {
            Strand guide;
            ResampleGuide(groom, static_cast<std::uint32_t>(g) * (64u / static_cast<std::uint32_t>(count)), GroomBuildSettings{}, guide.rest);
            guide.normal = Normalize(guide.rest[1] - guide.rest[0]);
            const std::size_t n = guide.rest.size();
            guide.rod.bend.assign(n, Float3{});
            guide.rod.tensions.assign(n, 0.0f);
            guide.rod.twists.assign(n, 0.0f);
            guide.x = guide.rigid = guide.previous = guide.rest;
            guide.reaction.assign(n, 0.0f);
            guide.frames.assign(n - 1, HairQuatIdentity());
            guides.push_back(guide);
        }
        return guides;
    }

    struct MotionResult {
        float strain = 0.0f, penetration = 0.0f, leader = 0.0f, deviation = 0.0f, settle = -1.0f, sag = 0.0f, endSpeed = 0.0f;
        float speedAfter[3] = { 0.0f, 0.0f, 0.0f }; // mean point speed 0.25, 0.5 and 1 s after the motion
    };

    // hair_stress.cs's `drop` (0.30 s free fall, stopped at 6 g) or `shake_hard` (yaw +-40 degrees at 3 Hz, 2.25 cycles), 4 substeps of
    // 1/240 s, then 3 s still: the peak substep-end strain, the deepest a free point ends a substep inside a collider's margin, the
    // length pass's largest move, the peak mean deviation from the rigid pose, the settle time from the motion's end (30 frames with
    // the mean point speed under 3 mm/s), the mean deviation at the end and the fastest point over the last second.
    int g_diag = 0;
    float g_shapeCompliance = 0.01f; // hair.sim shape_compliance (the fast solver's pull); step S17e's study varies it
    float g_headRadius = 0.0885f;     // step S17e's study: the Yuksel models' head
    MotionResult RunMotion(std::vector<Strand> guides, bool drop, const FastSettings& f)
    {
        RodSettings s;
        if (g_diag == 1) s.staticFriction = s.kineticFriction = 0.0f;
        if (g_diag == 2) s.head = false;
        s.headRadius = g_headRadius; // the roots' sphere less the margin and a little: points 1 outside
        s.neck = false;
        s.shapeCompliance = g_shapeCompliance;
        MotionResult r;
        const float h = s.substepSeconds;
        const float motionEnd = drop ? 0.35f : 0.75f;
        int still = 0;
        for (int frame = 0; frame < static_cast<int>((motionEnd + 3.0f) * 60.0f); ++frame) {
            const float frameEnd = static_cast<float>(frame + 1) / 60.0f;
            float meanSpeed = 0.0f, deviation = 0.0f, fastest = 0.0f;
            int count = 0;
            for (int k = 1; k <= 4; ++k) {
                const float t = frameEnd - (4 - k) * h;
                HairQuat root = HairQuatIdentity();
                Float3 offset{};
                if (drop) {
                    const float fall = std::min(t, 0.30f), v = 9.81f * 0.30f, stop = std::clamp(t - 0.30f, 0.0f, v / 58.86f);
                    offset.y = -0.5f * 9.81f * fall * fall - (v * stop - 0.5f * 58.86f * stop * stop);
                } else if (t < motionEnd) {
                    root = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, 40.0f * static_cast<float>(kPi) / 180.0f * std::sin(2.0f * static_cast<float>(kPi) * 3.0f * t));
                }
                for (Strand& g : guides) {
                    rodcpu::Turn(g, root, offset);
                    const FastStats st = Substep(g, s, f);
                    r.strain = std::max(r.strain, st.strain);
                    r.penetration = std::max(r.penetration, st.penetration);
                    r.leader = std::max(r.leader, st.leaderMove);
                    if (k == 4) {
                        for (std::size_t j = 2; j < g.x.size(); ++j) {
                            const float speed = Length(g.x[j] - g.previous[j]) / h;
                            meanSpeed += speed;
                            fastest = std::max(fastest, speed);
                            deviation += Length(g.x[j] - g.rigid[j]);
                            ++count;
                        }
                    }
                }
            }
            meanSpeed /= static_cast<float>(count);
            deviation /= static_cast<float>(count);
            r.deviation = std::max(r.deviation, deviation);
            if (frameEnd > motionEnd) {
                still = meanSpeed < 0.003f ? still + 1 : 0;
                if (still == 30 && r.settle < 0.0f) r.settle = frameEnd - motionEnd - 0.5f;
            }
            for (int a = 0; a < 3; ++a) {
                if (frame == static_cast<int>((motionEnd + (a == 0 ? 0.25f : a == 1 ? 0.5f : 1.0f)) * 60.0f)) r.speedAfter[a] = meanSpeed;
            }
            r.sag = deviation;
            if (frameEnd > motionEnd + 2.0f) r.endSpeed = std::max(r.endSpeed, fastest);
            for (const Strand& g : guides) CHECK(Finite(g));
        }
        return r;
    }

    float Drape(float lift, float& restGap, float& creep, float& holdSpeed, float& speed, const FastSettings& f = FastSettings{});

    // At rest from the groomed shape on the head (the pull on), the fastest point over the 4th second and the mean point speed (mm/s).
    void RestSpeeds(std::vector<Strand> guides, const FastSettings& f, float& fastest, float& mean)
    {
        RodSettings s;
        s.headRadius = 0.0885f;
        s.neck = false;
        s.shapeCompliance = 0.01f;
        fastest = mean = 0.0f;
        int count = 0;
        for (int k = 0; k < 4 * 240; ++k) {
            for (Strand& g : guides) {
                Substep(g, s, f);
                if (k < 3 * 240) continue;
                for (std::size_t j = 2; j < g.x.size(); ++j) {
                    const float speed = Length(g.x[j] - g.previous[j]) / s.substepSeconds;
                    fastest = std::max(fastest, speed);
                    mean += speed;
                    ++count;
                }
            }
        }
        mean /= static_cast<float>(std::max(count, 1));
    }

    void StretchStudy()
    {
        struct Groom {
            const char* name;
            ProceduralHairStyle style;
            std::uint32_t points;
            float amplitude, waves;
            std::uint32_t seed;
        };
        const Groom grooms[] = { { "straight", ProceduralHairStyle::Straight, 33, 0.0f, 0.0f, 11 }, { "curly", ProceduralHairStyle::Curly, 65, 0.005f, 8.0f, 13 } };
        struct Variant {
            const char* name;
            FastSettings f;
        };
        std::vector<Variant> variants;
        FastSettings s17c;
        s17c.direct = false;
        s17c.symmetric = false;
        s17c.sweepFactor = 1.0f;
        s17c.leader = false;
        s17c.coulomb = false;
        s17c.stretchPasses = 3;
        variants.push_back({ "S17c", s17c });
        FastSettings s17d;
        s17d.direct = false;
        variants.push_back({ "S17d (sweep)", s17d });
        variants.push_back({ "S17d2 (direct)", FastSettings{} });
        FastSettings v = FastSettings{};
        v.leader = false;
        variants.push_back({ "no length pass", v });
        v.leader = true;
        for (float damping : { 0.0f, 0.5f, 0.9f, 1.0f }) {
            v.leaderDamping = damping;
            static char names[4][40];
            const int k = damping == 0.0f ? 0 : damping == 0.5f ? 1 : damping == 0.9f ? 2 : 3;
            std::snprintf(names[k], sizeof(names[k]), "S17d, s %.1f", damping);
            variants.push_back({ names[k], v });
        }
        v.leaderDamping = HAIR_FAST_LEADER_DAMPING;
        v.stretchPasses = 2;
        variants.push_back({ "S17d, 2 passes", v });
        v.stretchPasses = 1;
        variants.push_back({ "S17d, 1 pass", v });
        v.stretchPasses = HAIR_FAST_STRETCH_PASSES;
        v.lengthClamp = false;
        variants.push_back({ "no length clamp", v });
        v.lengthClamp = true;
        v.leaderLast = true;
        v.frictionFirst = true;
        variants.push_back({ "friction first, length last", v });
        v.frictionFirst = false;
        variants.push_back({ "friction last, length last", v });
        v.leaderLast = false;
        v.frictionFirst = true;
        variants.push_back({ "friction first", v });
        v.frictionFirst = false;
        v.leaderKeepsVelocity = true;
        variants.push_back({ "length keeps velocity", v });
        v.leaderKeepsVelocity = false;
        for (int curly = 0; curly < 3; ++curly) {
            const std::vector<Strand> rest = curly == 1 ? StressGuides(ProceduralHairStyle::Curly, 65, 0.005f, 8.0f, 13, 16)
                : curly == 2 ? StressGuides(ProceduralHairStyle::Straight, 33, 0.0f, 0.0f, 14, 64, 15.0f) : StressGuides(ProceduralHairStyle::Straight, 33, 0.0f, 0.0f, 11, 16);
            std::printf("fast S17d study: %s at rest on the head, fastest / mean point speed over the 4th second (mm/s):", curly == 1 ? "curly" : curly == 2 ? "combed" : "straight");
            for (const Variant& variant : variants) {
                float fastest, mean;
                RestSpeeds(rest, variant.f, fastest, mean);
                std::printf(" %s %.2f / %.3f;", variant.name, fastest * 1000.0f, mean * 1000.0f);
            }
            std::printf("\n");
        }
        std::printf("fast S17d study: drape across a capsule, fastest point at rest (mm/s) by variant:");
        for (const Variant& variant : variants) {
            float restGap, creep, holdSpeed, speed;
            Drape(0.05f, restGap, creep, holdSpeed, speed, variant.f);
            std::printf(" %s %.1f;", variant.name, holdSpeed * 1000.0f);
        }
        std::printf("\n");
        for (const Groom& g : grooms) {
            const std::vector<Strand> guides = StressGuides(g.style, g.points, g.amplitude, g.waves, g.seed, 16);
            std::printf("fast S17d study: %s (%zu points a guide), 16 guides: strain %% / penetration mm / leader move mm / deviation peak mm / settle s / end "
                        "deviation mm / end speed mm/s / mean speed 0.25, 0.5, 1 s after, mm/s\n", g.name, guides[0].rest.size());
            for (int drop = 1; drop >= 0; --drop) {
                for (const Variant& variant : variants) {
                    g_diag = std::string(variant.name).find("no friction") != std::string::npos ? 1 : std::string(variant.name).find("no head") != std::string::npos ? 2 : 0;
                    const MotionResult r = RunMotion(guides, drop != 0, variant.f);
                    std::printf("  %-6s %-30s %7.3f %7.3f %7.3f %8.2f %6.2f %7.2f %7.2f %7.1f %7.1f %7.1f\n", drop ? "drop" : "shake", variant.name,
                        100.0f * r.strain, 1000.0f * r.penetration, 1000.0f * r.leader, 1000.0f * r.deviation, r.settle, 1000.0f * r.sag, 1000.0f * r.endSpeed,
                        1000.0f * r.speedAfter[0], 1000.0f * r.speedAfter[1], 1000.0f * r.speedAfter[2]);
                }
            }
        }
    }

    // --------------------------------------------------------------------------------------------------------------
    // Step S17e: the sag-free rest state (SolveFastRest).

    // How a guide set takes its rest state: `fit` the fast solver's sag-free multipliers (SolveFastRest), from the rod's stiffening
    // (`rodStiffness`: the rod's inverse stiffened to its bounds, as the runtime's default rest state leaves Hair.GuideRodRest) or from
    // none, with or without stiffening to the fit's own bounds; or the rod's own bend multipliers reused (`rodBend`).
    struct RestMode {
        const char* name;
        bool fit = false, rodStiffness = false, ownBounds = false, rodBend = false;
        float maxShift = 0.25f;
    };
    struct RestPrep {
        FastRestStats worst;
        int stiffened = 0, rows = 0, rodStiffened = 0;
        double seconds = 0.0;
    };
    RestPrep PrepareRest(std::vector<Strand>& guides, const RestMode& mode)
    {
        RestPrep prep;
        const GroomPhysicalMaterial material;
        for (Strand& g : guides) {
            g.fastRest.clear();
            g.stiffness.assign(g.rest.size(), 1.0f);
            if (mode.rodStiffness || mode.rodBend) {
                RodInverseSettings settings;
                settings.stiffenToBounds = true;
                settings.compliances = RodCompliancesOf(material);
                settings.staticFriction = material.staticFriction;
                RodRest rest;
                RodInverseStats stats;
                SolveGuideRestState(g.rest, g.normal, {}, settings, g.stiffness, rest, stats);
                for (std::size_t i = 2; i < g.stiffness.size(); ++i) prep.rodStiffened += g.stiffness[i] > 1.0f ? 1 : 0;
                if (mode.rodBend) g.fastRest = rest.bend;
            }
            prep.rows += static_cast<int>(g.rest.size()) - 2;
            if (!mode.fit) continue;
            FastRestSettings settings;
            settings.bendCompliance = RodCompliancesOf(material).bendCompliance;
            settings.stiffenToBounds = mode.ownBounds;
            settings.maxShift = mode.maxShift;
            FastRestStats stats;
            const auto start = std::chrono::steady_clock::now();
            SolveFastRest(g.rest, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, g.normal, settings, g.stiffness, g.fastRest, stats);
            prep.seconds += std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            prep.worst.largestShift = std::max(prep.worst.largestShift, stats.largestShift);
            prep.worst.forceResidual = std::max(prep.worst.forceResidual, stats.forceResidual);
            prep.worst.largestFactor = std::max(prep.worst.largestFactor, stats.largestFactor);
            prep.worst.walks = std::max(prep.worst.walks, stats.walks);
            prep.stiffened += stats.stiffenedRows;
        }
        return prep;
    }

    // Released from the groomed shape on the head (still, the pull at g_shapeCompliance) for `seconds`: each free point's distance from
    // the groomed shape at the end (median, p95, largest; m) and the fastest point over the last 0.25 s (m/s).
    struct ReleaseResult {
        float median = 0.0f, p95 = 0.0f, largest = 0.0f, speed = 0.0f;
    };
    ReleaseResult Release(std::vector<Strand> guides, const FastSettings& f, float seconds = 2.0f, HairQuat root = HairQuatIdentity())
    {
        for (Strand& g : guides) {
            rodcpu::Turn(g, root);
            g.x = g.previous = g.rigid;
        }
        RodSettings s;
        s.headRadius = g_headRadius;
        s.neck = false;
        s.shapeCompliance = g_shapeCompliance;
        ReleaseResult r;
        const int steps = static_cast<int>(seconds / s.substepSeconds + 0.5f);
        for (int k = 0; k < steps; ++k) {
            for (Strand& g : guides) {
                Substep(g, s, f);
                if (k < steps - 60) continue;
                for (std::size_t j = 2; j < g.x.size(); ++j) r.speed = std::max(r.speed, Length(g.x[j] - g.previous[j]) / s.substepSeconds);
            }
        }
        std::vector<float> d;
        for (const Strand& g : guides) {
            CHECK(Finite(g));
            for (std::size_t j = 2; j < g.x.size(); ++j) d.push_back(Length(g.x[j] - g.rigid[j]));
        }
        std::sort(d.begin(), d.end());
        r.median = d[d.size() / 2];
        r.p95 = d[std::min(d.size() - 1, static_cast<std::size_t>(0.95 * static_cast<double>(d.size())))];
        r.largest = d.back();
        return r;
    }

    // Step S17e's study: guides of a Yuksel model as hair_stress.cs loads it (Z up onto +Y, its unit scale and offset; the builder's
    // defaults, so resampled as the GPU's), `count` of them spread over the ranks; the head's radius as the scenario fits it.
    std::vector<Strand> ModelGuides(bool straight, int count, float& headRadius)
    {
        std::vector<Strand> guides;
        const char* folder = std::getenv("HAIR_FAST_STUDY_HAIR_DIR");
        if (!folder) return guides;
        GroomSource source;
        std::string error;
        if (!LoadHairFile(std::string(folder) + "/" + (straight ? "wStraight.hair" : "wCurly.hair"), source, &error)) return guides;
        const float unitScale = straight ? 0.016218f : 0.016735f;
        const Float3 offset = straight ? Float3{ 0.184055f, -0.471993f, -0.006498f } : Float3{ 0.186672f, -0.508775f, 0.000462f };
        headRadius = (straight ? 0.4253f : 0.4210f) * 0.18f - 0.002f;
        for (Float3& p : source.positions) p = Float3{ p.x, p.z, -p.y } * unitScale + offset;
        for (float& w : source.widths) w *= unitScale;
        GroomBuildSettings build;
        build.maxVertexLevel = straight ? 5u : 6u;
        BuiltGroom groom;
        if (!BuildGroom(source, nullptr, build, groom, &error)) return guides;
        const std::uint32_t total = groom.GuideCount();
        for (int k = 0; k < count; ++k) {
            const std::uint32_t rank = static_cast<std::uint32_t>(static_cast<std::uint64_t>(k) * total / static_cast<std::uint32_t>(count));
            Strand guide;
            guide.rest = GuideRestPoints(groom, rank);
            if (guide.rest.size() < 3u) continue;
            guide.normal = groom.rootBindings[groom.guideStrandIndices[rank]].restNormal;
            const std::size_t n = guide.rest.size();
            guide.rod.bend.assign(n, Float3{});
            guide.rod.tensions.assign(n, 0.0f);
            guide.rod.twists.assign(n, 0.0f);
            guide.x = guide.rigid = guide.previous = guide.rest;
            guide.reaction.assign(n, 0.0f);
            guide.frames.assign(n - 1, HairQuatIdentity());
            guides.push_back(guide);
        }
        return guides;
    }

    void RestFitStudy()
    {
        struct Groom {
            const char* name;
            ProceduralHairStyle style;
            std::uint32_t points;
            float amplitude, waves;
            std::uint32_t seed;
            float exit;
        };
        const Groom grooms[] = { { "straight", ProceduralHairStyle::Straight, 33, 0.0f, 0.0f, 11, 90.0f }, { "wavy", ProceduralHairStyle::Wavy, 33, 0.006f, 5.0f, 12, 90.0f },
            { "curly", ProceduralHairStyle::Curly, 65, 0.005f, 8.0f, 13, 90.0f }, { "combed", ProceduralHairStyle::Straight, 33, 0.0f, 0.0f, 14, 15.0f },
            { "wstraight", ProceduralHairStyle::Straight, 0, 0.0f, 0.0f, 0, 0.0f }, { "wcurly", ProceduralHairStyle::Curly, 0, 0.0f, 0.0f, 0, 0.0f } };
        const RestMode modes[] = { { "none, rod s (S17d2)", false, true }, { "none, s 1", false, false }, { "fit, rod s, cap", true, true },
            { "fit, rod s + own bounds", true, true, true }, { "fit, own bounds", true, false, true }, { "fit, s 1, cap", true, false },
            { "rod bend, rod s", false, true, false, true }, { "fit, own bounds 0.1", true, false, true, false, 0.1f },
            { "fit, s 1, cap 0.5", true, false, false, false, 0.5f }, { "fit, s 1, cap 1", true, false, false, false, 1.0f },
            { "fit, s 1, cap 10", true, false, false, false, 10.0f } };
        // The physics suite's cantilever (10 cm, the physics fibre, horizontal): the rows' stiffening the rod's inverse and the fit take.
        for (int segments : { 8, 16, 32, 64 }) {
            Strand strand = StraightStrand(segments, 0.10);
            GroomPhysicalMaterial fibre;
            fibre.fibreCount = 1.0f;
            fibre.bondingExponent = 1.0f;
            RodInverseSettings rod;
            rod.stiffenToBounds = true;
            rod.compliances = RodCompliancesOf(fibre);
            std::vector<float> rodStiffness(strand.rest.size(), 1.0f), fastStiffness(strand.rest.size(), 1.0f);
            RodRest rest;
            RodInverseStats rodStats;
            SolveGuideRestState(strand.rest, Float3{ 1.0f, 0.0f, 0.0f }, {}, rod, rodStiffness, rest, rodStats);
            FastRestSettings fast;
            fast.bendCompliance = RodCompliancesOf(fibre).bendCompliance;
            FastRestStats fastStats;
            std::vector<Float3> bend;
            SolveFastRest(strand.rest, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, Float3{ 1.0f, 0.0f, 0.0f }, fast, fastStiffness, bend, fastStats);
            std::printf("fast S17e study: physics cantilever, %d segments: largest stiffening rod %.1f, fit %.1f (largest asked move %.2f of a segment)\n", segments,
                *std::max_element(rodStiffness.begin(), rodStiffness.end()), *std::max_element(fastStiffness.begin(), fastStiffness.end()), fastStats.largestShift);
        }
        const int count = std::getenv("HAIR_FAST_STUDY_GUIDES") ? std::atoi(std::getenv("HAIR_FAST_STUDY_GUIDES")) : 16;
        const char* only = std::getenv("HAIR_FAST_STUDY_GROOM");
        for (const Groom& groom : grooms) {
            if (only && std::string(only) != groom.name) continue;
            g_headRadius = 0.0885f;
            const std::vector<Strand> base = groom.points == 0u ? ModelGuides(groom.style == ProceduralHairStyle::Straight, count, g_headRadius)
                                                                : StressGuides(groom.style, groom.points, groom.amplitude, groom.waves, groom.seed, count, groom.exit);
            if (base.empty()) continue;
            std::size_t most = 0u;
            for (const Strand& g : base) most = std::max(most, g.rest.size());
            std::printf("fast S17e study: %s, %zu guides of up to %zu points\n", groom.name, base.size(), most);
            std::printf("  %-26s %5s | fit: shift max, stiffened rows (rod's), factor max, residual, ms | release: median / p95 / max mm, speed mm/s | shake: "
                        "peak dev mm, settle s, end dev mm, end speed mm/s | drop: same\n", "mode", "pull");
            for (const RestMode& mode : modes) {
                std::vector<Strand> guides = base;
                const RestPrep prep = PrepareRest(guides, mode);
                FastSettings f;
                f.restCap = mode.maxShift;
                for (float pull : { 0.01f, 0.0f }) {
                    g_shapeCompliance = pull;
                    const ReleaseResult rel = Release(guides, f);
                    const MotionResult shake = RunMotion(guides, false, f);
                    const MotionResult drop = RunMotion(guides, true, f);
                    std::printf("  %-26s %5.3f | %5.2f %4d/%4d (%4d) %6.1f %8.2e %6.2f | %6.2f %6.2f %6.2f %6.2f | %6.1f %5.2f %6.2f %6.2f | %6.1f %5.2f %6.2f %6.2f\n",
                        mode.name, pull, prep.worst.largestShift, prep.stiffened, prep.rows, prep.rodStiffened, prep.worst.largestFactor, prep.worst.forceResidual,
                        prep.seconds * 1000.0, rel.median * 1000.0f, rel.p95 * 1000.0f, rel.largest * 1000.0f, rel.speed * 1000.0f, shake.deviation * 1000.0f, shake.settle,
                        shake.sag * 1000.0f, shake.endSpeed * 1000.0f, drop.deviation * 1000.0f, drop.settle, drop.sag * 1000.0f, drop.endSpeed * 1000.0f);
                    std::fflush(stdout);
                }
            }
        }
        g_shapeCompliance = 0.01f;
        g_headRadius = 0.0885f;
    }

    // --------------------------------------------------------------------------------------------------------------
    // The checks.

    // Static deflection against the rod's (HairRodCpu.h), the physics fibre and the default material: the direct solve (S17d2) is the
    // rod's to 2% at every resolution (S17d's sweep: 1.7 / 15 / 51 / 47x at 8 / 16 / 32 / 64 segments, its floor); and the free
    // oscillation's frequency within 2% of the rod's.
    void TestDeflection()
    {
        const double materials[2] = { 0.0, RodCompliancesOf(GroomPhysicalMaterial{}).bendCompliance * 1.0e8 };
        for (int m = 0; m < 2; ++m) {
            std::printf("fast S17d2: uniform-load cantilever (10 cm, %s), static tip deflection fast / rod at 4 / 8 / 16 / 32 / 64 segments:",
                m == 0 ? "physics fibre" : "default material");
            for (int segments : { 4, 8, 16, 32, 64 }) {
                const Deflection fast = FastDeflection(segments, FastSettings{}, false, 4, materials[m]);
                const Deflection rod = FastDeflection(segments, FastSettings{}, true, 4, materials[m]);
                std::printf(" %.3f", fast.ratio / rod.ratio);
                CHECK(std::abs(fast.ratio / rod.ratio - 1.0) <= 0.02);
                CHECK(fast.creep <= 2.0e-3); // (the rod creeps 1e-3 at 64 segments of the default material)
            }
            std::printf("\n");
        }
        std::printf("fast S17d2: free oscillation (physics fibre) fast / rod frequency at 8 / 32 / 64 segments:");
        for (int segments : { 8, 32, 64 }) {
            const double ratio = FastOscillation(segments, FastSettings{}).hertz / FastOscillation(segments, FastSettings{}, true).hertz;
            std::printf(" %.3f", ratio);
            CHECK(std::abs(ratio - 1.0) <= 0.02);
        }
        std::printf("\n");
    }

    // Through hair_stress.cs's drop and hard shake on its straight and curly grooms: no segment ends a substep stretched past
    // HAIR_FAST_LENGTH_TOLERANCE (the length clamp after the last collision) and no point ends it more than 0.5 mm inside a margin.
    void TestStretchBound()
    {
        float strain = 0.0f, penetration = 0.0f, leader = 0.0f;
        for (int curly = 0; curly < 2; ++curly) {
            const std::vector<Strand> guides = curly ? StressGuides(ProceduralHairStyle::Curly, 65, 0.005f, 8.0f, 13, 8)
                                                     : StressGuides(ProceduralHairStyle::Straight, 33, 0.0f, 0.0f, 11, 8);
            for (int drop = 0; drop < 2; ++drop) {
                const MotionResult r = RunMotion(guides, drop != 0, FastSettings{});
                strain = std::max(strain, r.strain);
                penetration = std::max(penetration, r.penetration);
                leader = std::max(leader, r.leader);
            }
        }
        std::printf("fast S17d: drop and hard shake, straight and curly guides: substep-end strain at most %.2e, %.2f mm inside the margin at most, the "
                    "length pass's largest move %.1f mm\n", strain, penetration * 1000.0f, leader * 1000.0f);
        CHECK(strain <= HAIR_FAST_LENGTH_TOLERANCE + 1.0e-5f);
        CHECK(penetration <= 5.0e-4f);
    }

    // Curly guides at rest on the head stay still (fastest point under 2 mm/s): with two stretch passes the length pass's steady
    // correction of what they left, through its velocity correction, kept them at 4 mm/s (the GPU's curly groom never slept).
    void TestRest()
    {
        float fastest, mean;
        RestSpeeds(StressGuides(ProceduralHairStyle::Curly, 65, 0.005f, 8.0f, 13, 16), FastSettings{}, fastest, mean);
        std::printf("fast S17d: curly guides at rest on the head: fastest point %.2f mm/s, mean %.3f mm/s over the 4th second\n", fastest * 1000.0f, mean * 1000.0f);
        CHECK(fastest < 2.0e-3f);
    }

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
        return strand;
    }

    // A limp strand of `points` points lying across a slope of `degrees` (a 2 m sphere), its root points across the slope and its
    // free points on the surface: how far its tip slides in `seconds` from rest (HairRodContactTests.cpp's slope, every free point).
    float SlopeSlide(float degrees, int points, float staticFriction, float kineticFriction, float seconds)
    {
        const float theta = degrees * static_cast<float>(kPi) / 180.0f;
        const Float3 normal{ std::sin(theta), std::cos(theta), 0.0f };
        const Float3 point{ 0.0f, 0.5f, 0.0f };
        RodSettings s = Bare();
        s.staticFriction = staticFriction;
        s.kineticFriction = kineticFriction;
        s.bendCompliance = 1.0e3f; // no bend to speak of: the free points turn about their parents
        s.damping = 0.0f;
        const float radius = 2.0f;
        const Float3 center = point - normal * (radius + s.margin);
        s.extra.push_back({ center, center, radius });
        Strand strand = LineStrand(point - Float3{ 0.0f, 0.0f, 0.02f }, Float3{ 0.0f, 0.0f, 1.0f }, points, 0.01f);
        for (std::size_t j = 2; j < strand.x.size(); ++j) {
            // On the sphere's surface plus the margin (the line is tangent at point 2; further points sit a hair above).
            strand.x[j] = strand.previous[j] = strand.rest[j] = strand.rigid[j] = center + HairSfNormalize(strand.x[j] - center, normal) * (radius + s.margin);
        }
        const int steps = static_cast<int>(seconds / s.substepSeconds + 0.5f);
        for (int k = 0; k < steps; ++k) Substep(strand, s);
        return Length(strand.x.back() - strand.rest.back());
    }

    void TestSlope()
    {
        const float mu = GroomPhysicalMaterial{}.staticFriction, muKinetic = GroomPhysicalMaterial{}.kineticFriction;
        const float onset = std::atan(mu) * 180.0f / static_cast<float>(kPi);
        for (int points : { 3, 9 }) {
            float first = -1.0f;
            std::printf("fast S17d: slope, %d points, mu_s %.2f, mu_k %.2f (tan theta = mu_s at %.2f degrees): tip slide in 0.5 s from rest by slope\n ", points, mu,
                muKinetic, onset);
            for (float degrees = onset - 3.0f; degrees <= onset + 3.01f; degrees += 0.5f) {
                const float slide = SlopeSlide(degrees, points, mu, muKinetic, 0.5f);
                std::printf(" %.1f: %.2e m;", degrees, slide);
                if (first < 0.0f && slide > 1.0e-4f) first = degrees;
            }
            const float control = SlopeSlide(onset + 3.0f, points, 0.0f, 0.0f, 0.5f);
            std::printf("\n  slip begins at %.1f degrees; no friction at %.1f degrees: %.3f m\n", first, onset + 3.0f, control);
            CHECK(SlopeSlide(onset - 1.0f, points, mu, muKinetic, 0.5f) < 1.0e-5f);
            CHECK(SlopeSlide(onset + 1.0f, points, mu, muKinetic, 0.5f) > 1.0e-3f);
            CHECK(first > 0.0f && std::abs(first - onset) <= 1.0f);
            CHECK(control > SlopeSlide(onset + 3.0f, points, mu, muKinetic, 0.5f));
        }
    }

    // A drape: a strand (15 cm, 16 points, the default material) resting under gravity across a horizontal capsule below its middle
    // holds (still after 1.5 s, on the capsule); then its root lifted `lift` in 0.25 s and held (HairRodContactTests.cpp's lift-off).
    // Returns the lowest point's gap to the capsule 1 s after.
    float Drape(float lift, float& restGap, float& creep, float& holdSpeed, float& speed, const FastSettings& f)
    {
        Strand strand = LineStrand(Float3{ 0.0f, 0.3f, 0.0f }, Float3{ 1.0f, 0.0f, 0.0f }, 16, 0.01f);
        RodSettings s = Bare();
        const float radius = 0.03f;
        const Float3 axis{ 0.08f, 0.3f - radius - s.margin - 1.0e-3f, 0.0f };
        s.extra.push_back({ axis - Float3{ 0.0f, 0.0f, 0.1f }, axis + Float3{ 0.0f, 0.0f, 0.1f }, radius });
        const float h = s.substepSeconds;
        std::vector<Float3> held;
        for (int k = 0; k < static_cast<int>(2.0f / h); ++k) {
            Substep(strand, s, f);
            if (k == static_cast<int>(1.5f / h)) held = strand.x;
        }
        restGap = 1.0e6f;
        creep = holdSpeed = 0.0f;
        for (std::size_t j = 2; j < strand.x.size(); ++j) {
            restGap = std::min(restGap, rodcpu::NearestGap(strand, strand.x[j], s));
            creep = std::max(creep, Length(strand.x[j] - held[j]));
            holdSpeed = std::max(holdSpeed, Length(strand.x[j] - strand.previous[j]) / h);
        }
        const int steps = static_cast<int>(0.25f / h);
        for (int k = 0; k < static_cast<int>(1.25f / h); ++k) {
            const float share = std::min(static_cast<float>(k + 1) / static_cast<float>(steps), 1.0f);
            rodcpu::Turn(strand, HairQuatIdentity(), Float3{ 0.0f, lift * share, 0.0f });
            // The capsule stays where it is: Turn moves every collider with the root, so take the lift back from it.
            s.extra[0].a = axis - Float3{ 0.0f, 0.0f, 0.1f } - Float3{ 0.0f, lift * share, 0.0f };
            s.extra[0].b = axis + Float3{ 0.0f, 0.0f, 0.1f } - Float3{ 0.0f, lift * share, 0.0f };
            Substep(strand, s, f);
        }
        float gap = 1.0e6f;
        speed = 0.0f;
        for (std::size_t j = 2; j < strand.x.size(); ++j) {
            gap = std::min(gap, rodcpu::NearestGap(strand, strand.x[j], s));
            speed = std::max(speed, Length(strand.x[j] - strand.previous[j]) / h);
        }
        return gap;
    }

    // The drape holds; lifted 12 cm, further than the strand reaches the capsule from its root, it comes off. (Lifted 5 cm it comes off
    // too since S17d2, as the rod's strand does: S17d's sweep left it limp at 1 cm segments, and it stayed over the capsule like a rope.)
    // Step S17e: the sag-free rest state (SolveFastRest, stiffened to its bounds from the material's stiffness) holds hair_stress.cs's
    // straight and curly guides on the head where they were groomed, with the shape pull off, also with the head turned 90 degrees about
    // the vertical (the moves turn with the root); without it they sag 10-50 mm. On the Yuksel models (HAIR_FAST_STUDY=4 with
    // HAIR_FAST_STUDY_HAIR_DIR) it holds them to 0.2 mm as well, after stiffening nearly every row.
    void TestRestFit()
    {
        const RestMode plain{ "none" }, fit{ "fit, own bounds", true, false, true };
        for (int curly = 0; curly < 2; ++curly) {
            const std::vector<Strand> base = curly ? StressGuides(ProceduralHairStyle::Curly, 65, 0.005f, 8.0f, 13, 8)
                                                   : StressGuides(ProceduralHairStyle::Straight, 33, 0.0f, 0.0f, 11, 8);
            std::vector<Strand> sagging = base, fitted = base;
            PrepareRest(sagging, plain);
            const RestPrep prep = PrepareRest(fitted, fit);
            g_shapeCompliance = 0.0f; // (on the CPU 0 is no pull)
            const ReleaseResult before = Release(sagging, FastSettings{});
            const ReleaseResult after = Release(fitted, FastSettings{});
            const ReleaseResult turned = Release(fitted, FastSettings{}, 2.0f, HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, 0.5f * static_cast<float>(kPi)));
            g_shapeCompliance = 0.01f;
            std::printf("fast S17e: %s guides released, pull off: drift p95 %.2f mm without the rest fit, %.3f mm with it (%.3f mm turned 90 degrees; "
                        "largest %.3f mm, fastest point %.2f mm/s); fit: %d of %d rows stiffened, residual %.1e m/s^2, %.1f us a guide\n",
                curly ? "curly" : "straight", before.p95 * 1000.0f, after.p95 * 1000.0f, turned.p95 * 1000.0f, after.largest * 1000.0f, after.speed * 1000.0f,
                prep.stiffened, prep.rows, prep.worst.forceResidual, prep.seconds * 1.0e6 / static_cast<double>(base.size()));
            CHECK(before.p95 > 0.01f);
            CHECK(after.p95 < 3.0e-4f && turned.p95 < 3.0e-4f);
            CHECK(after.speed < 2.0e-3f);
            CHECK(prep.worst.forceResidual < 1.0e-2f);
        }
    }

    // Step S17f: the fast solver integrates as the rod does (rodcpu::SubstepIntegrate: drag across and along the strand, the rate's
    // along at half, or the physical drag). A horizontal 10 cm cantilever (16 segments, the default material) in a 3 m/s gust at 45
    // degrees to it in its vertical plane for 0.3 s, then still air: the tip's largest move from where it hung and its move 1 s after
    // the gust, fast over rod, with the rate drag and with physical air (no twist on fast; the gust is in the strand's plane).
    void TestWind()
    {
        for (int physical = 0; physical < 2; ++physical) {
            float peak[2] = {}, after[2] = {};
            for (int rod = 0; rod < 2; ++rod) {
                RodSettings s = Bare();
                s.bendCompliance = RodCompliancesOf(GroomPhysicalMaterial{}).bendCompliance;
                s.physicalDrag = physical != 0;
                Strand strand = StraightStrand(16, 0.10);
                const float h = s.substepSeconds;
                for (int k = 0; k < static_cast<int>(3.0f / h); ++k) { // hang still first
                    if (rod) rodcpu::Substep(strand, s, Float3{});
                    else Substep(strand, s);
                }
                const Float3 hung = strand.x.back();
                const Float3 gust = Float3{ 1.0f, 1.0f, 0.0f } * (3.0f / std::sqrt(2.0f));
                for (int k = 0; k < static_cast<int>(1.3f / h); ++k) {
                    const Float3 air = static_cast<float>(k) * h < 0.3f ? gust : Float3{};
                    if (rod) rodcpu::Substep(strand, s, air);
                    else Substep(strand, s, FastSettings{}, air);
                    peak[rod] = std::max(peak[rod], Length(strand.x.back() - hung));
                }
                after[rod] = Length(strand.x.back() - hung);
                CHECK(Finite(strand));
            }
            std::printf("fast S17f: cantilever in a 45-degree gust, %s: tip's largest move fast %.2f mm, rod %.2f mm (%.3fx); 1 s after: fast %.3f mm, rod %.3f mm\n",
                physical ? "physical air" : "rate drag", peak[0] * 1000.0f, peak[1] * 1000.0f, peak[0] / peak[1], after[0] * 1000.0f, after[1] * 1000.0f);
            CHECK(std::abs(peak[0] / peak[1] - 1.0f) <= 0.1f);
        }
    }

    void TestDrape()
    {
        float restGap, creep, holdSpeed, speed5, speed12;
        const float gap5 = Drape(0.05f, restGap, creep, holdSpeed, speed5);
        const float gap12 = Drape(0.12f, restGap, creep, holdSpeed, speed12);
        std::printf("fast S17d: drape across a capsule: lowest gap at rest %.3f mm, moved %.3f mm over 0.5 s, fastest %.1f mm/s; root lifted 5 cm: lowest "
                    "point %.1f mm off the capsule after 1 s (%.1f mm/s); lifted 12 cm: %.1f mm (%.1f mm/s)\n",
            restGap * 1000.0f, creep * 1000.0f, holdSpeed * 1000.0f, gap5 * 1000.0f, speed5 * 1000.0f, gap12 * 1000.0f, speed12 * 1000.0f);
        CHECK(restGap < 1.0e-4f); // it rests on the capsule
        CHECK(creep < 1.0e-3f);   // and holds there
        CHECK(holdSpeed < 5.0e-3f); // still (the length pass after the last collision kept it at 7-10 mm/s)
        CHECK(gap12 > 5.0e-3f);   // lifted clear, it comes off
    }

    // --------------------------------------------------------------------------------------------------------------------
    // Step S17g: ties and bundles on the fast solver against the rod, in HairTieTests.cpp's scenes (hair_ties.cs's ponytail and braid
    // on a 9 cm head and neck, in metres). Both solvers run here in the same harness: the ties act between the strands' substep parts
    // as the simulate pass does (a free tie's members projected before each stretch pass, HairProjectFreeTies; a sliding tie's slide
    // after the substep from its clamp's reaction along the axis); a bundle's rod collides at the margin plus its radius.

    ProceduralGroomSettings TieHead(std::uint32_t strands)
    {
        ProceduralGroomSettings s;
        s.strandCount = strands;
        s.capRadius = 0.09f;
        s.capAngleRadians = 75.0f * static_cast<float>(kPi) / 180.0f;
        s.rootWidth = 80e-6f;
        s.tipWidth = 40e-6f;
        s.obstacles.push_back({ Float3{ 0.0f, -0.081f, 0.0f }, Float3{ 0.0f, -0.288f, 0.0f }, 0.0504f });
        return s;
    }

    ProceduralGroomSettings TiePonytail(GroomTieMode mode, GroomTieAttach attach)
    {
        ProceduralGroomSettings s = TieHead(200u);
        s.tieDirection = { 0.0f, 0.35f, 1.0f };
        s.tieDistance = 0.09f + 0.02f;
        s.tieRadius = 0.012f;
        s.tailDirection = { 0.0f, -0.3f, 1.0f };
        s.strandLength = 0.28f;
        s.lengthVariation = 0.15f;
        s.droop = 2.5f;
        s.pointsPerStrand = 25u;
        s.guideCount = 32u;
        s.tieGrip = 0.02f; // N a member guide; mu_s 0.4: it holds 8 mN
        s.tieMode = mode;
        s.tieAttach = attach;
        s.pinScalp = attach == GroomTieAttach::Transform;
        return s;
    }

    ProceduralGroomSettings TieBraid()
    {
        ProceduralGroomSettings s = TieHead(300u);
        s.tieDirection = { 0.0f, -0.1f, 1.0f };
        s.tieDistance = 0.09f + 0.015f;
        s.tieRadius = 0.015f;
        s.tailDirection = { 0.0f, -1.0f, 0.15f };
        return s;
    }

    struct TieRig {
        BuiltGroom groom;
        std::vector<Strand> strands;
        std::vector<int> tiePoint; // each guide's first tie point (-1: none)
        std::vector<float> slide;  // sliding: how far it has moved along the ring's axis
        // Step S17i: a released sliding tie's give-back: the slide left to give back and the tie point it moves (the guide's pins kept
        // until it is 0), at `giveSpeed` m/s.
        std::vector<float> give;
        std::vector<int> givePoint;
        float giveSpeed = HAIR_TIE_GIVE_BACK_SPEED;
        RodSettings settings;
        bool fast = false;
    };

    // The point of a guide held by its k-th tie.
    int RigTiePoint(const HairGuideConstraint& c, std::size_t count, std::uint32_t k)
    {
        for (std::uint32_t p = 2; p < count; ++p) {
            if (GuideMaskBit(c.tiePoints, p) && k-- == 0u) return static_cast<int>(p);
        }
        return -1;
    }

    // The groom built as the runtime loads it (the fast rest fit from the rows' stiffness as built, then the rod's rest state stiffened to its
    // bounds), its guides as strands of the solver's: the fast solver's rest multipliers and stiffness, or the rod's rows.
    TieRig MakeTieRig(const GroomSource& source, bool fast)
    {
        TieRig t;
        t.fast = fast;
        std::string error;
        GroomBuildSettings build;
        build.maxVertexLevel = 6u;
        BuildGroom(source, nullptr, build, t.groom, &error);
        CHECK(error.empty());
        std::vector<Float3> fastBend;
        std::vector<float> fastStiffness;
        ApplyFastRest(t.groom, 1.0f, fastBend, fastStiffness);
        RodInverseSettings inverse;
        inverse.metresPerUnit = 1.0f;
        inverse.stiffenToBounds = true;
        inverse.compliances = RodCompliancesOf(t.groom.material);
        inverse.staticFriction = t.groom.material.staticFriction;
        ApplyRodInverse(t.groom, {}, inverse, nullptr);
        const std::vector<std::size_t> rows = GuideRestRows(t.groom);
        const RodCompliances c = RodCompliancesOf(t.groom.material);
        t.settings.bendCompliance = c.bendCompliance;
        t.settings.twistRatio = c.twistRatio;
        t.settings.damping = t.groom.material.drag;
        t.settings.shapeCompliance = fast ? 0.01f : 0.005f; // each solver's default pull
        t.settings.headRadius = 0.09f;
        t.settings.neckRadius = 0.0504f;
        t.settings.substepSeconds = 1.0f / 480.0f;
        for (std::uint32_t rank = 0; rank < t.groom.GuideCount(); ++rank) {
            const std::vector<Float3> points = GuideRestPoints(t.groom, rank);
            const std::span<const HairGuideRodRest> rest(t.groom.guideRodRest.data() + rows[rank], points.size());
            Strand s;
            s.rest = points;
            s.rod = UnpackRodRest(rest);
            s.stiffness.resize(points.size());
            for (std::size_t i = 0; i < points.size(); ++i) {
                const float stiffness = fast ? fastStiffness[rows[rank] + i] : rest[i].stiffness;
                s.stiffness[i] = stiffness > 0.0f ? stiffness : 1.0f;
            }
            if (fast) s.fastRest.assign(fastBend.begin() + static_cast<std::ptrdiff_t>(rows[rank]), fastBend.begin() + static_cast<std::ptrdiff_t>(rows[rank] + points.size()));
            s.normal = t.groom.rootBindings[t.groom.guideStrandIndices[rank]].restNormal;
            s.x = s.previous = s.rigid = s.rest;
            s.frames.resize(points.size() - 1u);
            rodcpu::ResetFrames(s);
            s.reaction.assign(points.size(), 0.0f);
            const HairGuideConstraint& gc = t.groom.guideConstraints[rank];
            s.pinned.assign(points.size(), 0);
            for (std::uint32_t p = 2; p < points.size(); ++p) s.pinned[p] = GuideMaskBit(gc.pins, p) ? 1 : 0;
            if (std::none_of(s.pinned.begin(), s.pinned.end(), [](char p) { return p != 0; })) s.pinned.clear();
            t.tiePoint.push_back(gc.tie == HAIR_INVALID_INDEX ? -1 : RigTiePoint(gc, points.size(), 0u));
            t.strands.push_back(std::move(s));
        }
        t.slide.assign(t.strands.size(), 0.0f);
        return t;
    }

    // HairProjectFreeTies on the CPU: each free tie's members' tie points kept within its radius of their centroid, the corrections'
    // mean taken off, four Jacobi rounds (`apply` false: measures only). Returns the largest distance past a radius before the last round.
    float ProjectFreeTies(TieRig& t, bool apply)
    {
        float worst = 0.0f;
        for (std::uint32_t tie = 0; tie < t.groom.ties.size(); ++tie) {
            if (t.groom.ties[tie].attach != HAIR_TIE_ATTACH_FREE) continue;
            std::vector<std::pair<std::size_t, int>> members;
            for (std::size_t g = 0; g < t.strands.size(); ++g) {
                const HairGuideConstraint& gc = t.groom.guideConstraints[g];
                if (gc.tie == HAIR_INVALID_INDEX || tie < gc.tie) continue;
                const int p = RigTiePoint(gc, t.strands[g].x.size(), tie - gc.tie);
                if (p >= 0) members.push_back({ g, p });
            }
            if (members.empty()) continue;
            const float radius = t.groom.ties[tie].radius;
            for (int round = 0; round < 4; ++round) {
                Float3 centre{};
                for (const auto& [g, p] : members) centre = centre + t.strands[g].x[p] * (1.0f / static_cast<float>(members.size()));
                std::vector<Float3> move(members.size());
                Float3 mean{};
                for (std::size_t m = 0; m < members.size(); ++m) {
                    const Float3 d = t.strands[members[m].first].x[members[m].second] - centre;
                    const float l = Length(d);
                    if (round == 3 || !apply) worst = std::max(worst, l - radius);
                    if (l > radius) move[m] = d * (-(l - radius) / l);
                    mean = mean + move[m] * (1.0f / static_cast<float>(members.size()));
                }
                if (!apply) break;
                for (std::size_t m = 0; m < members.size(); ++m) {
                    Float3& x = t.strands[members[m].first].x[members[m].second];
                    x = x + move[m] - mean;
                }
            }
        }
        return worst;
    }

    struct RigRun {
        float containment = 0.0f;   // free ties: the largest distance of a member past its radius at a substep's end
        float strainMax = 0.0f;     // the largest substep-end strain
        float speedEnd = 0.0f;      // the fastest point at the end
        float reactionShare = 0.0f; // the first ties' clamps' vertical reaction over the tails' weight at the end (transform ties)
        float slideMax = 0.0f;
        float driftP95 = 0.0f;      // the free points' distance from the rigid pose at the end, p95
        bool finite = true;
    };

    int g_tieFinal = 0;
    // `frames` frames of 1/60 s in 8 substeps with the head at yaw(frame) degrees; `ties` false leaves the free ties out.
    template <class Yaw> RigRun RunRig(TieRig& t, int frames, Yaw yaw, bool ties = true, Float3 tipLoad = {})
    {
        RigRun r;
        const int substeps = 8;
        const float h = t.settings.substepSeconds;
        const FastSettings f;
        std::vector<RodSettings> settings(t.strands.size(), t.settings);
        for (std::size_t g = 0; g < t.strands.size(); ++g) {
            settings[g].margin += t.groom.guideConstraints[g].radius; // a bundle's rod
            settings[g].tipLoad = tipLoad;
        }
        HairQuat q0 = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, yaw(0) * static_cast<float>(kPi) / 180.0f);
        for (int frame = 1; frame <= frames; ++frame) {
            const HairQuat q1 = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, yaw(frame) * static_cast<float>(kPi) / 180.0f);
            for (int k = 1; k <= substeps; ++k) {
                const HairQuat q = HairQuatNlerp(q0, q1, static_cast<float>(k) / static_cast<float>(substeps));
                std::vector<rodcpu::SubstepStats> stats(t.strands.size());
                for (std::size_t g = 0; g < t.strands.size(); ++g) {
                    Strand& strand = t.strands[g];
                    rodcpu::Turn(strand, q);
                    const HairGuideConstraint& gc = t.groom.guideConstraints[g];
                    const bool sliding = gc.tie != HAIR_INVALID_INDEX && t.groom.ties[gc.tie].mode == HAIR_TIE_MODE_SLIDING && t.tiePoint[g] >= 0;
                    if (sliding) {
                        // The tie point's pin moved along the ring's axis (the shader's: added to its pose; HairTieTests.cpp's rod: to its rigid pose).
                        const Float3 shift = HairQuatRotate(q, t.groom.ties[gc.tie].axis) * t.slide[g];
                        if (t.fast) {
                            strand.pinShift.assign(strand.x.size(), Float3{});
                            strand.pinShift[static_cast<std::size_t>(t.tiePoint[g])] = shift;
                        } else {
                            strand.rigid[t.tiePoint[g]] = strand.rigid[t.tiePoint[g]] + shift;
                        }
                    }
                    if (!t.give.empty() && t.give[g] != 0.0f) {
                        // Step S17i: the released tie point, moved along the axis by the slide it has left to give back.
                        const Float3 shift = HairQuatRotate(q, t.groom.ties[gc.tie].axis) * t.give[g];
                        if (t.fast) {
                            strand.pinShift.assign(strand.x.size(), Float3{});
                            strand.pinShift[static_cast<std::size_t>(t.givePoint[g])] = shift;
                        } else {
                            strand.rigid[t.givePoint[g]] = strand.rigid[t.givePoint[g]] + shift;
                        }
                    }
                    if (t.fast) SubstepStart(strand, settings[g], f);
                    else rodcpu::SubstepSolve(strand, settings[g], Float3{}, stats[g]);
                }
                for (int pass = 0; pass < 3; ++pass) {
                    if (ties) ProjectFreeTies(t, true);
                    for (std::size_t g = 0; g < t.strands.size(); ++g) {
                        if (t.fast) SubstepPass(t.strands[g], settings[g], f, pass);
                        else rodcpu::SubstepStretchPass(t.strands[g], settings[g], pass, stats[g]);
                    }
                }
                if (ties && g_tieFinal == 1) ProjectFreeTies(t, true); // (study: once more after the last stretch pass)
                for (std::size_t g = 0; g < t.strands.size(); ++g) {
                    Strand& strand = t.strands[g];
                    if (t.fast) r.strainMax = std::max(r.strainMax, SubstepEnd(strand, settings[g], f).strain);
                    else {
                        rodcpu::SubstepFinish(strand, settings[g], stats[g]);
                        r.strainMax = std::max(r.strainMax, stats[g].peakStrain);
                    }
                    if (!t.give.empty() && t.give[g] != 0.0f) {
                        t.give[g] = HairTieGiveBack(t.give[g], h * t.giveSpeed / HAIR_TIE_GIVE_BACK_SPEED); // (the study's speed)
                        if (t.give[g] == 0.0f) strand.pinned.clear();
                    }
                    // Sliding: the clamp's pull along the axis against the ring's grip (1D Coulomb, per unit mass over the substep), as the shader.
                    const HairGuideConstraint& gc = t.groom.guideConstraints[g];
                    const int tp = t.tiePoint[g];
                    if (gc.tie == HAIR_INVALID_INDEX || tp < 0 || t.groom.ties[gc.tie].mode != HAIR_TIE_MODE_SLIDING || strand.pinReaction.empty()) continue;
                    const HairTie& tie = t.groom.ties[gc.tie];
                    const float l = Length(strand.rest[tp + 1] - strand.rest[tp]);
                    const float grip = tie.grip / l * h * h;
                    const float along = Dot(rodcpu::ClampReaction(strand, tp), HairQuatRotate(q, tie.axis));
                    if (std::abs(along) > tie.staticFriction * grip) {
                        const float tail = static_cast<float>(std::max<std::size_t>(strand.x.size() - 1u - static_cast<std::size_t>(tp), 1u));
                        t.slide[g] = std::clamp(t.slide[g] + (std::abs(along) - tie.kineticFriction * grip) / tail * (along > 0.0f ? 1.0f : -1.0f), -l, l);
                    }
                    r.slideMax = std::max(r.slideMax, std::abs(t.slide[g]));
                }
                if (ties && g_tieFinal == 2) { // (study: once more at the substep's end)
                    ProjectFreeTies(t, true);
                    for (const Strand& strand : t.strands) r.strainMax = std::max(r.strainMax, FastMaxStrain(strand));
                }
                r.containment = std::max(r.containment, ProjectFreeTies(t, false));
            }
            q0 = q1;
        }
        float reaction = 0.0f, weight = 0.0f;
        std::vector<float> drift;
        for (std::size_t g = 0; g < t.strands.size(); ++g) {
            const Strand& strand = t.strands[g];
            for (const Float3& p : strand.x) r.finite = r.finite && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z);
            for (std::size_t j = 2; j < strand.x.size(); ++j) {
                r.speedEnd = std::max(r.speedEnd, Length(strand.x[j] - strand.previous[j]) / h);
                if (!rodcpu::Pinned(strand, static_cast<int>(j))) drift.push_back(Length(strand.x[j] - strand.rigid[j]));
            }
            const int tp = t.tiePoint[g];
            const HairGuideConstraint& gc = t.groom.guideConstraints[g];
            if (tp >= 2 && !strand.pinReaction.empty() && t.groom.ties[gc.tie].attach == HAIR_TIE_ATTACH_TRANSFORM) {
                reaction += rodcpu::ClampReaction(strand, tp).y;
                weight += static_cast<float>(strand.x.size() - 1u - static_cast<std::size_t>(tp)) * 9.81f * h * h;
            }
        }
        std::sort(drift.begin(), drift.end());
        r.driftP95 = drift.empty() ? 0.0f : drift[std::min(drift.size() - 1u, static_cast<std::size_t>(0.95 * static_cast<double>(drift.size())))];
        r.reactionShare = weight > 0.0f ? -reaction / weight : 0.0f;
        return r;
    }

    float TieShake(int frame) { return 40.0f * std::sin(2.0f * static_cast<float>(kPi) * 3.0f * std::min(frame, 45) / 60.0f); } // shake_hard

    // Study (HAIR_FAST_STUDY=5): the braid and the free ponytail after shake_hard, the fastest point every 15 frames, both solvers, ties on/off.
    void TieStudy()
    {
        for (int fast = 0; fast < 2; ++fast) {
            for (int variant = 0; variant < 3; ++variant) {
                g_tieFinal = variant;
                TieRig t = MakeTieRig(GeneratePonytail(TiePonytail(GroomTieMode::Locked, GroomTieAttach::Free)), fast != 0);
                const RigRun r = RunRig(t, 45 + 60, TieShake);
                std::printf("free %s, final projection %d: shake containment %.2f mm, strain max %.2f%%, end speed %.1f mm/s\n", fast ? "fast" : "rod", variant,
                    r.containment * 1000.0f, r.strainMax * 100.0f, r.speedEnd * 1000.0f);
            }
        }
        g_tieFinal = 0;
        if (std::getenv("HAIR_STUDY_SHORT")) return;
        for (int style = 0; style < 2; ++style) {
            for (int fast = 0; fast < 2; ++fast) {
                for (int ties = 2; ties >= 0; --ties) {
                    g_tieFinal = ties == 2 ? 1 : 0;
                    const GroomSource source = style == 0 ? GenerateBraid(TieBraid()) : GeneratePonytail(TiePonytail(GroomTieMode::Locked, GroomTieAttach::Free));
                    TieRig t = MakeTieRig(source, fast != 0);
                    if (std::getenv("HAIR_STUDY_TWIST")) t.settings.twistRatio *= static_cast<float>(std::atof(std::getenv("HAIR_STUDY_TWIST")));
                    std::printf("%s %s ties %d:", style == 0 ? "braid" : "free", fast ? "fast" : "rod", ties);
                    RunRig(t, 45, TieShake, ties != 0);
                    for (int k = 0; k < 8; ++k) {
                        const RigRun r = RunRig(t, 15, [](int) { return TieShake(45); }, ties != 0);
                        std::printf(" %.1f/%.2f", r.speedEnd * 1000.0f, r.containment * 1000.0f);
                    }
                    std::printf("\n");
                }
            }
        }
    }

    // Step S17i: a slid tie released. The sliding ponytail pulled along the ring's axis at `pull` g for 1 s (hair_ties.cs's heavy phase), 1.5 s
    // under gravity, then the tie released with the shape pull off: the fastest point of the tied guides over 0.5 s (the others fall with the
    // pull off). `giveSpeed` 0: the pins drop at once (S7-S17h); above 0: the tie point keeps its pins and goes back along the axis at that
    // speed, the pins dropping once its slide is 0 (the shader's HairTieGiveBack at HAIR_TIE_GIVE_BACK_SPEED).
    struct ReleaseRun {
        float slide = 0.0f, speedMax = 0.0f, speedFirst = 0.0f, strainMax = 0.0f, heldFrames = 0.0f;
    };
    ReleaseRun SlideRelease(bool fast, float giveSpeed, float pull = 6.0f)
    {
        TieRig t = MakeTieRig(GeneratePonytail(TiePonytail(GroomTieMode::Sliding, GroomTieAttach::Transform)), fast);
        const auto still = [](int) { return 0.0f; };
        RunRig(t, 30, still);
        const float norm = std::sqrt(1.09f);
        t.settings.gravity = Float3{ 0.0f, -0.3f / norm, 1.0f / norm } * (pull * 9.81f);
        ReleaseRun r;
        r.slide = RunRig(t, 60, still).slideMax;
        t.settings.gravity = Float3{ 0.0f, -9.81f, 0.0f };
        RunRig(t, 90, still);
        t.settings.shapeCompliance = 0.0f;
        t.give.assign(t.strands.size(), 0.0f);
        t.givePoint.assign(t.strands.size(), -1);
        t.giveSpeed = giveSpeed;
        std::vector<char> tied(t.strands.size(), 0);
        for (std::size_t g = 0; g < t.strands.size(); ++g) {
            tied[g] = t.tiePoint[g] >= 0 ? 1 : 0;
            if (giveSpeed > 0.0f && t.tiePoint[g] >= 2 && t.slide[g] != 0.0f) {
                t.give[g] = t.slide[g];
                t.givePoint[g] = t.tiePoint[g];
            } else {
                t.strands[g].pinned.clear();
            }
            t.strands[g].pinShift.clear();
            t.tiePoint[g] = -1;
            t.slide[g] = 0.0f;
        }
        for (int frame = 0; frame < 30; ++frame) {
            r.heldFrames += std::any_of(t.give.begin(), t.give.end(), [](float g) { return g != 0.0f; }) ? 1.0f : 0.0f;
            r.strainMax = std::max(r.strainMax, RunRig(t, 1, still).strainMax);
            float fastest = 0.0f;
            for (std::size_t g = 0; g < t.strands.size(); ++g) {
                const Strand& st = t.strands[g];
                for (std::size_t j = 2; j < st.x.size() && tied[g]; ++j) fastest = std::max(fastest, Length(st.x[j] - st.previous[j]) / t.settings.substepSeconds);
            }
            if (frame == 0) r.speedFirst = fastest;
            r.speedMax = std::max(r.speedMax, fastest);
        }
        return r;
    }

    // Study (HAIR_FAST_STUDY=6, step S17i): a slid tie's release on both solvers, let go at once and given back at a few speeds, against
    // a release with no slide (pulled by its weight only).
    void ReleaseStudy()
    {
        for (int fast = 0; fast < 2; ++fast) {
            const ReleaseRun none = SlideRelease(fast != 0, 0.0f, 1.0f);
            std::printf("%s, no slide: release speed first frame %.2f, max %.2f m/s\n", fast ? "fast" : "rod", none.speedFirst, none.speedMax);
            for (const float speed : { 0.0f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f }) {
                const ReleaseRun r = SlideRelease(fast != 0, speed);
                std::printf("%s, given back at %.2f m/s (0: at once): slide %.1f mm, release speed first frame %.2f, max %.2f m/s, strain max %.2f%%, "
                            "frames held %.0f\n", fast ? "fast" : "rod", speed, r.slide * 1000.0f, r.speedFirst, r.speedMax, r.strainMax * 100.0f, r.heldFrames);
            }
        }
    }

    // Locked, free and sliding ponytails and the braid (bundles with free ties) on both solvers: at rest (load share, drift from the
    // groomed shape: the sag-free rest fits hold the tied hair with the ties' constraints met at rest), under shake_hard (containment,
    // strain), a sliding tie under 0, 3 and 12 mN on each tip (it holds 8 mN), and a bundle rod's stiffness.
    void TestTies()
    {
        const auto still = [](int) { return 0.0f; };
        const char* names[2] = { "rod", "fast" };
        // Locked: at rest the tie carries the tail; under the shake its points stay in the ring (pins).
        RigRun locked[2], lockedShake[2];
        for (int fast = 0; fast < 2; ++fast) {
            TieRig t = MakeTieRig(GeneratePonytail(TiePonytail(GroomTieMode::Locked, GroomTieAttach::Transform)), fast != 0);
            locked[fast] = RunRig(t, 90, still);
            TieRig u = MakeTieRig(GeneratePonytail(TiePonytail(GroomTieMode::Locked, GroomTieAttach::Transform)), fast != 0);
            lockedShake[fast] = RunRig(u, 45 + 60, TieShake);
            std::printf("fast S17g: locked ponytail, %s: at rest load share %.3f, drift p95 %.3f mm, end speed %.1f mm/s; shake_hard strain max %.2f%%\n", names[fast],
                locked[fast].reactionShare, locked[fast].driftP95 * 1000.0f, locked[fast].speedEnd * 1000.0f, lockedShake[fast].strainMax * 100.0f);
            CHECK(locked[fast].finite && lockedShake[fast].finite);
        }
        CHECK(std::abs(locked[1].reactionShare - 1.0f) < 0.1f);
        CHECK(locked[1].driftP95 < 1.0e-3f);
        CHECK(lockedShake[1].strainMax <= HAIR_FAST_LENGTH_TOLERANCE + 1.0e-4f);
        // Free (no pins): its members' tie points within the radius of their centroid, against the same guides with the tie left out.
        RigRun freeRest[2], freeShake[2], freeNone[2];
        for (int fast = 0; fast < 2; ++fast) {
            const GroomSource source = GeneratePonytail(TiePonytail(GroomTieMode::Locked, GroomTieAttach::Free));
            TieRig a = MakeTieRig(source, fast != 0), b = MakeTieRig(source, fast != 0), c = MakeTieRig(source, fast != 0);
            freeRest[fast] = RunRig(a, 90, still);
            freeShake[fast] = RunRig(b, 45 + 60, TieShake);
            freeNone[fast] = RunRig(c, 45 + 60, TieShake, false);
            std::printf("fast S17g: free-tie ponytail, %s: at rest containment %.2f mm, drift p95 %.3f mm; shake_hard containment %.2f mm (without the tie %.2f mm), "
                        "strain max %.2f%%, end speed %.1f mm/s\n", names[fast], freeRest[fast].containment * 1000.0f, freeRest[fast].driftP95 * 1000.0f,
                freeShake[fast].containment * 1000.0f, freeNone[fast].containment * 1000.0f, freeShake[fast].strainMax * 100.0f, freeShake[fast].speedEnd * 1000.0f);
            CHECK(freeShake[fast].finite);
        }
        CHECK(freeShake[1].containment < 0.008f); // (the rod's: about 5 mm)
        CHECK(freeShake[1].containment < 0.5f * freeNone[1].containment);
        CHECK(freeRest[1].driftP95 < 1.0e-3f);
        CHECK(freeShake[1].strainMax <= HAIR_FAST_LENGTH_TOLERANCE + 1.0e-4f);
        // Sliding (grip 0.02 N a guide, mu_s 0.4: holds 8 mN): a pull on each guide's tip of 0, 3 mN (under it with the tail's weight) and 12 mN.
        const GroomPhysicalMaterial m;
        const float linear = m.fibreCount * m.fibreDensity * static_cast<float>(kPi) * m.fibreRadius * m.fibreRadius;
        float slides[2][3] = {};
        for (int fast = 0; fast < 2; ++fast) {
            for (int i = 0; i < 3; ++i) {
                const float pulls[3] = { 0.0f, 0.003f, 0.012f };
                TieRig t = MakeTieRig(GeneratePonytail(TiePonytail(GroomTieMode::Sliding, GroomTieAttach::Transform)), fast != 0);
                const float tipSegment = Length(t.strands[0].rest.back() - t.strands[0].rest[t.strands[0].rest.size() - 2u]);
                const RigRun r = RunRig(t, 60, still, true, Float3{ 0.0f, -pulls[i] / (linear * tipSegment), 0.0f });
                CHECK(r.finite);
                slides[fast][i] = r.slideMax;
            }
            std::printf("fast S17g: sliding tie (holds 8 mN), %s: slide in 1 s with no pull %.3f mm, 3 mN %.3f mm, 12 mN %.3f mm\n", names[fast], slides[fast][0] * 1000.0f,
                slides[fast][1] * 1000.0f, slides[fast][2] * 1000.0f);
        }
        CHECK(slides[1][0] < 2.0e-4f && slides[1][1] < 2.0e-4f);
        CHECK(slides[1][2] > 2.0e-3f);
        // Step S17i: released after a slide under 6 g, the tie gives the slide back first: the hair falls as fast as an unslid tie's.
        for (int fast = 0; fast < 2; ++fast) {
            const ReleaseRun unslid = SlideRelease(fast != 0, HAIR_TIE_GIVE_BACK_SPEED, 1.0f);
            const ReleaseRun slid = SlideRelease(fast != 0, HAIR_TIE_GIVE_BACK_SPEED);
            std::printf("fast S17i: sliding tie released, %s: after a %.1f mm slide %.2f m/s (no slide %.2f), strain max %.2f%%, held %.0f frames\n", names[fast],
                slid.slide * 1000.0f, slid.speedMax, unslid.speedMax, slid.strainMax * 100.0f, slid.heldFrames);
            CHECK(slid.slide > 0.02f && slid.speedMax < 1.25f * unslid.speedMax && slid.heldFrames <= 6.0f);
        }
        // The braid: three bundle rods (stiffness N_b^(b_b - 1) / N^(b - 1), margin plus their radius) tied at the nape and by free ties along them.
        RigRun braidRest[2], braidShake[2];
        for (int fast = 0; fast < 2; ++fast) {
            TieRig a = MakeTieRig(GenerateBraid(TieBraid()), fast != 0), b = MakeTieRig(GenerateBraid(TieBraid()), fast != 0);
            braidRest[fast] = RunRig(a, 90, still);
            braidShake[fast] = RunRig(b, 45 + 60, TieShake);
            std::printf("fast S17g: braid, %s: at rest load share %.3f, drift p95 %.3f mm, containment %.2f mm; shake_hard containment %.2f mm, strain max %.2f%%, "
                        "end speed %.1f mm/s\n", names[fast], braidRest[fast].reactionShare, braidRest[fast].driftP95 * 1000.0f, braidRest[fast].containment * 1000.0f,
                braidShake[fast].containment * 1000.0f, braidShake[fast].strainMax * 100.0f, braidShake[fast].speedEnd * 1000.0f);
            CHECK(braidShake[fast].finite);
        }
        CHECK(braidShake[1].containment < 0.004f);
        CHECK(braidRest[1].driftP95 < 1.0e-3f);
        CHECK(braidShake[1].strainMax <= HAIR_FAST_LENGTH_TOLERANCE + 1.0e-4f);
        // A bundle rod's bend: the uniform-load cantilever (16 segments, the default material) with every row at the braid's bundle stiffness,
        // its deflection over the plain fibre's, fast and rod (the same 1 / stiffness for both).
        const float bundle = MakeTieRig(GenerateBraid(TieBraid()), true).groom.bundles[0].stiffness;
        const double material = RodCompliancesOf(GroomPhysicalMaterial{}).bendCompliance * 1.0e8;
        double ratio[2] = {};
        for (int fast = 0; fast < 2; ++fast) {
            g_cantileverStiffness = bundle;
            const Deflection stiff = FastDeflection(16, FastSettings{}, fast == 0, 4, material);
            g_cantileverStiffness = 1.0f;
            const Deflection plain = FastDeflection(16, FastSettings{}, fast == 0, 4, material);
            ratio[fast] = stiff.ratio / plain.ratio;
        }
        std::printf("fast S17g: bundle rod (stiffness x%.2f): cantilever deflection over the plain fibre's: rod %.4f, fast %.4f (1 / stiffness %.4f)\n", bundle,
            ratio[0], ratio[1], 1.0 / bundle);
        CHECK(std::abs(ratio[1] / ratio[0] - 1.0) < 0.02);
    }

} // namespace

int RunHairFastTests()
{
    g_failures = 0;
    if (std::getenv("HAIR_FAST_STUDY") != nullptr) {
        const int study = std::atoi(std::getenv("HAIR_FAST_STUDY"));
        if (study == 3) {
            ResolutionStudy();
            return g_failures;
        }
        if (study == 4) {
            RestFitStudy();
            return g_failures;
        }
        if (study == 5) {
            TieStudy();
            return g_failures;
        }
        if (study == 6) {
            ReleaseStudy();
            return g_failures;
        }

        if (study != 2) CalibrationStudy();
        StretchStudy();
        return g_failures;
    }
    TestDeflection();
    TestStretchBound();
    TestRest();
    TestSlope();
    TestDrape();
    TestRestFit();
    TestWind();
    TestTies();
    return g_failures;
}
