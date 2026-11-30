// Tests of the rod solver: its rest state (HairRod.h) and a CPU version of its substep (HairRodCpu.h: the same steps in
// the same order as hairRod.hlsli and hairSimulate.hlsl with the rows, frames and block arithmetic of HairRodShared.h, the
// text the shader compiles). The head is a sphere collider about the origin and turns about it (the shake); the air is still or a
// gusting wind. Run from HairCoreTests.cpp's main() (HAIR_ROD_ONLY=1 runs these alone). The numbers it prints are the
// ones docs/hair.md quotes. HAIR_ROD_SHAKE=0|1|2 runs one reproduction (rest, hard shake, gusts) and prints it, with
// HAIR_ROD_BEND, HAIR_ROD_TWIST (GJ / EI), HAIR_ROD_SHAPE (shape pull at the tip), HAIR_ROD_NO_CONTACT (colliders only
// projected after the solve) and HAIR_ROD_NO_HEAD overriding the defaults.

#include "Hair/GroomBuilder.h"
#include "Hair/HairRod.h"
#include "Hair/HairRodShared.h"
#include "Hair/ProceduralGroom.h"
#include "HairCosseratCpu.h"
#include "HairRodCpu.h"

#include <algorithm>
#include <cmath>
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

    float EnvFloat(const char* name, float fallback)
    {
        const char* value = std::getenv(name);
        return value != nullptr ? static_cast<float>(std::atof(value)) : fallback;
    }

    // The head's radius: the stress grooms'; HAIR_ROD_GROOM=sim runs hair_sim.cs's groom on its 0.5 m sphere instead.
    float kHeadRadius = 0.09f;
    bool g_neck = true;

    // HAIR_COS_SHAKE=0|1|2 runs the rest, shake or gust reproduction under the cosserat solver (HairCosseratCpu.h), with
    // HAIR_COS_SUBSTEPS substeps of 1/60 s (a multiple of 4) and the physics tests' other HAIR_COS_* settings.
    bool g_cosseratRun = false;
    int g_cosseratSubsteps = 1; // per rod substep of 1/240 s
    CosseratSettings g_cosserat;

    RodSettings DefaultSettings()
    {
        RodSettings s;
        s.bendCompliance = EnvFloat("HAIR_ROD_BEND", s.bendCompliance);
        s.twistRatio = EnvFloat("HAIR_ROD_TWIST", s.twistRatio);
        s.shapeCompliance = EnvFloat("HAIR_ROD_SHAPE", s.shapeCompliance);
        s.contactSolve = std::getenv("HAIR_ROD_NO_CONTACT") == nullptr;
        s.head = std::getenv("HAIR_ROD_NO_HEAD") == nullptr;
        s.restForces = std::getenv("HAIR_ROD_PLAIN") == nullptr;
        s.headRadius = kHeadRadius;
        s.neck = g_neck;
        // Diagnostics: stage 2's bilateral contact, friction coefficients, frames not carried, the frames' Newton steps.
        s.unilateral = std::getenv("HAIR_ROD_BILATERAL") == nullptr;
        s.staticFriction = EnvFloat("HAIR_ROD_MU_STATIC", s.staticFriction);
        s.kineticFriction = std::min(EnvFloat("HAIR_ROD_MU_KINETIC", s.kineticFriction), s.staticFriction);
        s.carryFrames = std::getenv("HAIR_ROD_NO_CARRY") == nullptr;
        s.twistIterations = static_cast<int>(EnvFloat("HAIR_ROD_TWIST_STEPS", static_cast<float>(s.twistIterations)));
        return s;
    }

    std::vector<Strand> GuidesOf(const ProceduralGroomSettings& groomSettings, std::uint32_t maxVertexLevel, std::uint32_t guides)
    {
        GroomBuildSettings build;
        // Guides at their strands' resolution, as these tests were written (the builder's defaults resample them since step S5).
        build.guideSegmentsPerTurn = 0.0f;
        build.guideBindShapeWeight = 0.0f;
        build.maxVertexLevel = maxVertexLevel;
        build.minVertexLevel = maxVertexLevel;
        build.maxGuideCount = guides;
        BuiltGroom groom;
        std::string error;
        const bool built = BuildGroom(GenerateGroomOnSphereCap(groomSettings), nullptr, build, groom, &error);
        CHECK(built);
        // The runtime's default rest state since step S4e (HairRuntime's load): the inverse without colliders, stiffened to
        // its bounds (these grooms are in metres). HAIR_ROD_REST_WALK=1 keeps the plain walk.
        if (std::getenv("HAIR_ROD_REST_WALK") == nullptr) {
            RodInverseSettings inverse;
            inverse.stiffenToBounds = true;
            inverse.compliances = RodCompliancesOf(groom.material);
            ApplyRodInverse(groom, {}, inverse, nullptr);
        }
        std::vector<Strand> strands;
        std::size_t row = 0u;
        for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
            const std::uint32_t strandIndex = groom.guideStrandIndices[rank];
            const std::vector<Float3> guideRest = GuideRestPoints(groom, rank); // step S4f: the guide's own rest points
            const std::uint32_t count = static_cast<std::uint32_t>(guideRest.size());
            Strand strand;
            for (std::uint32_t i = 0; i < count; ++i) strand.rest.push_back(guideRest[i]);
            strand.rod = UnpackRodRest(std::span<const HairGuideRodRest>(groom.guideRodRest).subspan(row, count));
            for (std::uint32_t i = 0; i < count; ++i) strand.stiffness.push_back(groom.guideRodRest[row + i].stiffness > 0.0f ? groom.guideRodRest[row + i].stiffness : 1.0f);
            strand.normal = groom.rootBindings[strandIndex].restNormal;
            row += count;
            strand.x = strand.previous = strand.rigid = strand.rest;
            strand.frames.assign(count - 1, HairQuatIdentity());
            ResetFrames(strand);
            strands.push_back(std::move(strand));
        }
        CHECK(row == groom.guideRodRest.size());
        return strands;
    }

    ProceduralGroomSettings StressGroom(ProceduralHairStyle style, std::uint32_t points, float amplitude, float count, std::uint32_t seed)
    {
        // hair_stress.cs's grooms, in metres.
        ProceduralGroomSettings s;
        s.strandCount = 600u;
        s.pointsPerStrand = points;
        s.style = style;
        s.seed = seed;
        s.strandLength = 0.25f;
        s.waveAmplitude = amplitude;
        s.waveCount = count;
        s.droop = 6.0f;
        s.capRadius = kHeadRadius;
        return s;
    }

    HairQuat Yaw(float angle) { return HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, angle); }

    float Stretch(const Strand& strand)
    {
        float worst = 0.0f;
        for (std::size_t j = 2; j < strand.x.size(); ++j)
            worst = std::max(worst, std::abs(Length(strand.x[j] - strand.x[j - 1]) / Length(strand.rest[j] - strand.rest[j - 1]) - 1.0f));
        return worst;
    }

    float Deviation(const Strand& strand)
    {
        double sum = 0.0;
        for (std::size_t j = 2; j < strand.x.size(); ++j) sum += Length(strand.x[j] - strand.rigid[j]);
        return static_cast<float>(sum / static_cast<double>(strand.x.size() - 2));
    }

    float FastestPoint(const Strand& strand, float h)
    {
        float fastest = 0.0f;
        for (std::size_t j = 2; j < strand.x.size(); ++j) fastest = std::max(fastest, Length(strand.x[j] - strand.previous[j]) / h);
        return fastest;
    }

    // Frames: unit, and adapted to their segments.
    float FrameError(const Strand& strand)
    {
        float worst = 0.0f;
        for (std::size_t k = 0; k + 1 < strand.x.size(); ++k) {
            const HairQuat q = strand.frames[k];
            worst = std::max(worst, std::abs(Dot(q.v, q.v) + q.w * q.w - 1.0f));
            const Float3 direction = HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal);
            worst = std::max(worst, Length(HairQuatRotate(q, RestDirection(strand, static_cast<int>(k))) - direction));
        }
        return worst;
    }

    // The twist row's gradient (the holonomy) against finite differences of the twist it measures: frames held at
    // their substep-start values and carried by time-parallel transport to where the points are. Returns the largest
    // error over the largest gradient entry.
    float TwistGradientCheck(const Strand& strand, const RodSettings& s)
    {
        float worst = 0.0f, largest = 0.0f;
        const int n = static_cast<int>(strand.x.size());
        for (int i = 3; i < n; i += 5) {
            const HairRodRows rows = Rows(strand, i, s);
            for (int which = 0; which < 3; ++which) {
                const Float3 analytic = which == 0 ? rows.own.r3 : (which == 1 ? rows.parent.r3 : rows.grand.r3);
                for (int c = 0; c < 3; ++c) {
                    Strand plus = strand, minus = strand;
                    const float e = 1.0e-5f;
                    Float3 d{};
                    (c == 0 ? d.x : (c == 1 ? d.y : d.z)) = e;
                    plus.x[i - which] = plus.x[i - which] + d;
                    minus.x[i - which] = minus.x[i - which] - d;
                    const float numeric = (Rows(plus, i, s).value.w - Rows(minus, i, s).value.w) / (2.0f * e);
                    const float exact = c == 0 ? analytic.x : (c == 1 ? analytic.y : analytic.z);
                    worst = std::max(worst, std::abs(numeric - exact));
                    largest = std::max(largest, std::abs(exact));
                }
            }
        }
        return worst / std::max(largest, 1.0e-12f);
    }

    // The quasistatic twist is the minimizer of the elastic energy over the frames' turns about their segments, the
    // points held: E = sum (twist_k - rest twist_k)^2 / (2 alpha_t,k) + sum |bend values across the goal|^2 / (2 alpha_b).
    // UpdateFrames is one Newton step of it, so a few with the points still must leave dE/dturn at about 0. Returns the
    // largest dE/dturn_k after them over the largest before (frames parallel transported, no twist).
    float TwistMinimizerCheck(Strand strand, const RodSettings& s)
    {
        const int n = static_cast<int>(strand.x.size());
        const float scale = ForceScale(s);
        const auto energy = [&](const std::vector<HairQuat>& frames) {
            double e = 0.0;
            for (int k = 1; k + 1 < n; ++k) {
                const Float3 d = HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal);
                if (k + 2 < n) {
                    const int i = k + 2;
                    const float compliance = BendCompliance(strand, i, s);
                    const Float3 goal = HairQuatRotate(frames[k], strand.rest[i] - strand.rest[i - 1] + RestShift(strand, i, s));
                    // The arc bend energy l^2 theta^2 / (2 alpha) (HairMakeBendRowFold; the solve's only bend rows since step S4e).
                    const Float3 segment = strand.x[i] - strand.x[i - 1];
                    const Float3 across = HairSfNormalize(goal, d);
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
        const auto gradient = [&]() {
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
        const float before = gradient();
        float turn = 1.0f;
        for (int iteration = 0; iteration < 8; ++iteration) {
            turn = UpdateFrames(strand, s, turn < HAIR_ROD_TWIST_EXACT_BELOW);
            if (std::getenv("HAIR_ROD_TWIST_DEBUG")) std::cout << "  step " << iteration << ": largest turn " << turn << ", slope " << gradient() / before << "\n";
        }
        return gradient() / std::max(before, 1.0e-12f);
    }

    struct MotionResult {
        float stretchMax = 0.0f;
        float deviationPeak = 0.0f; // peak over time of the mean over guides
        float restSpeed = 0.0f;     // fastest point at the end
        float styleLoss = 0.0f;     // mean distance from the rigid pose at the end
        int blownUp = 0;            // guides past 10% stretch
    };

    // mode 0: at rest; 1: hair_stress.cs's shake_hard yaw (40 degrees at 3 Hz for 2.25 cycles, held at a swing's end);
    // 2: wind_gust's wind across the head (12 m/s gusting by 60% at 1 Hz for 2 s); then still to `seconds`.
    MotionResult Run(std::vector<Strand> strands, const RodSettings& s, int mode, float seconds)
    {
        MotionResult result;
        const float h = s.substepSeconds;
        const int steps = static_cast<int>(seconds / h);
        std::vector<float> deviation(static_cast<std::size_t>(steps), 0.0f);
        for (Strand& strand : strands) {
            float strandStretch = 0.0f;
            for (int step = 0; step < steps; ++step) {
                const float t = static_cast<float>(step + 1) * h;
                const float yaw = mode == 1 ? 0.698f * std::sin(6.2832f * 3.0f * std::min(t, 0.75f)) : 0.0f;
                Turn(strand, Yaw(yaw));
                Float3 air{};
                if (mode == 2 && t < 2.0f) air.x = 12.0f * (1.0f + 0.6f * std::sin(6.2832f * t));
                if (g_cosseratRun) {
                    // The cosserat solver's substeps within the rod's (g_cosseratSubsteps of them), the head turned at each.
                    RodSettings c = s;
                    c.substepSeconds = h / static_cast<float>(g_cosseratSubsteps);
                    for (int sub = 0; sub < g_cosseratSubsteps; ++sub) {
                        const float ts = static_cast<float>(step) * h + static_cast<float>(sub + 1) * c.substepSeconds;
                        Turn(strand, Yaw(mode == 1 ? 0.698f * std::sin(6.2832f * 3.0f * std::min(ts, 0.75f)) : 0.0f));
                        CosseratSubstep(strand, c, g_cosserat, air);
                    }
                } else {
                    Substep(strand, s, air);
                }
                const float stretchNow = Stretch(strand);
                strandStretch = std::max(strandStretch, stretchNow);
                deviation[static_cast<std::size_t>(step)] += Deviation(strand) / static_cast<float>(strands.size());
            }
            result.stretchMax = std::max(result.stretchMax, strandStretch);
            result.blownUp += strandStretch > 0.1f ? 1 : 0;
            result.restSpeed = std::max(result.restSpeed, FastestPoint(strand, h));
            result.styleLoss += Deviation(strand) / static_cast<float>(strands.size());
        }
        for (float d : deviation) result.deviationPeak = std::max(result.deviationPeak, d);
        return result;
    }

    void Print(const char* name, const char* what, const MotionResult& r)
    {
        std::cout << (g_cosseratRun ? "cosserat: " : "rod: ") << name << ", " << what << ": stretch max " << r.stretchMax * 100.0f << "% (" << r.blownUp
                  << " guides over 10%), deviation peak " << r.deviationPeak * 1000.0f << " mm, at the end: mean from the rigid pose "
                  << r.styleLoss * 1000.0f << " mm, fastest point " << r.restSpeed * 1000.0f << " mm/s" << std::endl;
    }

    void TestGroom(const char* name, const ProceduralGroomSettings& groomSettings, std::uint32_t maxVertexLevel)
    {
        const std::vector<Strand> strands = GuidesOf(groomSettings, maxVertexLevel, 64u);
        const RodSettings settings = DefaultSettings();

        {
            // How far the rest state moves the rest shape: the largest bend shift over its segment, and rest twist.
            float shift = 0.0f, twist = 0.0f;
            for (const Strand& strand : strands) {
                for (int i = 2; i < static_cast<int>(strand.rest.size()); ++i) {
                    shift = std::max(shift, Length(strand.rod.bend[i]) * BendCompliance(strand, i, settings) * ForceScale(settings) / SegmentLength(strand, i - 1));
                    twist = std::max(twist, std::abs(TwistCompliance(strand, i - 1, settings) * strand.rod.twists[i] * ForceScale(settings)));
                    twist = std::max(twist, std::abs(RestTwist(strand, i - 1, settings)));
                }
            }
            std::cout << "rod: " << name << ": largest rest shift " << shift * 100.0f << "% of its segment, largest rest twist " << twist << " rad" << std::endl;
        }
        if (const char* shake = std::getenv(g_cosseratRun ? "HAIR_COS_SHAKE" : "HAIR_ROD_SHAKE")) {
            const int mode = std::atoi(shake);
            Print(name, mode == 1 ? "shake_hard, 3 s" : (mode == 2 ? "wind_gust, 4 s" : "rest, 2 s"),
                Run(strands, settings, mode, EnvFloat("HAIR_REPRO_SECONDS", mode == 0 ? 2.0f : (mode == 1 ? 3.0f : 4.0f))));
            return;
        }

        // The rest state: what the statics leave unbalanced at the groomed shape, then two seconds at rest from it.
        RodRestResidual residual;
        float frameError = 0.0f;
        for (const Strand& strand : strands) {
            const RodRestResidual r = RodRestResidualAt(strand.rest, settings.gravity, strand.normal, strand.rod);
            residual.force = std::max(residual.force, r.force);
            residual.torque = std::max(residual.torque, r.torque);
            frameError = std::max(frameError, FrameError(strand));
        }
        std::cout << "rod: " << name << ", " << strands.size() << " guides of " << strands.front().rest.size() << " points: force left at the groomed shape "
                  << residual.force << " m/s^2, torque on a frame " << residual.torque << std::endl;
        // The walk's linear balance at the groomed shape (RodRestResidualAt); since step S4e the rest state is the inverse's
        // balance of the arc rows, which this measures to second order in the rest moves (curly hair's 13% moves: 1.3e-3 g).
        // The run at rest below is the solver's own check.
        CHECK(residual.force < 2.0e-3f * 9.81f);
        CHECK(residual.torque < 1.0e-3f);
        CHECK(frameError < 1.0e-4f);
        const MotionResult rest = Run(strands, settings, 0, 2.0f);
        Print(name, "2 s at rest", rest);
        CHECK(rest.styleLoss < 0.5e-3f);
        CHECK(rest.stretchMax < 1.0e-3f);
        CHECK(rest.restSpeed < 0.01f);
        RodSettings plain = settings;
        plain.restForces = false;
        Print(name, "2 s at rest, plain rest state", Run(strands, plain, 0, 2.0f));

        // Frames and twist on a strand pulled out of shape: the frames stay unit and adapted, the twist row's gradient
        // is the holonomy's, and the twist step is the energy's minimizer over the frames' turns.
        Strand pulled = strands[3];
        for (std::size_t j = 2; j < pulled.x.size(); ++j) {
            const float u = static_cast<float>(j) / static_cast<float>(pulled.x.size() - 1);
            pulled.x[j] = pulled.x[j] + Float3{ 0.03f * u * u, -0.02f * u, 0.01f * std::sin(9.0f * u) };
        }
        for (int pass = 0; pass < 8; ++pass) StretchSolve(pulled); // segments back to their rest lengths, as in the solver
        ResetFrames(pulled);
        const float gradientError = TwistGradientCheck(pulled, settings);
        const float minimizer = TwistMinimizerCheck(pulled, settings);
        std::cout << "rod: " << name << ": frames off unit or off their segments by up to " << std::max(frameError, FrameError(pulled))
                  << "; twist row against finite differences " << gradientError * 100.0f
                  << "% of its largest entry; energy gradient over the frames' turns after the twist step " << minimizer * 100.0f << "% of its value before"
                  << std::endl;
        CHECK(FrameError(pulled) < 1.0e-4f);
        CHECK(gradientError < 0.02f);
        CHECK(minimizer < 0.02f);

        // The shake reproduction: it must stay bounded.
        const MotionResult shake = Run(strands, settings, 1, 3.0f);
        Print(name, "shake_hard, 3 s", shake);
        CHECK(shake.stretchMax < 0.05f);
        CHECK(shake.blownUp == 0);
    }

} // namespace

namespace {

    // Local stiffening (step S4a, RodStiffening): a hanging strand needs none; an upright 25 cm strand of one real fibre
    // (N 1, b 1) needs q L^3 / (8 EI) at its foot (W = q L, h = L / 2: 17.8), less up the strand, 1 at the top; the
    // safety factor scales it; and the twist bonding exponent changes GJ / EI by N^(b_t - b).
    void TestStiffening()
    {
        GroomPhysicalMaterial fibre;
        fibre.fibreCount = 1.0f;
        fibre.bondingExponent = 1.0f;
        std::vector<Float3> up, down;
        for (int i = 0; i <= 25; ++i) {
            up.push_back(Float3{ 0.0f, 0.01f * static_cast<float>(i), 0.0f });
            down.push_back(Float3{ 0.0f, -0.01f * static_cast<float>(i), 0.0f });
        }
        const std::vector<float> hanging = RodStiffening(down, fibre, 1.0f, 1.0f);
        CHECK(std::all_of(hanging.begin(), hanging.end(), [](float f) { return f == 1.0f; }));
        const std::vector<float> upright = RodStiffening(up, fibre, 1.0f, 1.0f);
        const double q = GuideLinearDensity(fibre) * kRodBuildGravity, L = 0.24; // the strand beyond joint 1
        const double expected = q * L * L * L / (8.0 * GuideBendStiffness(fibre));
        std::cout << "stiffening: upright 25 cm fibre, factor at the foot " << upright[2] << " (expected " << expected << "), mid " << upright[13]
                  << ", top " << upright.back() << "\n";
        CHECK(std::abs(upright[2] - expected) < 0.02 * expected);
        CHECK(upright[13] < upright[2] && upright[13] > 1.0f);
        const std::vector<float> doubled = RodStiffening(up, fibre, 1.0f, 2.0f);
        CHECK(std::abs(doubled[2] - 2.0f * upright[2]) < 1.0e-3f * upright[2]);
        GroomPhysicalMaterial loose; // the defaults with twist bonded as loose fibres
        loose.twistBondingExponent = 1.0f;
        const float ratio = RodCompliancesOf(loose).twistRatio / RodCompliancesOf(GroomPhysicalMaterial{}).twistRatio;
        CHECK(std::abs(ratio - std::pow(100.0f, 1.0f - loose.bondingExponent)) < 1.0e-3f * ratio);
        CHECK(ClampPhysicalMaterial(GroomPhysicalMaterial{}).twistBondingExponent == 0.0f);
    }

} // namespace

int RunHairRodTests()
{
    TestStiffening();
    if (std::getenv("HAIR_COS_SHAKE")) {
        g_cosseratRun = true;
        if (const char* v = std::getenv("HAIR_COS_ITERATIONS")) g_cosserat.iterations = std::atoi(v);
        if (const char* v = std::getenv("HAIR_COS_RATIO")) g_cosserat.stretchRatio = static_cast<float>(std::atof(v));
        if (const char* v = std::getenv("HAIR_COS_STRETCH")) g_cosserat.stretchPasses = std::atoi(v);
        if (const char* v = std::getenv("HAIR_COS_EXACT")) g_cosserat.exactSteps = std::atoi(v);
        if (const char* v = std::getenv("HAIR_COS_ADAPTIVE")) g_cosserat.adaptiveStart = std::atoi(v) != 0;
        if (const char* v = std::getenv("HAIR_COS_FUSED")) g_cosserat.fused = std::atoi(v) != 0;
        if (const char* v = std::getenv("HAIR_COS_SUBSTEPS")) g_cosseratSubsteps = std::max(std::atoi(v) / 4, 1);
    }
    if (const char* groom = std::getenv("HAIR_ROD_GROOM"); groom != nullptr && std::string(groom) == "sim") {
        // hair_sim.cs's groom: 0.9 m wavy strands of 33 points on a 0.5 m sphere.
        kHeadRadius = 0.5f;
        g_neck = false;
        ProceduralGroomSettings s = StressGroom(ProceduralHairStyle::Wavy, 33u, 0.012f, 5.0f, 5u);
        s.strandLength = 0.9f;
        TestGroom("hair_sim", s, 5u);
        return g_failures;
    }
    TestGroom("straight", StressGroom(ProceduralHairStyle::Straight, 33u, 0.0f, 0.0f, 11u), 5u);
    TestGroom("wavy", StressGroom(ProceduralHairStyle::Wavy, 33u, 0.006f, 5.0f, 12u), 5u);
    TestGroom("curly", StressGroom(ProceduralHairStyle::Curly, 65u, 0.005f, 8.0f, 13u), 6u);
    return g_failures;
}
