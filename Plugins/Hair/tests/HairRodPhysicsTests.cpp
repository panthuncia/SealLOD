// Step S0 of the simulation rework (docs/hair.md, "Physics reference (S0)"): a double-precision reference of the rod
// solver's energy with finite-difference checks of every analytic row its solve uses, and a single-strand physics suite
// in physical units run on the CPU versions of the `rod` substep (HairRodCpu.h, the shader's text) and of the `current`
// substep (below, hairSimulate.hlsl's). Run from HairCoreTests.cpp's main() (HAIR_ROD_PHYSICS_ONLY=1 runs these alone).
//
// The checks fail only on what must hold (a row that disagrees with its finite difference where the row is meant to be
// exact, a solve that does not stay finite); how far each solver is from the theory is printed as findings, the table
// docs/hair.md quotes.
//
// Material (SI): E 3.5 GPa, fibre radius 40 um, density 1300 kg/m^3, Poisson ratio 0.4 (GJ / EI = 1 / (1 + nu)). The
// solver's compliances from it, by the code's own energy normalization: every point is a unit mass standing for
// m = rho A l, and a bend row measures length (l times the joint's turn), so a joint's bend energy EI turn^2 / (2 l) is
// m C^2 / (2 alpha) for alpha = rho A l^4 / EI; `rod_bend_compliance` is alpha at l = 1 cm (HAIR_ROD_REFERENCE_LENGTH), so
// rod_bend_compliance = (rho A / EI) * 1e-8 m^4 = 4 rho / (E r^2) * 1e-8. A twist row (also times l) with compliance
// alpha_b / ratio gives GJ = ratio EI. A load per unit mass a on a point is the force m a; a torque tau on a frame is
// tau / m in the twist step's units. `current`'s bend constraint has the same form (C is the point's offset from its
// goal) without the l^4 scaling, so its `bend_compliance` for the same fibre is rho A l^4 / EI at its own l.

#include "Hair/GroomBuilder.h"
#include "Hair/HairRodShared.h"
#include "Hair/ProceduralGroom.h"
#include "HairCosseratCpu.h"
#include "HairRodCpu.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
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

    constexpr double kPi = 3.14159265358979323846;

    // ---------------------------------------------------------------------------------------------------------------
    // Double precision: vectors, quaternions, and the rod's frames, twist and constraint values written again
    // independently of HairRodShared.h (same conventions: q a b is b first, then a).

    struct D3 {
        double x = 0.0, y = 0.0, z = 0.0;
    };
    D3 operator+(D3 a, D3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
    D3 operator-(D3 a, D3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
    D3 operator*(D3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
    double Dot(D3 a, D3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    D3 Cross(D3 a, D3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
    double Len(D3 a) { return std::sqrt(Dot(a, a)); }
    D3 Unit(D3 a, D3 fallback) { const double l2 = Dot(a, a); return l2 > 1e-40 ? a * (1.0 / std::sqrt(l2)) : fallback; }
    D3 ToD(Float3 a) { return { a.x, a.y, a.z }; }
    Float3 ToF(D3 a) { return { static_cast<float>(a.x), static_cast<float>(a.y), static_cast<float>(a.z) }; }
    double& Comp(D3& a, int c) { return c == 0 ? a.x : (c == 1 ? a.y : a.z); }

    struct DQ {
        D3 v;
        double w = 1.0;
    };
    DQ Mul(DQ a, DQ b) { return { b.v * a.w + a.v * b.w + Cross(a.v, b.v), a.w * b.w - Dot(a.v, b.v) }; }
    DQ Conj(DQ q) { return { D3{} - q.v, q.w }; }
    DQ Norm(DQ q) { const double l = std::sqrt(Dot(q.v, q.v) + q.w * q.w); return { q.v * (1.0 / l), q.w / l }; }
    D3 Rot(DQ q, D3 v) { return v + Cross(q.v, Cross(q.v, v) + v * q.w) * 2.0; }
    DQ AxisAngle(D3 axis, double angle) { return { axis * std::sin(0.5 * angle), std::cos(0.5 * angle) }; }
    DQ Between(D3 from, D3 to)
    {
        const double w = 1.0 + Dot(from, to);
        if (w < 1e-4) {
            const D3 helper = std::abs(from.x) < 0.9 ? D3{ 1, 0, 0 } : D3{ 0, 1, 0 };
            return { Unit(Cross(from, helper), helper), 0.0 };
        }
        return Norm({ Cross(from, to), w });
    }
    DQ ToD(HairQuat q) { return { ToD(q.v), q.w }; }
    HairQuat ToF(DQ q) { return HairQuatMake(ToF(q.v), static_cast<float>(q.w)); }

    DQ NextFrame(DQ previous, D3 restPrevious, D3 rest, D3 direction, double twist)
    {
        const DQ transported = Mul(Mul(Between(Rot(previous, restPrevious), direction), previous), Between(rest, restPrevious));
        return Norm(Mul(AxisAngle(direction, twist), transported));
    }
    DQ Transport(DQ frame, D3 rest, D3 direction) { return Norm(Mul(Between(Rot(frame, rest), direction), frame)); }
    double TwistAngle(DQ previous, D3 restPrevious, DQ frame, D3 rest, D3 direction)
    {
        const DQ turn = Mul(frame, Conj(NextFrame(previous, restPrevious, rest, direction, 0.0)));
        const double sign = turn.w < 0.0 ? -1.0 : 1.0;
        return 2.0 * std::atan2(sign * Dot(turn.v, direction), sign * turn.w);
    }
    D3 RotateBetween(D3 from, D3 to, D3 v) { return Rot(Between(from, to), v); }
    void Across(D3 n, D3& b0, D3& b1)
    {
        const D3 helper = std::abs(n.y) < 0.9 ? D3{ 0, 1, 0 } : D3{ 1, 0, 0 };
        b0 = Unit(Cross(helper, n), D3{ 1, 0, 0 });
        b1 = Cross(n, b0);
    }

    // The inputs of one point's rows (HairMakeRodRows): points i-2, i-1, i, the frames of segments i-2 and i-1 at the
    // substep's start, the two segments' rest directions, the rest offset of point i and its shifts.
    struct RowInputs {
        D3 grand, parent, x;
        DQ frameBefore, frame;
        D3 restBefore, rest, restOffset, bendShift;
        double lengthShift = 0.0, restTwist = 0.0;
    };

    // The four constraint values, in double, with the frames carried by time-parallel transport to where the points are.
    // `basis` given: the bend values across that fixed pair (what the analytic rows differentiate); null: across the goal
    // at these points (the true value, whose basis turns with the goal).
    struct RowValues {
        double v[4];
        D3 goal;
        D3 b0, b1;
    };
    RowValues Values(const RowInputs& in, const D3* basis)
    {
        RowValues out{};
        const D3 restDirection = Rot(in.frameBefore, in.restBefore);
        const D3 parentDirection = Unit(in.parent - in.grand, restDirection);
        out.goal = RotateBetween(restDirection, parentDirection, Rot(in.frameBefore, in.restOffset + in.bendShift));
        D3 b0, b1;
        Across(Unit(out.goal, parentDirection), b0, b1);
        if (basis) {
            b0 = basis[0];
            b1 = basis[1];
        }
        out.b0 = b0;
        out.b1 = b1;
        const D3 c = in.x - in.parent - out.goal;
        out.v[0] = Dot(b0, c);
        out.v[1] = Dot(b1, c);
        out.v[2] = Len(in.x - in.parent) - Len(in.restOffset) + in.lengthShift;
        const D3 before = in.parent - in.grand, after = in.x - in.parent;
        const D3 directionBefore = Unit(before, restDirection);
        const D3 direction = Unit(after, Rot(in.frame, in.rest));
        const DQ carriedBefore = Transport(in.frameBefore, in.restBefore, directionBefore);
        const DQ carried = Transport(in.frame, in.rest, direction);
        out.v[3] = (TwistAngle(carriedBefore, in.restBefore, carried, in.rest, direction) - in.restTwist) * Len(in.restOffset);
        return out;
    }

    HairRodRows AnalyticRows(const RowInputs& in)
    {
        return HairMakeRodRows(ToF(in.x), ToF(in.parent), ToF(in.grand), ToF(in.frameBefore), ToF(in.restBefore), ToF(in.frame), ToF(in.rest),
            ToF(in.restOffset), ToF(in.bendShift), static_cast<float>(in.lengthShift), static_cast<float>(in.restTwist), Float3{ 0.0f, 0.0f, 1.0f });
    }

    Float3 RowAt(const HairRodRows& rows, int point, int row)
    {
        const HairGrad4& g = point == 0 ? rows.grand : (point == 1 ? rows.parent : rows.own);
        return row == 0 ? g.r0 : (row == 1 ? g.r1 : (row == 2 ? g.r2 : g.r3));
    }

    D3& PointOf(RowInputs& in, int point) { return point == 0 ? in.grand : (point == 1 ? in.parent : in.x); }

    // A row's agreement with central differences of its value over a sweep of step sizes: the error relative to the
    // row's largest entry at the best step, and at a typical step of 1e-6 of a segment.
    struct Agreement {
        double best = 1e30;
        double bestStep = 0.0;
        double typical = 0.0;
        double largest = 0.0; // the row's largest entry (the rows are dimensionless: lengths over lengths)
    };

    Agreement CheckRow(const RowInputs& base, int row, bool frozenBasis, double segment)
    {
        const HairRodRows analytic = AnalyticRows(base);
        const D3 basis[2] = { ToD(analytic.own.r0), ToD(analytic.own.r1) };
        double largest = 1e-30;
        for (int p = 0; p < 3; ++p) largest = std::max(largest, Len(ToD(RowAt(analytic, p, row))));
        Agreement a;
        a.largest = largest;
        for (double step = 1e-2; step >= 1e-9; step *= 0.1) {
            double worst = 0.0;
            for (int p = 0; p < 3; ++p) {
                for (int c = 0; c < 3; ++c) {
                    RowInputs plus = base, minus = base;
                    Comp(PointOf(plus, p), c) += step * segment;
                    Comp(PointOf(minus, p), c) -= step * segment;
                    const double numeric = (Values(plus, frozenBasis ? basis : nullptr).v[row] - Values(minus, frozenBasis ? basis : nullptr).v[row]) /
                        (2.0 * step * segment);
                    D3 exact = ToD(RowAt(analytic, p, row));
                    worst = std::max(worst, std::abs(numeric - Comp(exact, c)));
                }
            }
            worst /= largest;
            if (worst < a.best) {
                a.best = worst;
                a.bestStep = step;
            }
            if (std::abs(step - 1e-6) < 1e-12) a.typical = worst;
        }
        return a;
    }

    // Three points: segment i-2 along `first`, segment i-1 turned from it by `joint` radians (in a plane, then a little
    // out of it), length l; the rest shape has its own turn `restJoint`. The frames are adapted to these segments (each
    // frame's direction is its segment's), with a twist of their own, or (`adapted` false) to segments 6 degrees away,
    // as frames are after a substep's integration has moved the points.
    RowInputs Joint(double joint, double restJoint, double offDegrees, double l)
    {
        RowInputs in;
        const D3 first = Unit(D3{ 0.3, 0.2, 1.0 }, D3{ 0, 0, 1 });
        D3 side, up;
        Across(first, side, up);
        const D3 second = Unit(first * std::cos(joint) + side * (std::sin(joint) * 0.96) + up * (std::sin(joint) * 0.28), first);
        in.grand = D3{ 0.01, 0.02, -0.03 };
        in.parent = in.grand + first * l;
        in.x = in.parent + second * (l * 1.003);
        // Rest directions in groom space: a different orientation, with the rest turn.
        in.restBefore = Unit(D3{ -0.2, 1.0, 0.1 }, D3{ 0, 1, 0 });
        D3 rs, ru;
        Across(in.restBefore, rs, ru);
        in.rest = Unit(in.restBefore * std::cos(restJoint) + rs * std::sin(restJoint), in.restBefore);
        in.restOffset = in.rest * l;
        in.bendShift = D3{ 1.0e-4, -2.0e-4, 0.5e-4 } * (l / 0.01);
        in.lengthShift = 1.0e-6;
        in.restTwist = 0.02;
        D3 frameFirst = first, frameSecond = second;
        if (offDegrees > 0.0) {
            frameFirst = Rot(AxisAngle(Unit(Cross(first, D3{ 0.5, -0.7, 0.2 }), D3{ 1, 0, 0 }), offDegrees * kPi / 180.0), first);
            frameSecond = Rot(AxisAngle(Unit(Cross(second, D3{ -0.3, 0.2, 0.9 }), D3{ 1, 0, 0 }), offDegrees * kPi / 180.0), second);
        }
        in.frameBefore = Mul(AxisAngle(frameFirst, 0.4), Between(in.restBefore, frameFirst));
        in.frame = NextFrame(in.frameBefore, in.restBefore, in.rest, frameSecond, 0.07);
        return in;
    }

    void DerivativeChecks()
    {
        std::printf("rod S0: finite-difference checks of the solve's rows (double reference, central differences, steps 1e-2 .. 1e-9 of a segment)\n");
        const double l = 0.01;
        struct Config {
            const char* name;
            double joint;
            bool exact; // the rows are meant to be the exact derivative here
        };
        const Config configs[] = {
            { "nearly straight (0.5 deg)", 0.5 * kPi / 180.0, true },
            { "curved (45 deg)", 45.0 * kPi / 180.0, true },
            { "curved (90 deg)", 90.0 * kPi / 180.0, true },
            { "folding (135 deg)", 135.0 * kPi / 180.0, true },
            { "near-antiparallel (150 deg, fold guard)", 150.0 * kPi / 180.0, false },
            { "near-antiparallel (170 deg, fold guard)", 170.0 * kPi / 180.0, false },
            { "near-antiparallel (178 deg, fold guard)", 178.0 * kPi / 180.0, false },
        };
        const char* rowNames[4] = { "bend 0", "bend 1", "stretch", "twist" };
        for (const double off : { 0.0, 1.0, 6.0 }) {
            const bool adapted = off == 0.0;
            char frames[16];
            std::snprintf(frames, sizeof(frames), adapted ? "adapted" : "%.0f deg off", off);
            for (const Config& config : configs) {
                const RowInputs in = Joint(config.joint, 20.0 * kPi / 180.0, off, l);
                for (int row = 0; row < 4; ++row) {
                    const Agreement frozen = CheckRow(in, row, true, l);
                    const Agreement full = row < 2 ? CheckRow(in, row, false, l) : frozen;
                    std::printf("  %-8s frames %-10s %-42s rel. error %.2e at step %.0e (1e-6: %.2e), largest entry %.3f%s\n", rowNames[row], frames,
                        config.name, frozen.best, frozen.bestStep, frozen.typical, frozen.largest,
                        row < 2 ? (std::string("; with the across basis turning: ") + std::to_string(full.best)).c_str() : "");
                    const bool exactHere = row != 3 ? true : (config.exact && adapted);
                    if (frozen.best > 1.0e-3) {
                        std::printf("  FINDING: %s row disagrees with its finite difference (%s, frames %s): %.3e of its largest entry, %.3e absolute\n",
                            rowNames[row], config.name, frames, frozen.best, frozen.best * frozen.largest);
                    }
                    // Bend and stretch rows are exact derivatives of the frozen-basis value everywhere; the twist row
                    // (Bergou's holonomy) where the frames are adapted and the guard is not on.
                    if (row < 3) CHECK(frozen.best < 1.0e-3);
                    else if (exactHere) CHECK(frozen.best < 1.0e-3);
                }
            }
        }

        // The twist step: the bend energy's slope and curvature in a frame's turn about its segment (HairRodBendTwistLoad),
        // and a joint's twist against its two frames' turns (+1 for the frame after, -1 for the frame before).
        std::printf("rod S0: the twist step's derivatives\n");
        for (const Config& config : configs) {
            const RowInputs in = Joint(config.joint, 20.0 * kPi / 180.0, 0.0, l);
            const D3 d = Unit(in.parent - in.grand, D3{ 0, 0, 1 });
            const D3 o = Rot(in.frameBefore, in.restOffset + in.bendShift);
            const D3 s = in.x - in.parent;
            const double alpha = 1.0e-6;
            const auto energy = [&](double delta) {
                const D3 goal = Rot(AxisAngle(d, delta), o);
                const D3 across = Unit(goal, d);
                const D3 value = s - goal;
                const D3 perpendicular = value - across * Dot(across, value);
                return 0.5 * Dot(perpendicular, perpendicular) / alpha;
            };
            const HairRodTwistLoad load = HairRodBendTwistLoad(ToF(d), ToF(o), ToF(s), static_cast<float>(alpha), false);
            const HairRodTwistLoad exactLoad = HairRodBendTwistLoad(ToF(d), ToF(o), ToF(s), static_cast<float>(alpha), true);
            const double e = 1e-4;
            const double slope = (energy(e) - energy(-e)) / (2 * e);
            const double curvature = (energy(e) - 2 * energy(0) + energy(-e)) / (e * e);
            const double forceError = std::abs(load.force + slope) / std::max(std::abs(slope), 1e-12);
            std::printf("  bend load  %-42s force %.4e vs -dE/dturn %.4e (rel. %.2e); stiffness %.4e (Gauss-Newton), %.4e (exact, floored) vs "
                        "d2E/dturn2 %.4e\n", config.name, load.force, -slope, forceError, load.stiffness, exactLoad.stiffness, curvature);
            // S1: the exact curvature is the energy's second derivative wherever it is above its floor.
            if (curvature > 0.2 * load.stiffness) CHECK(std::abs(exactLoad.stiffness - curvature) <= 1.0e-2 * std::max(std::abs(curvature), load.stiffness * 1e-3));
            if (forceError > 1e-3 && std::abs(slope) > 1e-6) {
                std::printf("  FINDING: HairRodBendTwistLoad's force is not -dE/dturn (%s): %.3e\n", config.name, forceError);
            }
            // Twist against the frames' turns.
            const D3 direction = Unit(in.x - in.parent, D3{ 0, 0, 1 });
            const double base = TwistAngle(in.frameBefore, in.restBefore, in.frame, in.rest, direction);
            const double t = 1e-6;
            const double after = (TwistAngle(in.frameBefore, in.restBefore, Mul(AxisAngle(direction, t), in.frame), in.rest, direction) - base) / t;
            const double before = (TwistAngle(Mul(AxisAngle(d, t), in.frameBefore), in.restBefore, in.frame, in.rest, direction) - base) / t;
            const float baseF = HairRodTwistAngle(ToF(in.frameBefore), ToF(in.restBefore), ToF(in.frame), ToF(in.rest), ToF(direction));
            const float afterF = (HairRodTwistAngle(ToF(in.frameBefore), ToF(in.restBefore), ToF(Mul(AxisAngle(direction, 1e-3), in.frame)), ToF(in.rest),
                ToF(direction)) - baseF) / 1e-3f;
            std::printf("  twist      %-42s d twist / d turn after %.6f, before %.6f (rows assume +1, -1); float twist angle %.6f vs double %.6f, slope %.4f\n",
                config.name, after, before, baseF, base, afterF);
            CHECK(std::abs(after - 1.0) < 1e-3);
            CHECK(std::abs(base - baseF) < 1e-4);
            if (std::abs(before + 1.0) > 1e-3) {
                std::printf("  FINDING: a joint's twist does not turn by -1 with the frame before it (%s): %.6f\n", config.name, before);
            }
        }
    }

    // The energy of a whole strand in double (frames held as given and carried by time-parallel transport, the bend
    // across the goal's own basis) against the analytic gradient the solve uses: sum over rows of value / compliance times
    // the row's gradient. Returns the largest error over the largest gradient component.
    void EnergyGradientCheck()
    {
        const int n = 12;
        const double l = 0.01;
        const double bendAlpha = 1.0e-6, twistRatio = 0.7, stretchAlpha = HAIR_ROD_STRETCH_COMPLIANCE;
        std::vector<D3> rest(n), x(n);
        for (int j = 0; j < n; ++j) {
            const double s = j * l;
            rest[j] = D3{ 0.004 * std::sin(2 * kPi * s / 0.05), -s, 0.003 * std::cos(2 * kPi * s / 0.04) };
        }
        for (int j = 0; j < n; ++j) {
            const double u = static_cast<double>(j) / (n - 1);
            x[j] = rest[j] + D3{ 0.01 * u * u, 0.004 * std::sin(5 * u), -0.006 * u } * (j >= 2 ? 1.0 : 0.0);
        }
        // Frames: parallel transported along a configuration a little away from x (as after integration), twisted.
        std::vector<DQ> frames(n - 1);
        std::vector<D3> restDir(n - 1);
        for (int k = 0; k + 1 < n; ++k) restDir[k] = Unit(rest[k + 1] - rest[k], D3{ 0, -1, 0 });
        std::vector<D3> nearby = x;
        for (int j = 2; j < n; ++j) nearby[j] = nearby[j] + D3{ 0.0004 * std::sin(3.0 * j), 0.0003 * std::cos(2.0 * j), 0.0002 };
        frames[0] = Between(restDir[0], Unit(nearby[1] - nearby[0], restDir[0]));
        for (int k = 1; k + 1 < n; ++k) frames[k] = NextFrame(frames[k - 1], restDir[k - 1], restDir[k], Unit(nearby[k + 1] - nearby[k], restDir[k]), 0.01 * k);
        const auto inputs = [&](const std::vector<D3>& p, int i) {
            RowInputs in;
            in.grand = p[i - 2];
            in.parent = p[i - 1];
            in.x = p[i];
            in.frameBefore = frames[i - 2];
            in.frame = frames[i - 1];
            in.restBefore = restDir[i - 2];
            in.rest = restDir[i - 1];
            in.restOffset = rest[i] - rest[i - 1];
            in.restTwist = 0.0;
            return in;
        };
        const auto energy = [&](const std::vector<D3>& p, bool frozen, const std::vector<std::array<D3, 2>>* bases) {
            double e = 0.0;
            for (int i = 2; i < n; ++i) {
                const RowValues v = Values(inputs(p, i), frozen ? (*bases)[i].data() : nullptr);
                e += 0.5 * (v.v[0] * v.v[0] + v.v[1] * v.v[1]) / bendAlpha + 0.5 * v.v[2] * v.v[2] / stretchAlpha +
                    0.5 * v.v[3] * v.v[3] / (bendAlpha / twistRatio);
            }
            return e;
        };
        std::vector<std::array<D3, 2>> bases(n);
        std::vector<D3> gradient(n);
        for (int i = 2; i < n; ++i) {
            const HairRodRows rows = AnalyticRows(inputs(x, i));
            bases[i] = { ToD(rows.own.r0), ToD(rows.own.r1) };
            const RowValues v = Values(inputs(x, i), bases[i].data());
            const double scaled[4] = { v.v[0] / bendAlpha, v.v[1] / bendAlpha, v.v[2] / stretchAlpha, v.v[3] / (bendAlpha / twistRatio) };
            for (int p = 0; p < 3; ++p) {
                for (int r = 0; r < 4; ++r) gradient[i - 2 + p] = gradient[i - 2 + p] + ToD(RowAt(rows, p, r)) * scaled[r];
            }
        }
        double largest = 0.0, errorFrozen = 0.0, errorFull = 0.0;
        for (int j = 2; j < n; ++j) largest = std::max(largest, Len(gradient[j]));
        for (int j = 2; j < n; ++j) {
            for (int c = 0; c < 3; ++c) {
                const double step = 1e-7;
                std::vector<D3> plus = x, minus = x;
                Comp(plus[j], c) += step;
                Comp(minus[j], c) -= step;
                const double numericFrozen = (energy(plus, true, &bases) - energy(minus, true, &bases)) / (2 * step);
                const double numericFull = (energy(plus, false, nullptr) - energy(minus, false, nullptr)) / (2 * step);
                D3 g = gradient[j];
                errorFrozen = std::max(errorFrozen, std::abs(numericFrozen - Comp(g, c)));
                errorFull = std::max(errorFull, std::abs(numericFull - Comp(g, c)));
            }
        }
        std::printf("rod S0: whole-strand energy gradient (12 points, wavy rest, pulled out of shape, frames 0.4 mm off): analytic vs finite "
                    "differences %.2e of its largest component (bend basis held), %.2e (basis turning with the goal)\n",
            errorFrozen / largest, errorFull / largest);
        CHECK(errorFrozen / largest < 1.0e-3);
    }

    // ---------------------------------------------------------------------------------------------------------------
    // The single-strand physics suite.

    struct Material {
        double E = 3.5e9, radius = 40e-6, density = 1300.0, poisson = 0.4;
        double Area() const { return kPi * radius * radius; }
        double I() const { return kPi * std::pow(radius, 4) / 4.0; }
        double EI() const { return E * I(); }
        double GJ() const { return E / (2.0 * (1.0 + poisson)) * 2.0 * I(); }
        double RhoA() const { return density * Area(); }
        double RodBendCompliance() const { return RhoA() / EI() * 1.0e-8; } // at 1 cm
        double TwistRatio() const { return GJ() / EI(); }
    };

    // The fibre of the same modulus and density whose rod_bend_compliance this is: 4 rho / (E r^2) * 1e-8 = compliance.
    Material FibreOf(double rodBendCompliance)
    {
        Material m;
        m.radius = std::sqrt(4.0 * m.density * 1.0e-8 / (m.E * rodBendCompliance));
        return m;
    }

    // A straight strand along +x from the origin, `segments` long segments over `length`, at rest.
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
        strand.frames.assign(n - 1, HairQuatIdentity());
        ResetFrames(strand);
        return strand;
    }

    RodSettings PhysicsSettings(const Material& m)
    {
        RodSettings s;
        s.bendCompliance = static_cast<float>(m.RodBendCompliance());
        s.twistRatio = static_cast<float>(m.TwistRatio());
        s.shapeCompliance = 0.0f;
        s.gravity = Float3{};
        s.restForces = false;
        s.head = false;
        s.damping = 3.0f;
        return s;
    }

    // `current`'s substep (hairSimulate.hlsl, HAIR_SOLVER_CURRENT) without colliders: kinematic root, integrate (drag at
    // `damping`, gravity, the tip load), the shape pull, one bend sweep from the root, the exact stretch solve three times.
    void CurrentSubstep(Strand& strand, const RodSettings& s, float bendCompliance)
    {
        const int n = static_cast<int>(strand.x.size());
        const float h = s.substepSeconds;
        for (int j = 0; j < 2; ++j) {
            strand.previous[j] = strand.x[j];
            strand.x[j] = strand.rigid[j];
        }
        const float drag = 1.0f - std::exp(-s.damping * h);
        for (int j = 2; j < n; ++j) {
            Float3 step = strand.x[j] - strand.previous[j];
            step = step - step * drag;
            strand.previous[j] = strand.x[j];
            strand.x[j] = strand.x[j] + step + (s.gravity + (j == n - 1 ? s.tipLoad : Float3{})) * (h * h);
        }
        for (int j = 2; j < n && s.shapeCompliance > 0.0f; ++j) {
            const float u = static_cast<float>(j) / static_cast<float>(n - 1);
            const float c = s.shapeCompliance * u * u / (h * h);
            strand.x[j] = strand.x[j] + (strand.rigid[j] - strand.x[j]) * (1.0f / (1.0f + c));
        }
        const float compliance = bendCompliance / (h * h);
        for (int i = 2; i < n; ++i) {
            const Float3 restDirection = HairSfNormalize(strand.rigid[i - 1] - strand.rigid[i - 2], strand.normal);
            const Float3 parentSegment = strand.x[i - 1] - strand.x[i - 2];
            const float parentLength = std::max(Length(parentSegment), 1.0e-9f);
            const Float3 direction = HairSfNormalize(parentSegment, restDirection);
            const Float3 offset = HairSfRotateBetween(restDirection, direction, strand.rigid[i] - strand.rigid[i - 1]);
            const float parentWeight = i > 2 ? 1.0f : 0.0f;
            const float grandWeight = i > 3 ? 1.0f : 0.0f;
            const float turn = Length(offset) / parentLength;
            const Float3 multiplier = (strand.x[i - 1] + offset - strand.x[i]) *
                (1.0f / (1.0f + parentWeight * (1.0f + turn) * (1.0f + turn) + grandWeight * turn * turn + compliance));
            const Float3 turned = Cross(Cross(offset, multiplier), direction) * (1.0f / parentLength);
            strand.x[i] = strand.x[i] + multiplier;
            strand.x[i - 1] = strand.x[i - 1] - (multiplier + turned) * parentWeight;
            strand.x[i - 2] = strand.x[i - 2] + turned * grandWeight;
        }
        for (int pass = 0; pass < 3; ++pass) StretchSolve(strand);
    }

    enum class Solver { Rod, Current, Cosserat };

    // The cosserat solver's settings the suite runs, and its substep (environment overrides in RunHairRodPhysicsTests).
    CosseratSettings g_cosserat;
    float g_cosseratSubstep = 1.0f / 240.0f;
    bool g_cosseratOnly = false;

    struct Stepper {
        Solver solver;
        RodSettings settings;
        float currentBend = 0.0f; // current's bend_compliance for this strand's segments
        CosseratSettings cosserat = g_cosserat;
        void operator()(Strand& strand) const
        {
            if (solver == Solver::Rod) Substep(strand, settings, Float3{});
            else if (solver == Solver::Cosserat) CosseratSubstep(strand, settings, cosserat, Float3{});
            else CurrentSubstep(strand, settings, currentBend);
        }
    };

    double TipY(const Strand& strand) { return strand.x.back().y; }

    // Joint twists summed from the root to the tip: the tip frame's turn against the root's, for a straight strand.
    double TotalTwist(const Strand& strand)
    {
        double total = 0.0;
        for (std::size_t k = 1; k < strand.frames.size(); ++k) {
            const Float3 direction = HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal);
            total += HairRodTwistAngle(strand.frames[k - 1], RestDirection(strand, static_cast<int>(k - 1)), strand.frames[k],
                RestDirection(strand, static_cast<int>(k)), direction);
        }
        return total;
    }

    bool Finite(const Strand& strand)
    {
        for (const Float3& p : strand.x)
            if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) return false;
        return true;
    }

    // Runs `seconds` and returns false if the strand stops being finite.
    bool Run(Strand& strand, const Stepper& step, double seconds, std::vector<double>* tip = nullptr)
    {
        const int steps = static_cast<int>(seconds / step.settings.substepSeconds + 0.5);
        for (int k = 0; k < steps; ++k) {
            step(strand);
            if (tip) tip->push_back(TipY(strand));
        }
        return Finite(strand);
    }

    // The first mode's frequency and damping ratio from the tip's motion about 0: the mean period between upward zero
    // crossings, and the decay of successive peaks.
    void Oscillation(const std::vector<double>& y, double h, double& frequency, double& dampingRatio)
    {
        std::vector<double> crossings, peaks;
        for (std::size_t k = 1; k < y.size(); ++k) {
            if (y[k - 1] < 0.0 && y[k] >= 0.0) crossings.push_back((k - 1 + y[k - 1] / (y[k - 1] - y[k])) * h);
        }
        for (std::size_t k = 1; k + 1 < y.size(); ++k) {
            if (y[k] < y[k - 1] && y[k] <= y[k + 1]) peaks.push_back(-y[k]); // the downward extremes
        }
        frequency = crossings.size() >= 2 ? (crossings.size() - 1) / (crossings.back() - crossings.front()) : 0.0;
        dampingRatio = 0.0;
        if (peaks.size() >= 3 && peaks[0] > 0.0 && peaks.back() > 0.0) {
            dampingRatio = std::log(peaks[0] / peaks.back()) / (2.0 * kPi * (peaks.size() - 1));
        }
    }

    struct PhysicsRow {
        double tipLoad = 0.0, uniformLoad = 0.0, frequency = 0.0, damping = 0.0, torsion = 0.0, objectivity = 0.0, control = 0.0;
        bool torsionMeasured = false;
    };

    PhysicsRow MeasureStrand(Solver solver, int segments, const Material& m, double length, float shapeCompliance, float twistRatio)
    {
        PhysicsRow row;
        const double l = length / segments;
        const double mass = m.RhoA() * l; // what each unit point mass stands for
        Stepper step{ solver, PhysicsSettings(m), static_cast<float>(m.RhoA() / m.EI() * std::pow(l, 4)) };
        step.settings.shapeCompliance = shapeCompliance;
        step.settings.twistRatio = twistRatio > 0.0f ? twistRatio : step.settings.twistRatio;
        if (solver == Solver::Cosserat) step.settings.substepSeconds = g_cosseratSubstep;

        // Cantilever, tip load F (1 mm in theory), no gravity: settle with drag.
        const double target = 1.0e-3;
        const double force = 3.0 * m.EI() * target / std::pow(length, 3);
        Strand strand = StraightStrand(segments, length);
        Stepper loaded = step;
        loaded.settings.damping = 20.0f;
        loaded.settings.tipLoad = Float3{ 0.0f, static_cast<float>(-force / mass), 0.0f };
        CHECK(Run(strand, loaded, 10.0));
        row.tipLoad = -TipY(strand) / target;

        // Uniform load q per unit mass (1 mm in theory: q rho A L^4 / (8 EI)), then released with no drag: the first mode.
        strand = StraightStrand(segments, length);
        const double q = 8.0 * target * m.EI() / (m.RhoA() * std::pow(length, 4));
        loaded.settings.tipLoad = Float3{};
        loaded.settings.gravity = Float3{ 0.0f, static_cast<float>(-q), 0.0f };
        CHECK(Run(strand, loaded, 10.0));
        row.uniformLoad = -TipY(strand) / target;
        Stepper free = step;
        free.settings.damping = 0.0f;
        std::vector<double> tip;
        CHECK(Run(strand, free, 6.0, &tip));
        const double theory = 1.8751 * 1.8751 / (2.0 * kPi) * std::sqrt(m.EI() / (m.RhoA() * std::pow(length, 4)));
        double frequency, damping;
        Oscillation(tip, step.settings.substepSeconds, frequency, damping);
        row.frequency = frequency / theory;
        row.damping = damping;

        // Pure torsion (rod and cosserat): a torque on the tip frame, theta = tau L / GJ (0.1 rad in theory).
        if (solver == Solver::Rod || solver == Solver::Cosserat) {
            strand = StraightStrand(segments, length);
            const double angle = 0.1;
            const double torque = m.GJ() * angle / length;
            Stepper twisted = step;
            twisted.settings.tipTorque = static_cast<float>(torque / mass);
            CHECK(Run(strand, twisted, 0.25));
            row.torsion = TotalTwist(strand) / angle;
            row.torsionMeasured = true;
        }

        // Objectivity: the tip-loaded strand at rest in its bent shape, then everything (points, frames, root, the load's
        // direction) moved by one rigid motion; with the shape pull off it must stay in the moved shape.
        strand = StraightStrand(segments, length);
        loaded.settings.gravity = Float3{};
        loaded.settings.tipLoad = Float3{ 0.0f, static_cast<float>(-force / mass), static_cast<float>(0.5 * force / mass) };
        CHECK(Run(strand, loaded, 10.0));
        {
            // The control: the same 2 s without the motion (what is left of the settle).
            Strand still = strand;
            CHECK(Run(still, loaded, 2.0));
            for (std::size_t j = 0; j < strand.x.size(); ++j) row.control = std::max(row.control, static_cast<double>(Length(still.x[j] - strand.x[j])));
        }
        const HairQuat turn = HairQuatAxisAngle(Normalize(Float3{ 0.3f, 1.0f, 0.5f }), 70.0f * static_cast<float>(kPi) / 180.0f);
        const Float3 move{ 0.1f, -0.2f, 0.05f };
        std::vector<Float3> expected(strand.x.size());
        for (std::size_t j = 0; j < strand.x.size(); ++j) {
            expected[j] = HairQuatRotate(turn, strand.x[j]) + move;
            strand.previous[j] = HairQuatRotate(turn, strand.previous[j]) + move;
            strand.x[j] = expected[j];
        }
        for (HairQuat& frame : strand.frames) frame = HairQuatNormalize(HairQuatMul(turn, frame));
        strand.root = strand.previousRoot = turn;
        strand.offset = move;
        for (std::size_t j = 0; j < strand.rest.size(); ++j) strand.rigid[j] = HairQuatRotate(turn, strand.rest[j]) + move;
        Stepper moved = loaded;
        moved.settings.tipLoad = HairQuatRotate(turn, loaded.settings.tipLoad);
        CHECK(Run(strand, moved, 2.0));
        for (std::size_t j = 0; j < strand.x.size(); ++j) row.objectivity = std::max(row.objectivity, static_cast<double>(Length(strand.x[j] - expected[j])));
        return row;
    }

    void PhysicsSuite()
    {
        const Material m;
        const double length = 0.10;
        std::printf("rod S0: physics suite. Material E %.2g Pa, r %.0f um, rho %.0f kg/m^3, nu %.1f: EI %.4e N m^2, GJ %.4e N m^2, rho A %.4e kg/m;\n"
                    "  rod_bend_compliance %.4e s^2 (the default 1e-6 is this fibre at r = %.0f um), rod_twist_ratio %.4f. Strand %.0f cm, 4 substeps "
                    "of 1/240 s.\n",
            m.E, m.radius * 1e6, m.density, m.poisson, m.EI(), m.GJ(), m.RhoA(), m.RodBendCompliance(),
            std::sqrt(4.0 * m.density * 1e-8 / (m.E * 1.0e-6)) * 1e6, m.TwistRatio(), length * 100);
        std::printf("  theory: tip load 1 mm (F L^3 / 3EI), uniform load 1 mm (q rho A L^4 / 8EI), f1 %.4f Hz (1.8751^2 sqrt(EI / rho A L^4) / 2 pi), "
                    "torsion 0.1 rad (tau L / GJ)\n",
            1.8751 * 1.8751 / (2.0 * kPi) * std::sqrt(m.EI() / (m.RhoA() * std::pow(length, 4))));
        std::printf("  %-34s %8s %10s %10s %8s %8s %8s %12s %12s\n", "solver", "segments", "tip load", "uniform", "f1", "zeta", "torsion", "objectivity",
            "(control)");
        struct Variant {
            const char* name;
            Solver solver;
            float shape;
            Material material;
            float twistRatio;
        };
        const Variant variants[] = {
            { "rod, pull off", Solver::Rod, 0.0f, m, static_cast<float>(m.TwistRatio()) },
            { "rod, pull 0.005 (default)", Solver::Rod, 0.005f, m, static_cast<float>(m.TwistRatio()) },
            { "rod, defaults (bend 1e-6, 0.7, 0.005)", Solver::Rod, 0.005f, FibreOf(1.0e-6), 0.7f },
            { "current, pull off", Solver::Current, 0.0f, m, 0.0f },
            { "current, pull 0.01 (default)", Solver::Current, 0.01f, m, 0.0f },
            { "cosserat, pull off", Solver::Cosserat, 0.0f, m, 0.0f },
            { "cosserat, pull 0.005", Solver::Cosserat, 0.005f, m, 0.0f },
        };
        for (const Variant& variant : variants) {
            if (g_cosseratOnly && variant.solver != Solver::Cosserat) continue;
            for (int segments : { 8, 16, 32, 64 }) {
                const PhysicsRow row = MeasureStrand(variant.solver, segments, variant.material, length, variant.shape, variant.twistRatio);
                char torsion[32];
                if (row.torsionMeasured) std::snprintf(torsion, sizeof(torsion), "%.4f", row.torsion);
                else std::snprintf(torsion, sizeof(torsion), "n/a");
                std::printf("  %-34s %8d %10.4f %10.4f %8.4f %8.5f %8s %10.2e m %10.2e m\n", variant.name, segments, row.tipLoad, row.uniformLoad,
                    row.frequency, row.damping, torsion, row.objectivity, row.control);
            }
        }
        std::printf("  (tip load, uniform, f1 and torsion as a share of theory; zeta the damping ratio of the free oscillation with no drag; "
                    "objectivity the largest drift in 2 s after a rigid motion of the bent strand, control the same without the motion; the defaults' row is "
                    "against the theory of the fibre their bend compliance stands for, r %.0f um)\n", FibreOf(1.0e-6).radius * 1e6);
    }

    // ---------------------------------------------------------------------------------------------------------------
    // Replaying a GPU trace (hair.trace, hair_stress.cs HAIR_STRESS_TRACE) on the CPU reference: HAIR_ROD_REPLAY=<trace
    // file> with HAIR_ROD_REPLAY_GROOM (straight, wavy, curly, combed, shoulder: hair_stress.cs's grooms, built here as the
    // runtime builds them), HAIR_ROD_REPLAY_YAW (the head's yaw in degrees while traced), HAIR_ROD_REPLAY_PULL (the rod's
    // shape pull) and HAIR_ROD_REPLAY_FROM (the substep to start from). It starts the CPU substep from the traced guide's
    // state (positions, velocities, frames), compares the next substeps with the GPU's, then runs on for 4 s with the
    // contacts held in the solve (the GPU's way) and with them only projected after it, and prints how fast the guide
    // still moves. Not part of the test run.

    struct TraceFile {
        std::uint32_t state = 0, instance = 0, rank = 0, points = 0, substeps = 0;
        std::vector<float> rows; // [substep][point][8][4]
        const float* Row(std::uint32_t substep, std::uint32_t point, std::uint32_t slot) const
        {
            return rows.data() + ((static_cast<std::size_t>(substep) * points + point) * 8u + slot) * 4u;
        }
    };

    bool ReadTrace(const char* path, TraceFile& trace)
    {
        std::ifstream file(path, std::ios::binary);
        if (!file) return false;
        std::vector<char> bytes((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        if (bytes.size() < 8u + 32u) return false;
        std::uint32_t header[8];
        std::memcpy(header, bytes.data() + 8, sizeof(header));
        trace.state = header[0];
        trace.instance = header[1];
        trace.rank = header[2];
        trace.points = header[3];
        const std::size_t available = (bytes.size() - 40u) / (16u * 8u * std::max<std::uint32_t>(trace.points, 1u));
        trace.substeps = static_cast<std::uint32_t>(std::min<std::size_t>(header[4], available));
        trace.rows.resize(static_cast<std::size_t>(trace.substeps) * trace.points * 32u);
        std::memcpy(trace.rows.data(), bytes.data() + 40, trace.rows.size() * sizeof(float));
        return trace.points >= 3u;
    }

    void ReplayTrace(const char* path)
    {
        TraceFile trace;
        if (!ReadTrace(path, trace)) {
            std::printf("replay: cannot read trace %s\n", path);
            return;
        }
        const std::string groomName = std::getenv("HAIR_ROD_REPLAY_GROOM") ? std::getenv("HAIR_ROD_REPLAY_GROOM") : "straight";
        const float yaw = std::getenv("HAIR_ROD_REPLAY_YAW") ? static_cast<float>(std::atof(std::getenv("HAIR_ROD_REPLAY_YAW"))) : 40.0f;
        const float pull = std::getenv("HAIR_ROD_REPLAY_PULL") ? static_cast<float>(std::atof(std::getenv("HAIR_ROD_REPLAY_PULL"))) : 0.005f;
        const std::uint32_t from = std::getenv("HAIR_ROD_REPLAY_FROM") ? static_cast<std::uint32_t>(std::atoi(std::getenv("HAIR_ROD_REPLAY_FROM"))) : 0u;
        // hair_stress.cs's grooms, in the head's mesh space (the 0.5 sphere), the entity scaled by 0.18.
        const float headScale = 0.18f;
        ProceduralGroomSettings g;
        g.strandCount = 20000u;
        g.capRadius = 0.5f;
        g.droop = 6.0f;
        g.rootWidth = 80e-6f / headScale;
        g.tipWidth = 40e-6f / headScale;
        g.strandLength = 0.25f / headScale;
        g.pointsPerStrand = 33u;
        std::uint32_t maxLevel = 5u;
        if (groomName == "straight") g.seed = 11u;
        else if (groomName == "wavy") { g.seed = 12u; g.style = ProceduralHairStyle::Wavy; g.waveAmplitude = 0.006f / headScale; g.waveCount = 5.0f; }
        else if (groomName == "curly") { g.seed = 13u; g.style = ProceduralHairStyle::Curly; g.waveAmplitude = 0.005f / headScale; g.waveCount = 8.0f; g.pointsPerStrand = 65u; maxLevel = 6u; }
        else if (groomName == "combed" || groomName == "shoulder") {
            g.seed = groomName == "combed" ? 14u : 15u;
            g.strandLength = (groomName == "combed" ? 0.25f : 0.40f) / headScale;
            g.exitAngleRadians = (groomName == "combed" ? 15.0f : 20.0f) * static_cast<float>(kPi) / 180.0f;
            g.combDirection = Float3{ 0.0f, -0.4f, 1.0f };
        }
        g.waveAmplitude = g.style == ProceduralHairStyle::Straight ? 0.0f : g.waveAmplitude;
        // A groom with the body is laid over it (step S3: hair_stress.cs's obstacles, in the head's mesh space).
        const bool body = groomName == "shoulder" || (std::getenv("HAIR_ROD_REPLAY_BODY") && std::string(std::getenv("HAIR_ROD_REPLAY_BODY")) == "1");
        if (body) {
            const float m = 1.0f / headScale;
            g.obstacles.push_back({ Float3{ 0.0f, -0.45f, 0.0f }, Float3{ 0.0f, -1.6f, 0.0f }, 0.28f });
            g.obstacles.push_back({ Float3{ -0.17f * m, -0.26f * m, 0.0f }, Float3{ 0.17f * m, -0.26f * m, 0.0f }, 0.05f * m });
            g.obstacles.push_back({ Float3{ 0.0f, -0.36f * m, 0.0f }, Float3{ 0.0f, -0.66f * m, 0.0f }, 0.13f * m });
        }
        GroomBuildSettings build;
        build.maxVertexLevel = maxLevel;
        BuiltGroom groom;
        std::string error;
        if (!BuildGroom(GenerateGroomOnSphereCap(g), nullptr, build, groom, &error) || trace.rank >= groom.GuideCount()) {
            std::printf("replay: cannot build the groom (%s)\n", error.c_str());
            return;
        }
        std::size_t row = 0u;
        for (std::uint32_t rank = 0; rank < trace.rank; ++rank) {
            const HairStrandRecord& record = groom.strands[groom.guideStrandIndices[rank]];
            row += HairStrandPointCount(groom.clusters[record.clusterIndex].vertexLevel);
        }
        const std::uint32_t strandIndex = groom.guideStrandIndices[trace.rank];
        const HairStrandRecord& record = groom.strands[strandIndex];
        const HairClusterHeader& cluster = groom.clusters[record.clusterIndex];
        const std::uint32_t count = HairStrandPointCount(cluster.vertexLevel);
        if (count != trace.points) {
            std::printf("replay: guide %u has %u points here, %u in the trace: not the same groom\n", trace.rank, count, trace.points);
            return;
        }
        Strand strand;
        for (std::uint32_t i = 0; i < count; ++i) strand.rest.push_back(DecodeHairPointPosition(cluster, groom.points[record.pointOffset + i]) * headScale);
        strand.rod = UnpackRodRest(std::span<const HairGuideRodRest>(groom.guideRodRest).subspan(row, count));
        for (float& twist : strand.rod.twists) twist *= headScale; // hairRod.hlsli: rest.twist * p.scale
        strand.normal = groom.rootBindings[strandIndex].restNormal;
        const Float3 center{ 0.0f, 1.6f, 0.0f };
        RodSettings settings;
        settings.shapeCompliance = pull;
        // The body capsules: hair_stress.cs's shoulder groom has them, and HAIR_STRESS_BODY=1 adds them to any.
        settings.body = body;
        // HAIR_ROD_REPLAY_PLAIN=1: the plain rest state (hair.sim rod_sag_free false).
        settings.restForces = !(std::getenv("HAIR_ROD_REPLAY_PLAIN") && std::string(std::getenv("HAIR_ROD_REPLAY_PLAIN")) == "1");
        const HairQuat root = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, yaw * static_cast<float>(kPi) / 180.0f);
        const auto start = [&](std::uint32_t k) {
            Strand s = strand;
            s.x.resize(count);
            s.previous.resize(count);
            s.rigid.resize(count);
            s.frames.resize(count - 1u);
            for (std::uint32_t i = 0; i < count; ++i) {
                const float* end = trace.Row(k, i, 3u);
                const float* previous = trace.Row(k, i, 4u);
                s.x[i] = Float3{ end[0], end[1], end[2] } - center;
                s.previous[i] = Float3{ previous[0], previous[1], previous[2] } - center;
                if (i + 1u < count) {
                    const float* q = trace.Row(k, i, 7u);
                    s.frames[i] = HairQuatMake(Float3{ q[0], q[1], q[2] }, q[3]);
                }
            }
            s.root = s.previousRoot = root;
            Turn(s, root);
            s.previousRoot = root;
            s.reaction.assign(count, 0.0f);
            // Since step S3 hair_stress.cs's body is an entity of its own that the head turns on: it stays at the home pose.
            s.hasBody = body;
            return s;
        };
        // How well the rigid pose explains the kinematic points (the yaw is right).
        Strand first = start(from);
        std::printf("replay: %s guide %u (%u points), %u substeps traced, from substep %u; root points off their rigid pose by %.2e m\n", groomName.c_str(),
            trace.rank, count, trace.substeps, from, std::max(Length(first.x[0] - first.rigid[0]), Length(first.x[1] - first.rigid[1])));
        // Fidelity: the CPU's next substeps against the GPU's (close only when the trace is of the solver as it is now).
        Strand cpu = first;
        for (std::uint32_t k = from + 1u; k < std::min(trace.substeps, from + 65u); ++k) {
            Substep(cpu, settings, Float3{});
            float worst = 0.0f;
            for (std::uint32_t i = 0; i < count; ++i) {
                const float* end = trace.Row(k, i, 3u);
                worst = std::max(worst, Length(cpu.x[i] - (Float3{ end[0], end[1], end[2] } - center)));
            }
            const std::uint32_t n = k - from;
            if (n == 1u || n == 4u || n == 16u || n == 64u) std::printf("  after %2u substeps the CPU is %.3e m from the GPU (largest point)\n", n, worst);
        }
        // Run on, 4 s, the solver as it is (unilateral contact, frames carried, twist to equilibrium) and variants.
        const char* names[] = { "as built (unilateral, carried, twist to equilibrium):", "bilateral contact (stage 2's lock):",
            "bilateral, frames not carried, one twist step:", "contacts only projected after the solve:", "twist 100 times weaker:",
            "pull 0.0025:", "pull 0:", "no friction:", "one twist step a substep:", "frames not carried:",
            "stage 2 (bilateral, not carried, one Gauss-Newton step, its friction):", "stage 2 with Coulomb friction:",
            "stage 2 with unilateral contact:", "stage 2 with frames carried and twist to equilibrium:", "as built with stage 2's friction:",
            "stage 2, its friction without the 0.5 mm band:", "stage 2, its friction keeping inward velocity:", "stage 2, its friction only inward:",
            "stage 2, no friction at all:", "step S1's friction (no static friction in the solve):" };
        for (int variant = 0; variant < 20; ++variant) {
            Strand s = first;
            RodSettings v = settings;
            if (variant == 1) v.unilateral = false;
            if (variant == 2) {
                v.unilateral = false;
                v.carryFrames = false;
                v.twistIterations = 1;
            }
            if (variant == 3) v.contactSolve = false;
            if (variant == 4) v.twistRatio *= 0.01f;
            if (variant == 5) v.shapeCompliance = 0.0025f;
            if (variant == 6) v.shapeCompliance = 0.0f;
            if (variant == 7) v.staticFriction = v.kineticFriction = 0.0f;
            if (variant == 8) v.twistIterations = 1;
            if (variant == 9) v.carryFrames = false;
            if (variant >= 10 && variant <= 13) {
                // Stage 2's solver: bilateral contact, frames not carried, one Gauss-Newton twist step, its friction.
                v.unilateral = false;
                v.carryFrames = false;
                v.twistIterations = 1;
                v.legacyFriction = 0.3f;
            }
            if (variant == 11) v.legacyFriction = 0.0f;
            if (variant == 12) v.unilateral = true;
            if (variant == 13) {
                v.carryFrames = true;
                v.twistIterations = RodSettings{}.twistIterations;
            }
            if (variant == 14) v.legacyFriction = 0.3f;
            if (variant >= 15 && variant <= 18) {
                v.unilateral = false;
                v.carryFrames = false;
                v.twistIterations = 1;
                v.legacyFriction = 0.3f;
            }
            if (variant == 15) v.legacyBand = 0.0f;
            if (variant == 16) v.legacyInward = false;
            if (variant == 17) v.legacyFriction = 1.0e-6f;
            if (variant == 18) {
                v.legacyFriction = 0.0f;
                v.staticFriction = v.kineticFriction = 0.0f;
            }
            if (variant == 19) v.stickInSolve = false;
            double fastestEnd = 0.0, kinetic = 0.0, residual = 0.0;
            int contacts = 0, samples = 0, releases = 0, iterations = 0;
            const int steps = static_cast<int>(4.0f / v.substepSeconds);
            const bool watch = variant == 0 && std::getenv("HAIR_ROD_REPLAY_WATCH");
            int windowReleases = 0, windowSlips = 0;
            for (int k = 0; k < steps; ++k) {
                const SubstepStats stats = Substep(s, v, Float3{});
                releases += stats.releases;
                iterations += stats.iterations;
                residual = std::max(residual, static_cast<double>(stats.residual));
                windowReleases += stats.releases;
                windowSlips += stats.slips;
                if (watch && (k + 1) % 60 == 0) {
                    // Every 0.25 s: the fastest point, its gap to the nearest collider, and the contact events since.
                    std::uint32_t at = 2;
                    float fastest = 0.0f;
                    for (std::uint32_t i = 2; i < count; ++i) {
                        const float speed = Length(s.x[i] - s.previous[i]) / v.substepSeconds;
                        if (speed > fastest) { fastest = speed; at = i; }
                    }
                    std::printf("    t %.2f s: fastest point %u at %.1f mm/s, %.3f mm off the nearest collider; in contact:", (k + 1) * v.substepSeconds, at,
                        fastest * 1000.0f, NearestGap(s, s.x[at], v) * 1000.0f);
                    for (std::uint32_t i = 2; i < count; ++i) if (NearestGap(s, s.x[i], v) <= 1.0e-4f) std::printf(" %u", i);
                    std::printf("; %d releases (%d slides) in the window\n", windowReleases, windowSlips);
                    windowReleases = windowSlips = 0;
                }
                if (k >= steps - 240) {
                    for (std::uint32_t i = 2; i < count; ++i) {
                        const double speed = Length(s.x[i] - s.previous[i]) / v.substepSeconds;
                        fastestEnd = std::max(fastestEnd, speed);
                        kinetic += 0.5 * speed * speed;
                        contacts += NearestGap(s, s.x[i], v) <= kContactBand ? 1 : 0; // on a collider's surface, held or not
                    }
                    ++samples;
                }
            }
            std::printf("  %-72s last second: fastest point %.4f m/s, mean kinetic energy %.3e J/kg, %.1f points on a collider; "
                        "%d releases, %.2f twist steps a substep (largest last turn %.1e rad)%s\n",
                names[variant], fastestEnd, kinetic / samples, static_cast<double>(contacts) / samples, releases,
                static_cast<double>(iterations) / steps, residual, Finite(s) ? "" : " (NOT FINITE)");
        }
        // The same state under the cosserat solver (step S2): its frames are the rod's (groom rest space -> world), its
        // settings g_cosserat's (HAIR_COS_*), at HAIR_COS_SUBSTEPS substeps a frame (16 by default here).
        {
            Strand s = first;
            RodSettings v = settings;
            const int perRodStep = std::getenv("HAIR_COS_SUBSTEPS") ? std::max(std::atoi(std::getenv("HAIR_COS_SUBSTEPS")) / 4, 1) : 4;
            v.substepSeconds = settings.substepSeconds / static_cast<float>(perRodStep);
            CosseratSettings c = g_cosserat;
            if (!std::getenv("HAIR_COS_STRETCH")) c.stretchPasses = 1;
            // The traced velocity is a move over a rod substep: the same velocity over the cosserat substep.
            for (std::size_t i = 0; i < s.x.size(); ++i) s.previous[i] = s.x[i] - (first.x[i] - first.previous[i]) * (1.0f / static_cast<float>(perRodStep));
            double fastestEnd = 0.0, kinetic = 0.0;
            int samples = 0;
            const int steps = static_cast<int>(4.0f / v.substepSeconds);
            for (int k = 0; k < steps; ++k) {
                CosseratSubstep(s, v, c, Float3{});
                if (k >= steps - 240 * perRodStep) {
                    for (std::uint32_t i = 2; i < count; ++i) {
                        const double speed = Length(s.x[i] - s.previous[i]) / v.substepSeconds;
                        fastestEnd = std::max(fastestEnd, speed);
                        kinetic += 0.5 * speed * speed;
                    }
                    ++samples;
                }
            }
            std::printf("  %-72s last second: fastest point %.4f m/s, mean kinetic energy %.3e J/kg%s\n", "cosserat (S2), its settings:", fastestEnd,
                kinetic / samples, Finite(s) ? "" : " (NOT FINITE)");
        }
    }

} // namespace

int RunHairRodPhysicsTests()
{
    // The cosserat rows' settings, for sweeps: iterations, stretch ratio, stretch passes, exact lambda steps, substeps of
    // 1/60 s. HAIR_COS_SUITE=1 runs the cosserat rows of the physics suite alone.
    if (const char* v = std::getenv("HAIR_COS_ITERATIONS")) g_cosserat.iterations = std::atoi(v);
    if (const char* v = std::getenv("HAIR_COS_RATIO")) g_cosserat.stretchRatio = static_cast<float>(std::atof(v));
    if (const char* v = std::getenv("HAIR_COS_STRETCH")) g_cosserat.stretchPasses = std::atoi(v);
    if (const char* v = std::getenv("HAIR_COS_EXACT")) g_cosserat.exactSteps = std::atoi(v);
    if (const char* v = std::getenv("HAIR_COS_ADAPTIVE")) g_cosserat.adaptiveStart = std::atoi(v) != 0;
    if (const char* v = std::getenv("HAIR_COS_FUSED")) g_cosserat.fused = std::atoi(v) != 0;
    if (const char* v = std::getenv("HAIR_COS_ALTERNATE")) g_cosserat.alternate = std::atoi(v) != 0;
    if (const char* v = std::getenv("HAIR_COS_SUBSTEPS")) g_cosseratSubstep = 1.0f / (60.0f * static_cast<float>(std::max(std::atoi(v), 1)));
    if (const char* replay = std::getenv("HAIR_ROD_REPLAY")) {
        ReplayTrace(replay);
        return 0;
    }
    if (std::getenv("HAIR_COS_SUITE")) {
        g_cosseratOnly = true;
        PhysicsSuite();
        return g_failures;
    }
    DerivativeChecks();
    EnergyGradientCheck();
    PhysicsSuite();
    return g_failures;
}
