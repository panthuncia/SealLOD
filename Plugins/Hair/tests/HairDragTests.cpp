// Stage 4 M0 (docs/hair.md, "Physical drag and media (M0)"): physical aerodynamic drag on the CPU rod (HairRodCpu.h,
// HairDragShared.h), against theory. Run from HairCoreTests.cpp's main() (HAIR_DRAG_ONLY=1 runs these alone; HAIR_DRAG_VERBOSE=1
// prints the tables docs/hair.md quotes).
//
//   1. The correlation: Lamb's and White's drag coefficients where each holds, continuous and monotone between them.
//   2. Terminal velocity: a point falling broadside and end-on, in air and in water, at substeps from 1/240 s to 1/15 s,
//      against the force balance solved in double precision; and a whole free strand falling broadside, whose root is
//      moved at a speed near the terminal one: the speed at which the strand stays straight is its terminal velocity.
//   3. Static deflection of a cantilever in a steady wind across it (no gravity), against q L^4 / (8 EI), in Lamb's and
//      White's ranges, at three resolutions.
//   4. Invariance: the drag per unit mass does not depend on the fibres a guide stands for (so not on the guide count or
//      the simulation level); resolution as in 3.
//   5. Air against water: a 25 cm strand hanging from a root on a head of 9 cm radius that turns 90 degrees in 0.15 s:
//      the tip's largest distance from its rigid pose and the time until it settles, with the old rate (3/s), physical air,
//      water, and water with added mass; with the shape pull and without it.
//   6. Stability: water with one substep a frame (1/60 s and 1/15 s): stays finite, settles, and is near the 16-substep run.
//   7. Stage 4 M2 (docs/hair.md, "Local airflow (M2)"): the local air field's exchange with the hair in a cell
//      (HairAirExchangeShare): momentum-conserving, no overshoot for any rate and mass ratio, the mass-weighted mean in the
//      limit, and converging to the coupled pair's exact decay when the step is split; the far field's faces.
//   8. Step S10a, the drag's exposure (HairDragCoefficients::exposure, GroomDragExposure): it scales the drag rates exactly and
//      nothing else; a fibre alone is fully exposed, a row of touching fibres seen along the row is not; the groom's measure
//      does not depend on its guide count, and its guides' exposures average to it.

#include "Hair/GroomBuilder.h"
#include "Hair/HairAirShared.h"
#include "Hair/ProceduralGroom.h"
#include "Hair/HairDragShared.h"
#include "Hair/HairRod.h"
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
    bool g_verbose = false;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::cerr << __FILE__ << "(" << __LINE__ << "): check failed: " #condition "\n"; \
            ++g_failures; \
        } \
    } while (false)

    constexpr double kPi = 3.14159265358979323846;

    // Double-precision references, written independently of HairDragShared.h.
    double LambCd(double re) { return 8.0 * kPi / (re * (2.002 - std::log(re))); }
    double WhiteCd(double re) { return 1.0 + 10.0 * std::pow(re, -2.0 / 3.0); }

    // The terminal speed v at which rate(v) v = g, by bisection (rate per unit mass, 1/s).
    template<class Rate>
    double Terminal(double g, Rate rate)
    {
        double lo = 0.0, hi = 100.0;
        for (int k = 0; k < 200; ++k) {
            const double mid = 0.5 * (lo + hi);
            (rate(mid) * mid < g ? lo : hi) = mid;
        }
        return 0.5 * (lo + hi);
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
        ResetFrames(strand);
        return strand;
    }

    RodSettings Bare(const HairMedium& medium)
    {
        RodSettings s;
        s.head = false;
        s.neck = false;
        s.shapeCompliance = 0.0f;
        s.restForces = false;
        s.physicalDrag = true;
        s.drag = DragCoefficientsOf(GroomPhysicalMaterial{}, medium);
        return s;
    }

    bool Finite(const Strand& strand)
    {
        for (const Float3& p : strand.x)
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
        return true;
    }

    // ---------------------------------------------------------------------------------------------------------------
    // 1. The correlation.
    void TestCorrelation()
    {
        if (g_verbose) std::printf("M0 correlation: Re, C_D (code), Lamb, White\n");
        for (double re : { 0.01, 0.1, 0.5, 1.0, 2.0, 10.0, 100.0, 1000.0 }) {
            const double cd = 2.0 * HairDragCrossFactor(static_cast<float>(re)) / re;
            if (g_verbose) std::printf("  %8.3g  %8.4g  %8.4g  %8.4g\n", re, cd, re <= 2.0 ? LambCd(re) : 0.0, re >= 0.5 ? WhiteCd(re) : 0.0);
            if (re <= 0.5) CHECK(std::abs(cd / LambCd(re) - 1.0) < 1e-4);
            if (re >= 2.0) CHECK(std::abs(cd / WhiteCd(re) - 1.0) < 1e-4);
        }
        // Continuous and monotone (F / (mu w) grows with Re) on a fine grid in ln Re, and the linear part never above the whole.
        float previous = HairDragCrossFactor(1.0e-3f);
        float worstJump = 1.0f;
        for (int k = 1; k <= 2000; ++k) {
            const float re = static_cast<float>(1.0e-3 * std::pow(1.0e7, k / 2000.0));
            const float f = HairDragCrossFactor(re);
            CHECK(f >= previous * (1.0f - 1.0e-6f));
            CHECK(HairDragLinearFactor(re) <= f * (1.0f + 1.0e-6f));
            worstJump = std::max(worstJump, f / previous);
            previous = f;
        }
        CHECK(worstJump < 1.02f);
        if (g_verbose) std::printf("  largest step between neighbouring samples (x1.0081 in Re): x%.5f\n", worstJump);
    }

    // ---------------------------------------------------------------------------------------------------------------
    // 2. Terminal velocity.
    void TestTerminalPoint()
    {
        if (g_verbose) std::printf("M0 terminal velocity of a point (m/s): medium, direction, analytic, then the code at h = 1/240, 1/60, 1/15 s\n");
        const GroomPhysicalMaterial material;
        for (int water = 0; water < 2; ++water) {
            const HairMedium medium = water ? kHairMediumWater : kHairMediumAir;
            const HairDragCoefficients c = DragCoefficientsOf(material, medium);
            const double g = 9.81 * (1.0 - c.buoyancy);
            for (int endOn = 0; endOn < 2; ++endOn) {
                const double analytic = Terminal(g, [&](double v) {
                    const double re = std::max(v * c.reynoldsPerSpeed, 1e-3);
                    // The blend between the two (smoothstep in ln Re from 0.5 to 2), written again here.
                    const double t = std::clamp((std::log(re) - std::log(0.5)) / (std::log(2.0) - std::log(0.5)), 0.0, 1.0);
                    const double white = t * t * (3.0 - 2.0 * t);
                    const double lamb = 4.0 * kPi / (2.002 - std::log(std::min(re, 2.0)));
                    const double linear = lamb * (1.0 - white) + 5.0 * std::cbrt(re) * white;
                    return endOn ? 0.5 * c.viscousRate * linear : c.viscousRate * (linear + 0.5 * re * white);
                });
                const Float3 tangent = endOn ? Float3{ 0.0f, 1.0f, 0.0f } : Float3{ 1.0f, 0.0f, 0.0f };
                double speeds[3];
                const float steps[3] = { 1.0f / 240.0f, 1.0f / 60.0f, 1.0f / 15.0f };
                for (int k = 0; k < 3; ++k) {
                    const float h = steps[k];
                    Float3 step{};
                    for (int i = 0; i < static_cast<int>(30.0f / h); ++i) step = HairDragRelaxedStep(step, Float3{}, tangent, Float3{ 0.0f, -static_cast<float>(g), 0.0f }, c, h);
                    speeds[k] = -step.y / h;
                    CHECK(std::abs(speeds[k] / analytic - 1.0) < 2.0e-3);
                }
                if (g_verbose) std::printf("  %-5s %-9s %.5g   %.5g %.5g %.5g  (Re %.3g)\n", water ? "water" : "air", endOn ? "end-on" : "broadside",
                    analytic, speeds[0], speeds[1], speeds[2], analytic * c.reynoldsPerSpeed);
            }
        }
    }

    // A free 10 cm strand, horizontal, whose root falls at `speed`: the tip's height relative to the root after it settles
    // (above 0: the air holds the strand up more than its weight pulls it down there, so the speed is above the terminal).
    double FallingTipLift(const HairMedium& medium, int segments, float speed)
    {
        RodSettings s = Bare(medium);
        s.gravity = Float3{ 0.0f, -9.81f, 0.0f };
        Strand strand = LineStrand(Float3{}, Float3{ 1.0f, 0.0f, 0.0f }, segments + 1, 0.1f / segments);
        const float h = s.substepSeconds;
        float offset = 0.0f;
        for (int i = 0; i < static_cast<int>(3.0f / h); ++i) {
            offset -= speed * h;
            Turn(strand, HairQuatIdentity(), Float3{ 0.0f, offset, 0.0f });
            Substep(strand, s, Float3{});
        }
        CHECK(Finite(strand));
        if (std::getenv("HAIR_DRAG_DEBUG")) {
            for (std::size_t j = 0; j < strand.x.size(); j += 4)
                std::printf("    j %zu: dy %.4g mm, vy %.5g, x %.4g\n", j, (strand.x[j].y - offset) * 1e3, (strand.x[j].y - strand.previous[j].y) / h, strand.x[j].x);
        }
        return strand.x.back().y - offset;
    }

    void TestTerminalStrand()
    {
        const GroomPhysicalMaterial material;
        for (int water = 0; water < 2; ++water) {
            const HairMedium medium = water ? kHairMediumWater : kHairMediumAir;
            const HairDragCoefficients c = DragCoefficientsOf(material, medium);
            const double g = 9.81 * (1.0 - c.buoyancy);
            const double analytic = Terminal(g, [&](double v) { return static_cast<double>(HairDragRateAcross(static_cast<float>(v), c.viscousRate, c.reynoldsPerSpeed)); });
            // The root speed at which the strand stays straight (the tip neither lifts nor drops), by bisection.
            double lo = 0.5 * analytic, hi = 2.0 * analytic;
            const double a = FallingTipLift(medium, 16, static_cast<float>(lo));
            const double b = FallingTipLift(medium, 16, static_cast<float>(hi));
            CHECK(a < 0.0 && b > 0.0);
            for (int k = 0; k < 14; ++k) {
                const double mid = 0.5 * (lo + hi);
                (FallingTipLift(medium, 16, static_cast<float>(mid)) < 0.0 ? lo : hi) = mid;
            }
            const double zero = 0.5 * (lo + hi);
            CHECK(std::abs(zero / analytic - 1.0) < 0.01);
            if (g_verbose) std::printf("M0 terminal velocity of a free 10 cm strand falling broadside, %s: %.5g m/s (analytic %.5g; tip lift at 0.8x %.3g mm, 1.2x %.3g mm)\n",
                water ? "water" : "air", zero, analytic, a * 1e3, b * 1e3);
        }
    }

    // ---------------------------------------------------------------------------------------------------------------
    // 3. Static deflection in a steady wind across a cantilever, no gravity. Per unit mass the load is a = rate(U) U and
    // EI / (rho A) = 1e-8 / compliance(1 cm), so the tip deflects a L^4 compliance / (8e-8).
    double WindDeflectionRatio(const HairMedium& medium, float wind, int segments, double* theoryOut = nullptr)
    {
        RodSettings s = Bare(medium);
        s.gravity = Float3{};
        const float length = 0.1f;
        const double a = HairDragRateAcross(wind, s.drag.viscousRate, s.drag.reynoldsPerSpeed) * wind;
        const double target = 1.0e-3; // the compliance is chosen for a 1 mm deflection in theory
        s.bendCompliance = static_cast<float>(target * 8.0e-8 / (a * std::pow(length, 4.0)));
        Strand strand = LineStrand(Float3{}, Float3{ 1.0f, 0.0f, 0.0f }, segments + 1, length / segments);
        for (int i = 0; i < static_cast<int>(4.0f / s.substepSeconds); ++i) Substep(strand, s, Float3{ 0.0f, -wind, 0.0f });
        CHECK(Finite(strand));
        if (theoryOut) *theoryOut = target;
        return -strand.x.back().y / target;
    }

    void TestWindDeflection()
    {
        if (g_verbose) std::printf("M0 static deflection in steady wind (10 cm cantilever; simulated / theory): wind m/s, Re, 8 / 16 / 32 segments\n");
        const HairDragCoefficients air = DragCoefficientsOf(GroomPhysicalMaterial{}, kHairMediumAir);
        for (float wind : { 0.05f, 0.5f, 1.5f }) {
            double ratios[3];
            const int resolutions[3] = { 8, 16, 32 };
            for (int k = 0; k < 3; ++k) ratios[k] = WindDeflectionRatio(kHairMediumAir, wind, resolutions[k]);
            if (g_verbose) std::printf("  %5.2f  %6.3g   %.4f %.4f %.4f\n", wind, wind * air.reynoldsPerSpeed, ratios[0], ratios[1], ratios[2]);
            // As the S0 physics suite's uniform load: within the solver's discretization of a beam, converging with resolution.
            for (double r : ratios) CHECK(r > 0.75 && r < 1.1);
            CHECK(std::abs(ratios[2] - 1.0) <= std::abs(ratios[0] - 1.0) + 1e-3);
        }
    }

    // ---------------------------------------------------------------------------------------------------------------
    // 4. Invariance to the fibres a guide stands for.
    void TestInvariance()
    {
        GroomPhysicalMaterial a, b, c;
        a.fibreCount = 1.0f;
        b.fibreCount = 100.0f;
        c.fibreCount = 1.0e4f;
        for (const HairMedium& medium : { kHairMediumAir, kHairMediumWater }) {
            CHECK(DragCoefficientsOf(a, medium) == DragCoefficientsOf(b, medium));
            CHECK(DragCoefficientsOf(b, medium) == DragCoefficientsOf(c, medium));
        }
    }

    // ---------------------------------------------------------------------------------------------------------------
    // 5 and 6. A head turn: a 25 cm strand hanging from a root at the side of a 9 cm head (no colliders), with its
    // sag-free rest state, turned 90 degrees about the vertical in 0.15 s (smoothstep), then held 4 s, in 1/60 s frames.
    struct TurnResult {
        double peak = 0.0;      // m: the tip's largest distance from its rigid pose
        double settle = -1.0;   // s after the turn ends: until the tip stays under 5 mm/s for 0.25 s (-1: never)
        double rest = 0.0;      // m: the tip's distance from its rigid pose at the end (buoyancy floats it)
        double fastestEnd = 0.0; // m/s: the tip's speed in the last frame
        bool finite = true;
        std::vector<double> tip; // per frame: distance from rigid
    };

    TurnResult HeadTurn(int model, float pull, int substeps, float frameSeconds, bool inSolve = false)
    {
        // model: 0 the old rate (3/s), 1 air, 2 water, 3 water with added mass. inSolve: stage 4 M1's drag in the solve's mass.
        RodSettings s;
        s.dragInSolve = inSolve;
        s.head = false;
        s.neck = false;
        s.shapeCompliance = pull;
        HairMedium medium = model >= 2 ? kHairMediumWater : kHairMediumAir;
        medium.addedMass = model == 3;
        s.physicalDrag = model != 0;
        s.drag = DragCoefficientsOf(GroomPhysicalMaterial{}, medium);
        const int points = 17;
        Strand strand = LineStrand(Float3{ 0.09f, 0.0f, 0.0f }, Float3{ 0.0f, -1.0f, 0.0f }, points, 0.25f / (points - 1));
        strand.normal = Float3{ 1.0f, 0.0f, 0.0f };
        SolveRodRest(strand.rest, Float3{ 0.0f, -kRodBuildGravity, 0.0f }, strand.normal, strand.rod);
        TurnResult result;
        const float turnSeconds = 0.15f, total = 4.15f;
        double quiet = 0.0;
        Float3 lastTip = strand.x.back();
        const int frames = static_cast<int>(total / frameSeconds + 0.5f);
        for (int f = 1; f <= frames; ++f) {
            const float t = f * frameSeconds;
            const float u = std::min(t / turnSeconds, 1.0f);
            const float angle = 0.5f * static_cast<float>(kPi) * u * u * (3.0f - 2.0f * u);
            const HairQuat root = HairQuatMake(Float3{ 0.0f, std::sin(0.5f * angle), 0.0f }, std::cos(0.5f * angle));
            Frame(strand, s, frameSeconds, root, Float3{}, HairQuatIdentity(), Float3{}, substeps, 4);
            if (!Finite(strand)) {
                result.finite = false;
                return result;
            }
            const double d = Length(strand.x.back() - strand.rigid.back());
            result.tip.push_back(d);
            result.peak = std::max(result.peak, d);
            const double speed = Length(strand.x.back() - lastTip) / frameSeconds;
            lastTip = strand.x.back();
            result.fastestEnd = speed;
            if (t > turnSeconds) {
                quiet = speed < 0.005 ? quiet + frameSeconds : 0.0;
                if (quiet >= 0.25 && result.settle < 0.0) result.settle = t - turnSeconds - 0.25;
                if (quiet < 0.25) result.settle = -1.0;
            }
            result.rest = d;
        }
        return result;
    }

    void TestHeadTurn()
    {
        const char* names[4] = { "rate 3/s", "air", "water", "water + added mass" };
        if (g_verbose) std::printf("M0 head turn (25 cm strand, 90 deg in 0.15 s, 4 substeps a 1/60 s frame): model, pull: peak mm, settle s, rest mm\n");
        for (float pull : { 0.005f, 0.0f }) {
            for (int model = 0; model < 4; ++model) {
                const TurnResult r = HeadTurn(model, pull, 0, 1.0f / 60.0f);
                CHECK(r.finite);
                if (g_verbose) std::printf("  %-19s pull %-5g  %7.1f  %6.2f  %6.1f\n", names[model], pull, r.peak * 1e3, r.settle, r.rest * 1e3);
            }
        }
    }

    void TestStability()
    {
        if (g_verbose) std::printf("M0 stability (pull 0.005): substeps x frame: peak mm, settle s, rest mm, largest |tip - 16-substep run| mm\n");
        const char* names[4] = { "rate 3/s", "air", "water", "water + added mass" };
        for (int model : { 0, 1, 2, 3 }) {
            const TurnResult reference = HeadTurn(model, 0.005f, 16, 1.0f / 60.0f);
            CHECK(reference.finite);
            if (g_verbose) {
                // How converged the 16-substep reference is: against 64 substeps.
                const TurnResult fine = HeadTurn(model, 0.005f, 64, 1.0f / 60.0f);
                double worst = 0.0;
                for (std::size_t f = 0; f < fine.tip.size() && f < reference.tip.size(); ++f) worst = std::max(worst, std::abs(fine.tip[f] - reference.tip[f]));
                std::printf("  %-19s 16 x 1/60  %7.1f  %6.2f  %6.1f  (64 substeps: peak %.1f, settle %.2f; largest |16 - 64| %.2f mm)\n", names[model],
                    reference.peak * 1e3, reference.settle, reference.rest * 1e3, fine.peak * 1e3, fine.settle, worst * 1e3);
            }
            struct Case { int substeps; float frame; };
            for (const Case c : { Case{ 1, 1.0f / 60.0f }, Case{ 1, 1.0f / 15.0f }, Case{ 4, 1.0f / 60.0f } }) {
                const TurnResult r = HeadTurn(model, 0.005f, c.substeps, c.frame);
                CHECK(r.finite);
                CHECK(r.settle >= 0.0);
                CHECK(r.peak < 2.0 * reference.peak + 0.01);
                double worst = 0.0;
                const int stride = static_cast<int>(c.frame * 60.0f + 0.5f);
                for (std::size_t f = 0; f < r.tip.size(); ++f) {
                    const std::size_t g = (f + 1) * stride - 1;
                    if (g < reference.tip.size()) worst = std::max(worst, std::abs(r.tip[f] - reference.tip[g]));
                }
                if (g_verbose) std::printf("  %-19s %2d x 1/%-3.0f  %7.1f  %6.2f  %6.1f  %6.2f\n", names[model], c.substeps,
                    1.0f / c.frame, r.peak * 1e3, r.settle, r.rest * 1e3, worst * 1e3);
            }
        }
    }

    // ---------------------------------------------------------------------------------------------------------------
    // 7. Stage 4 M1: the drag in the solve's mass (RodSettings::dragInSolve). The head turn's tip against the 64-substep run of
    // the same model, at 4 and 16 substeps, without and with it: water's result should no longer depend on the substep.
    void TestDragInSolve()
    {
        if (g_verbose) std::printf("M1 drag in the solve's mass (head turn, pull 0.005): model, off / on: peak mm, settle s, rest mm; largest |tip - 64 substeps| mm at 4 and 16\n");
        const char* names[4] = { "rate 3/s", "air", "water", "water + added mass" };
        for (int model : { 1, 2, 3 }) {
            double worst[2][2] = {};
            for (int on = 0; on < 2; ++on) {
                const TurnResult fine = HeadTurn(model, 0.005f, 64, 1.0f / 60.0f, on != 0);
                CHECK(fine.finite);
                const int counts[2] = { 4, 16 };
                TurnResult runs[2];
                for (int k = 0; k < 2; ++k) {
                    runs[k] = HeadTurn(model, 0.005f, counts[k], 1.0f / 60.0f, on != 0);
                    CHECK(runs[k].finite);
                    for (std::size_t f = 0; f < fine.tip.size() && f < runs[k].tip.size(); ++f) worst[on][k] = std::max(worst[on][k], std::abs(fine.tip[f] - runs[k].tip[f]));
                }
                if (g_verbose) std::printf("  %-19s %-3s 64: %6.1f %5.2f %6.1f | 16: %6.1f %5.2f %6.1f | 4: %6.1f %5.2f %6.1f | |4-64| %6.2f |16-64| %6.2f\n", names[model],
                    on ? "on" : "off", fine.peak * 1e3, fine.settle, fine.rest * 1e3, runs[1].peak * 1e3, runs[1].settle, runs[1].rest * 1e3,
                    runs[0].peak * 1e3, runs[0].settle, runs[0].rest * 1e3, worst[on][0] * 1e3, worst[on][1] * 1e3);
            }
            // In water the substep dependence must fall (M0: 75 mm at 4 substeps against 16).
            if (model >= 2) {
                CHECK(worst[1][0] < 0.5 * worst[0][0]);
                CHECK(worst[1][1] < 0.5 * worst[0][1] + 1e-3);
            }
        }
        // The rate model ignores the option (its arithmetic is unchanged): bit for bit.
        const TurnResult a = HeadTurn(0, 0.005f, 4, 1.0f / 60.0f, false), b = HeadTurn(0, 0.005f, 4, 1.0f / 60.0f, true);
        CHECK(a.tip == b.tip);
    }

    // ---------------------------------------------------------------------------------------------------------------
    // 8. Stage 4 M1: the air through fibres (HairAirAttenuated). A slab of uniform fibre length per volume L, the air entering at
    // U0: the march at the grid's step against a fine Runge-Kutta integration of dU/ds = -L nu F(Re(U)); the transmittance
    // through 1 cm of hair at the volume fractions a groom has; and the optical depth's form sigma = L (d / 2) C_D.
    double AirReference(double speed, double sink, double reynoldsPerSpeed, double depth)
    {
        const int steps = 20000;
        const double ds = depth / steps;
        const auto rate = [&](double u) { return u <= 0.0 ? 0.0 : -sink * HairDragCrossFactor(static_cast<float>(u * reynoldsPerSpeed)); };
        double u = speed;
        for (int k = 0; k < steps && u > 0.0; ++k) {
            const double k1 = rate(u), k2 = rate(u + 0.5 * ds * k1), k3 = rate(u + 0.5 * ds * k2), k4 = rate(u + ds * k3);
            u += ds * (k1 + 2.0 * k2 + 2.0 * k3 + k4) / 6.0;
        }
        return std::max(u, 0.0);
    }

    void TestAirAttenuation()
    {
        const GroomPhysicalMaterial fibre{};
        const HairDragCoefficients air = DragCoefficientsOf(fibre, kHairMediumAir);
        const double nu = kHairMediumAir.viscosity / kHairMediumAir.density;
        const double area = kPi * fibre.fibreRadius * fibre.fibreRadius;
        if (g_verbose) std::printf("M1 air through a slab of fibres: volume fraction, U0 m/s: T after 1 / 2 / 4 cm (2 cm steps; fine reference), sigma at U0 1/m\n");
        for (double fraction : { 0.001, 0.005, 0.02 }) {
            const double length = fraction / area; // fibre metres a cubic metre
            const double sink = length * nu;
            for (double speed : { 0.5, 2.0, 8.0 }) {
                double t[3], reference[3];
                const double depths[3] = { 0.01, 0.02, 0.04 };
                for (int k = 0; k < 3; ++k) {
                    float u = static_cast<float>(speed);
                    const float voxel = 0.02f;
                    // The march: whole voxels, the last one partial.
                    double left = depths[k];
                    while (left > 1e-9) {
                        const float step = static_cast<float>(std::min<double>(left, voxel));
                        u = HairAirAttenuated(u, static_cast<float>(sink), air.reynoldsPerSpeed, step);
                        left -= step;
                    }
                    t[k] = u / speed;
                    reference[k] = AirReference(speed, sink, air.reynoldsPerSpeed, depths[k]) / speed;
                    CHECK(t[k] >= 0.0 && t[k] <= 1.0);
                    // Exact for a constant rate; two linearized halves of a 2 cm step cost at most 7% of T
                    // (or of 1 - T where little is left).
                    CHECK(std::abs(t[k] - reference[k]) < 0.07 * std::max(reference[k], 0.2));
                }
                // sigma = L (d / 2) C_D, with C_D = 2 F / Re.
                const float re = static_cast<float>(speed) * air.reynoldsPerSpeed;
                const double sigma = sink * HairDragCrossFactor(re) / speed;
                const double cd = 2.0 * HairDragCrossFactor(re) / re;
                CHECK(std::abs(sigma / (length * fibre.fibreRadius * cd) - 1.0) < 1e-3);
                if (g_verbose) std::printf("  %5.3f %4.1f   %.3f / %.3f / %.3f   (%.3f / %.3f / %.3f)   sigma %.1f (C_D %.2f)\n", fraction, speed, t[0], t[1], t[2],
                    reference[0], reference[1], reference[2], sigma, cd);
            }
        }
        // The cell's speed (HairAirCellSpeed): the cell's fibres all at it take what the air loses crossing them (the momentum
        // balance), and it lies between the speeds leaving and entering.
        for (double fraction : { 0.0005, 0.005, 0.02 }) {
            const float sink = static_cast<float>(fraction / area * nu);
            for (float speed : { 0.3f, 2.0f, 8.0f, 20.0f }) {
                const float voxel = 0.027f;
                const float leaving = HairAirAttenuated(speed, sink, air.reynoldsPerSpeed, voxel);
                const float u = HairAirCellSpeed(speed, sink, air.reynoldsPerSpeed, voxel);
                const double taken = static_cast<double>(sink) * HairDragCrossFactor(u * air.reynoldsPerSpeed) * u * voxel;
                const double lost = 0.5 * (static_cast<double>(speed) * speed - static_cast<double>(leaving) * leaving);
                CHECK(u <= speed + 1e-6f && u >= leaving - 1e-6f);
                CHECK(std::abs(taken / lost - 1.0) < 0.01);
                if (g_verbose) std::printf("  cell %.4f %4.1f m/s: leaving %.3f, cell speed %.3f (the mean of an exponential profile %.3f), taken / lost %.4f\n", fraction,
                    speed, leaving / speed, u / speed, leaving > 0.0f ? (1.0f - leaving / speed) / -std::log(leaving / speed) : 0.0f, taken / lost);
            }
        }
        // Nothing flows, nothing to shield; no fibres, nothing taken.
        CHECK(HairAirAttenuated(0.0f, 1.0f, air.reynoldsPerSpeed, 0.02f) == 0.0f);
        CHECK(HairAirAttenuated(0.3f, 1.0e6f, air.reynoldsPerSpeed, 0.02f) == 0.0f); // a dense enough slab stops it
        CHECK(HairAirAttenuated(3.0f, 0.0f, air.reynoldsPerSpeed, 0.02f) == 3.0f);
    }

    // 7. Stage 4 M2: the field's exchange with a cell's hair.
    void TestAirExchange()
    {
        int checked = 0;
        for (const float ratio : { 1.0e-3f, 0.1f, 1.0f, 20.0f, 1.0e3f }) {
            for (const float a : { 1.0e-4f, 0.1f, 1.0f, 10.0f, 1.0e4f }) {
                // Air at 1, hair at 0, the air's mass 1 and the hair's `ratio`.
                const float s = HairAirExchangeShare(a, ratio);
                const float h = HairAirExchangeHairShare(a, ratio);
                const float u = 1.0f - s;
                const float v = h;
                CHECK(std::abs((1.0f - u) - ratio * v) <= 1.0e-5f * (1.0f + ratio * v)); // the air loses what the hair gains
                CHECK(u - v >= -1.0e-6f && u - v <= 1.0f + 1.0e-6f);                      // no overshoot
                CHECK(std::abs((u - v) - 1.0f / (1.0f + a * (1.0f + ratio))) <= 1.0e-5f);  // backward Euler in the relative velocity
                if (a >= 1.0e4f) CHECK(std::abs(u - 1.0f / (1.0f + ratio)) <= 1.0e-3f);    // the mass-weighted mean
                // The step split in 1000: the coupled pair's exact decay, exp(-a (1 + ratio)), within 1% of the start.
                double uu = 1.0, vv = 0.0;
                for (int k = 0; k < 1000; ++k) {
                    const double share = HairAirExchangeShare(a / 1000.0f, ratio);
                    const double hair = HairAirExchangeHairShare(a / 1000.0f, ratio);
                    const double relative = uu - vv;
                    uu -= share * relative;
                    vv += hair * relative;
                }
                CHECK(std::abs((uu - vv) - std::exp(-static_cast<double>(a) * (1.0 + ratio))) <= 0.01);
                ++checked;
            }
        }
        // The far field: the grid's lower side, and between two far cells; a face between a far cell and an inner one is solved.
        CHECK(HairAirFarFace(0, 5, 5, 0u, 32));
        CHECK(HairAirFarFace(5, 0, 5, 0u, 32));
        CHECK(!HairAirFarFace(1, 5, 5, 0u, 32));
        CHECK(!HairAirFarFace(31, 5, 5, 0u, 32));
        CHECK(!HairAirFarFace(5, 5, 5, 2u, 32));
        CHECK(HairAirFarCell(31, 5, 5, 32) && !HairAirFarCell(30, 5, 5, 32));
        if (g_verbose) std::printf("  air exchange: %d rate and mass-ratio pairs checked\n", checked);
    }

} // namespace

namespace {

    // Stage 4 M3: the array drag (Drummond and Tahir's square array, as Stylianopoulos et al. 2008 use it) and the anisotropic
    // implicit exchange.
    void TestPorousCoupling()
    {
        // The array factors against the expansions written out in doubles, and their dilute ratio (along / across -> 1/2, the
        // slender-body ratio M0 uses).
        for (const double phi : { 1.0e-3, 0.005, 0.02, 0.1, 0.3 }) {
            const double along = 4.0 * kPi / (-std::log(phi) - 1.476 + 2.0 * phi - 0.5 * phi * phi);
            const double across = 8.0 * kPi / (-std::log(phi) - 1.476 + 2.0 * phi - 1.774 * phi * phi + 4.078 * phi * phi * phi);
            CHECK(std::abs(HairDragArrayAlong(static_cast<float>(phi)) - along) <= 1.0e-4 * along);
            CHECK(std::abs(HairDragArrayAcross(static_cast<float>(phi)) - across) <= 1.0e-4 * across);
            if (g_verbose) std::printf("M3 array drag, phi %.3f: along %.3f, across %.3f (F / mu U per length), ratio %.3f\n", phi, along, across, along / across);
        }
        CHECK(std::abs(HairDragArrayAlong(1.0e-5f) / HairDragArrayAcross(1.0e-5f) - 0.5f) < 0.06f);
        CHECK(HairDragArrayAcross(0.0f) == 0.0f && HairDragArrayAlong(0.0f) == 0.0f);
        // phi 0 is M0's law exactly; with fibres about, never less than it.
        const GroomPhysicalMaterial material;
        const HairDragCoefficients c = DragCoefficientsOf(material, kHairMediumAir);
        for (const float speed : { 1.0e-4f, 0.01f, 0.3f, 2.0f, 8.0f, 20.0f }) {
            CHECK(HairDragRateAcrossIn(speed, c.viscousRate, c.reynoldsPerSpeed, 0.0f) == HairDragRateAcross(speed, c.viscousRate, c.reynoldsPerSpeed));
            CHECK(HairDragRateAlongIn(speed, c.viscousRate, c.reynoldsPerSpeed, 0.0f) == HairDragRateAlong(speed, c.viscousRate, c.reynoldsPerSpeed));
            for (const float phi : { 0.005f, 0.02f, 0.1f }) {
                const float across = HairDragRateAcrossIn(speed, c.viscousRate, c.reynoldsPerSpeed, HairDragArrayAcross(phi));
                const float along = HairDragRateAlongIn(speed, c.viscousRate, c.reynoldsPerSpeed, HairDragArrayAlong(phi));
                CHECK(across >= HairDragRateAcross(speed, c.viscousRate, c.reynoldsPerSpeed));
                CHECK(along >= HairDragRateAlong(speed, c.viscousRate, c.reynoldsPerSpeed));
                CHECK(along < across);
                if (g_verbose && speed == 0.3f) {
                    std::printf("M3 rates at 0.3 m/s, phi %.3f: across %.2f /s (isolated %.2f), along %.2f /s (isolated %.2f)\n", phi, across,
                        HairDragRateAcross(speed, c.viscousRate, c.reynoldsPerSpeed), along, HairDragRateAlong(speed, c.viscousRate, c.reynoldsPerSpeed));
                }
            }
        }

        // The tensor exchange: along each principal direction the scalar exchange (M2's), momentum-conserving, and the volume
        // mean of the fibres' own tensors.
        const float s2 = 0.70710678f;
        const float tx = s2, ty = s2, tz = 0.0f; // fibres along (1, 1, 0) / sqrt 2
        int checked = 0;
        for (const float alignment : { 1.0f, 0.7f, 1.0f / 3.0f }) {
            const float p = 0.5f * (1.0f - alignment), k = alignment - p;
            const HairSym3 q = HairAirOrientation(p + k * tx * tx, p + k * ty * ty, p + k * tz * tz, k * tx * ty, k * tx * tz, k * ty * tz);
            for (const float across : { 1.0e-3f, 0.3f, 30.0f }) {
                for (const float ratio : { 0.01f, 1.0f, 100.0f }) {
                    const float along = 0.3f * across;
                    const HairSym3 a = HairAirDragTensor(q, across, along);
                    const HairSym3 sAir = HairAirExchangeTensor(a, ratio);
                    const HairSym3 sHair = HairAirExchangeHairTensor(a, ratio);
                    // Along the fibres' direction: its eigenvalue a_par = across (1 - alignment) + along alignment.
                    const float aParallel = across + (along - across) * alignment;
                    const float sParallel = HairAirExchangeShare(aParallel, ratio);
                    const float got = HairSym3Row(sAir, 0u, tx, ty, tz) * tx + HairSym3Row(sAir, 1u, tx, ty, tz) * ty + HairSym3Row(sAir, 2u, tx, ty, tz) * tz;
                    CHECK(std::abs(got - sParallel) <= 1.0e-4f * (1.0f + sParallel));
                    // Across it in the plane (z) and the other way (1, -1, 0).
                    const float aAcross = across + (along - across) * p;
                    CHECK(std::abs(HairSym3Row(sAir, 2u, 0.0f, 0.0f, 1.0f) - HairAirExchangeShare(aAcross, ratio)) <= 1.0e-4f * (1.0f + ratio));
                    // Momentum: the air's loss is ratio times the hair's gain, component by component, for any relative velocity.
                    for (unsigned axis = 0u; axis < 3u; ++axis) {
                        const float lossAir = HairSym3Row(sAir, axis, 0.3f, -1.0f, 0.7f);
                        const float gainHair = HairSym3Row(sHair, axis, 0.3f, -1.0f, 0.7f);
                        CHECK(std::abs(lossAir - ratio * gainHair) <= 1.0e-5f * (1.0f + std::abs(lossAir)));
                    }
                    // Backward Euler: the relative velocity left is (I + (1 + r) A)^-1 w, so A w' (1 + r) = w - w'.
                    const float w[3] = { 0.3f, -1.0f, 0.7f };
                    float left[3];
                    for (unsigned axis = 0u; axis < 3u; ++axis) left[axis] = w[axis] - HairSym3Row(sAir, axis, w[0], w[1], w[2]) - HairSym3Row(sHair, axis, w[0], w[1], w[2]);
                    for (unsigned axis = 0u; axis < 3u; ++axis) {
                        const float lhs = (1.0f + ratio) * HairSym3Row(a, axis, left[0], left[1], left[2]);
                        CHECK(std::abs(lhs - (w[axis] - left[axis])) <= 2.0e-4f * (1.0f + std::abs(w[axis])) * (1.0f + 1.0e-3f * (1.0f + ratio) * across)); // float rounding of w' times (1 + r) A
                    }
                    ++checked;
                }
            }
        }
        // The cell tensor is the mean of its fibres': two fibre families, volumes 1 and 3, along x and along (0, 0.6, 0.8).
        {
            const float v1 = 1.0f, v2 = 3.0f;
            const HairSym3 q = HairAirOrientation(v1, v2 * 0.36f, v2 * 0.64f, 0.0f, 0.0f, v2 * 0.48f);
            const HairSym3 d = HairAirDragTensor(q, 2.0f, 0.5f);
            const HairSym3 d1 = HairAirDragTensor(HairSym3Make(1, 0, 0, 0, 0, 0), 2.0f, 0.5f);
            const HairSym3 d2 = HairAirDragTensor(HairSym3Make(0, 0.36f, 0.64f, 0, 0, 0.48f), 2.0f, 0.5f);
            CHECK(std::abs(d.yy - (v1 * d1.yy + v2 * d2.yy) / (v1 + v2)) < 1.0e-5f);
            CHECK(std::abs(d.yz - (v1 * d1.yz + v2 * d2.yz) / (v1 + v2)) < 1.0e-5f);
            CHECK(std::abs(d.xx - (v1 * d1.xx + v2 * d2.xx) / (v1 + v2)) < 1.0e-5f);
        }
        if (g_verbose) std::printf("M3 tensor exchange: %d configurations checked\n", checked);
        // Permeability of streaming straight hair (all fibres along the flow, alignment 1) against the same cell across the flow and
        // M2's isotropic exchange: the share of the relative velocity the air keeps after one 1/60 s step, the rates taken at the
        // relative velocity after it (three fixed-point passes, as HairAirExchangeCS), default fibre, air.
        if (g_verbose) {
            for (const float phi : { 0.001f, 0.005f, 0.02f }) {
                {
                    const float ratio = phi * 1300.0f / 1.2f; // the cell's hair over its air: phi rho_h / rho_f
                    for (const float speed : { 1.0f, 6.0f, 12.0f }) {
                        const HairSym3 q = HairSym3Make(1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f); // fibres along x
                        float kept[2];
                        for (int across = 0; across < 2; ++across) {
                            const float w[3] = { across ? 0.0f : speed, across ? speed : 0.0f, 0.0f };
                            float seen[3] = { w[0], w[1], w[2] };
                            for (int pass = 0; pass < 3; ++pass) {
                                const float along = std::abs(seen[0]);
                                const float acrossSpeed = std::sqrt(seen[1] * seen[1] + seen[2] * seen[2]);
                                const float ka = HairDragRateAcrossIn(acrossSpeed, c.viscousRate, c.reynoldsPerSpeed, HairDragArrayAcross(phi));
                                const float kl = HairDragRateAlongIn(along, c.viscousRate, c.reynoldsPerSpeed, HairDragArrayAlong(phi));
                                const HairSym3 share = HairAirExchangeTensor(HairAirDragTensor(q, ka / 60.0f, kl / 60.0f), ratio);
                                for (unsigned axis = 0u; axis < 3u; ++axis) seen[axis] = w[axis] - HairSym3Row(share, axis, w[0], w[1], w[2]);
                            }
                            kept[across] = std::sqrt(seen[0] * seen[0] + seen[1] * seen[1]) / speed;
                        }
                        const float isotropic = 1.0f - HairAirExchangeShare(HairDragRateAcross(speed, c.viscousRate, c.reynoldsPerSpeed) / 60.0f, ratio);
                        std::printf("M3 streaming hair, phi %.3f, m_h/m_f %.1f, %4.1f m/s: the air keeps %.3f flowing along the fibres, %.3f across (M2 isotropic %.3f)\n",
                            phi, ratio, speed, kept[0], kept[1], isotropic);
                    }
                }
            }
        }
    }

    void TestExposure()
    {
        // The rates scale with the exposure, exactly.
        HairDragCoefficients c = DragCoefficientsOf(GroomPhysicalMaterial{}, kHairMediumAir);
        float full = 0.0f, half = 0.0f;
        HairDragRelaxedStep(Float3{ 0.0f, -0.01f, 0.0f } * (1.0f / 240.0f), Float3{}, Float3{ 1.0f, 0.0f, 0.0f }, Float3{}, c, 1.0f / 240.0f, &full);
        c.exposure = 0.5f;
        HairDragRelaxedStep(Float3{ 0.0f, -0.01f, 0.0f } * (1.0f / 240.0f), Float3{}, Float3{ 1.0f, 0.0f, 0.0f }, Float3{}, c, 1.0f / 240.0f, &half);
        CHECK(std::fabs(half - 0.5f * full) <= 1.0e-6f * full);

        // One straight strand alone; sixteen touching strands in a row along x.
        auto groomOf = [](int count, float spacing) {
            GroomSource source;
            source.strandPointOffsets.push_back(0u);
            for (int s = 0; s < count; ++s) {
                for (int i = 0; i < 17; ++i) {
                    source.positions.push_back(Float3{ spacing * static_cast<float>(s), -0.01f * static_cast<float>(i), 0.0f });
                    source.widths.push_back(80.0e-6f);
                }
                source.strandPointOffsets.push_back(static_cast<std::uint32_t>(source.positions.size()));
            }
            GroomBuildSettings settings;
            settings.guideSegmentsPerTurn = 0.0f;
            BuiltGroom groom;
            BuildGroom(source, nullptr, settings, groom);
            return groom;
        };
        const float d = 80.0e-6f, lock = 40.0e-6f * std::sqrt(200.0f);
        const GroomExposure alone = GroomDragExposure(groomOf(1, 0.0f), d, lock, 1.0f, 1u);
        const GroomExposure row = GroomDragExposure(groomOf(16, 1.0e-4f), d, lock, 1.0f, 1u);
        CHECK(alone.samples > 0u && alone.mean == 1.0f);
        // Seen along the row the fibres within the lock radius overlap; seen across it they do not.
        CHECK(row.mean < 0.75f && row.mean > 0.4f);
        if (g_verbose) std::printf("S10a exposure: a fibre alone %.3f, a row of touching fibres %.3f (%.0f in the disk)\n", alone.mean, row.mean, row.countP50);

        // A curly groom: the measure does not depend on the guide count, and the guides' exposures average to it.
        ProceduralGroomSettings p;
        p.style = ProceduralHairStyle::Curly;
        p.strandCount = 6000u;
        p.pointsPerStrand = 33u;
        p.capRadius = 0.09f;
        p.droop = 6.0f;
        p.waveCount = 8.0f;
        p.waveAmplitude = 0.005f;
        const GroomSource source = GenerateGroomOnSphereCap(p);
        float means[2] = {};
        for (int k = 0; k < 2; ++k) {
            GroomBuildSettings settings;
            settings.maxGuideCount = k == 0 ? 4096u : 1024u;
            BuiltGroom groom;
            CHECK(BuildGroom(source, nullptr, settings, groom));
            const GroomExposure e = GroomDragExposure(groom, d, lock, 1.0f, 2u);
            double sum = 0.0;
            for (const float g : e.guideExposure) sum += g;
            means[k] = e.mean;
            const float guideMean = static_cast<float>(sum / static_cast<double>((std::max)(e.guideExposure.size(), std::size_t{ 1 })));
            CHECK(std::fabs(guideMean - e.mean) < 0.05f);
            if (g_verbose) {
                std::printf("S10a exposure, curly %u guides: mean %.3f (guides' %.3f), silhouette p10/50/90 %.2f/%.2f/%.2f, fibres p10/50/90/max %.0f/%.0f/%.0f/%.0f, %u samples, %.2f s\n",
                    settings.maxGuideCount, e.mean, guideMean, e.silhouetteP10, e.silhouetteP50, e.silhouetteP90, e.countP10, e.countP50, e.countP90, e.countMax,
                    e.samples, e.seconds);
            }
        }
        CHECK(means[0] == means[1]);
    }

} // namespace

int RunHairDragTests()
{
    g_failures = 0;
    g_verbose = std::getenv("HAIR_DRAG_VERBOSE") != nullptr;
    TestCorrelation();
    TestTerminalPoint();
    TestTerminalStrand();
    TestWindDeflection();
    TestInvariance();
    TestHeadTurn();
    TestStability();
    TestDragInSolve();
    TestAirAttenuation();
    TestAirExchange();
    TestPorousCoupling();
    TestExposure();
    std::cout << (g_failures == 0 ? "drag tests passed\n" : "drag tests failed\n");
    return g_failures;
}
