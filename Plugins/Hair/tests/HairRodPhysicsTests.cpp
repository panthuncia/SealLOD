// Step S0 of the simulation rework (docs/hair.md, "Cost and accuracy references"): a double-precision reference of the rod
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
#include "Hair/HairFileReader.h"
#include "Hair/HairRodShared.h"
#include "Hair/HairRuntimeGPUTypes.h"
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
    RowValues Values(const RowInputs& in, const D3* basis, bool fold = false)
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
        if (fold) {
            // Step S4c's fold-aware bend (HairMakeBendRowFold): r_k = l theta / |q| b_k . (s - o^ f).
            const D3 s = in.x - in.parent, unit = Unit(out.goal, parentDirection);
            const double f = Dot(unit, s);
            const D3 q = s - unit * f;
            const double Q = std::max(Len(q), 1.0e-4 * Len(s));
            const double rho = Len(in.restOffset) * std::atan2(Q, f) / Q;
            out.v[0] = rho * Dot(b0, q);
            out.v[1] = rho * Dot(b1, q);
        }
        out.v[2] = Len(in.x - in.parent) - Len(in.restOffset) + in.lengthShift;
        const D3 before = in.parent - in.grand, after = in.x - in.parent;
        const D3 directionBefore = Unit(before, restDirection);
        const D3 direction = Unit(after, Rot(in.frame, in.rest));
        const DQ carriedBefore = Transport(in.frameBefore, in.restBefore, directionBefore);
        const DQ carried = Transport(in.frame, in.rest, direction);
        out.v[3] = (TwistAngle(carriedBefore, in.restBefore, carried, in.rest, direction) - in.restTwist) * Len(in.restOffset);
        if (fold) {
            // Its twist energy times w (HairRodFoldWeight): the value times sqrt(w).
            const double open = 1.0 + Dot(before, after) / (Len(before) * Len(after));
            out.v[3] *= std::sqrt(std::min(1.0, std::max(open, 0.0) / static_cast<double>(HAIR_ROD_FOLD_GUARD_SMALL)));
        }
        return out;
    }

    // The solve's rows (since step S4e only the arc bend rows, HairMakeBendRowFold).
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
        const bool fold = true; // the arc rows (Values' fold form)
        const HairRodRows analytic = AnalyticRows(base);
        // The pair the rows hold: their own rows at the point are it (the fold-aware rows are not: theirs is the goal's pair).
        const RowValues pair = Values(base, nullptr, fold);
        const D3 basis[2] = { fold ? pair.b0 : ToD(analytic.own.r0), fold ? pair.b1 : ToD(analytic.own.r1) };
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
                    const double numeric = (Values(plus, frozenBasis ? basis : nullptr, fold).v[row] - Values(minus, frozenBasis ? basis : nullptr, fold).v[row]) /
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

    // A joint's twist against its two frames' turns (+1 for the frame after, -1 for the frame before), and the float twist
    // angle against the double one. (Step S0's checks of the Gauss-Newton bend rows and their frame load went with those
    // rows in step S4e; FoldDerivativeChecks checks the solve's rows.)
    void DerivativeChecks()
    {
        std::printf("rod S0: the twist step's derivatives\n");
        const double l = 0.01;
        struct Config {
            const char* name;
            double joint;
        };
        const Config configs[] = {
            { "nearly straight (0.5 deg)", 0.5 * kPi / 180.0 }, { "curved (45 deg)", 45.0 * kPi / 180.0 }, { "curved (90 deg)", 90.0 * kPi / 180.0 },
            { "folding (135 deg)", 135.0 * kPi / 180.0 }, { "near-antiparallel (150 deg)", 150.0 * kPi / 180.0 },
            { "near-antiparallel (170 deg)", 170.0 * kPi / 180.0 }, { "near-antiparallel (178 deg)", 178.0 * kPi / 180.0 },
        };
        for (const Config& config : configs) {
            const RowInputs in = Joint(config.joint, 20.0 * kPi / 180.0, 0.0, l);
            const D3 d = Unit(in.parent - in.grand, D3{ 0, 0, 1 });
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

    // Step S4c: the fold-aware rows (HairMakeBendRowFold, the twist row with the consistent small guard) against central
    // differences of their values, from straight to a joint folded right back, and the frames' load from the arc energy
    // (HairRodBendTwistLoad) against its finite differences in the turn.
    void FoldDerivativeChecks()
    {
        std::printf("rod S4c: finite-difference checks of the fold-aware rows (double reference)\n");
        const double l = 0.01;
        const double joints[] = { 0.5, 45.0, 90.0, 135.0, 150.0, 170.0, 178.0 };
        const char* rowNames[4] = { "bend 0", "bend 1", "stretch", "twist" };
        for (const double off : { 0.0, 6.0 }) {
            for (const double degrees : joints) {
                // Rest turn 20 degrees: the turn from the goal is the joint's less that (and up to 178 + 20 against it).
                const RowInputs in = Joint(degrees * kPi / 180.0, 20.0 * kPi / 180.0, off, l);
                for (int row = 0; row < 4; ++row) {
                    const Agreement a = CheckRow(in, row, true, l);
                    std::printf("  %-8s frames %-10s joint %5.1f deg: rel. error %.2e at step %.0e, largest entry %.3f\n", rowNames[row], off == 0.0 ? "adapted" : "6 deg off",
                        degrees, a.best, a.bestStep, a.largest);
                    // Bend and stretch rows: exact everywhere. Twist: where the frames are adapted and the guard does not bind
                    // (its weight's own derivative is left out of the row).
                    if (row < 3) CHECK(a.best < 1.0e-3);
                    else if (off == 0.0 && degrees < 170.0) CHECK(a.best < 1.0e-3);
                }
            }
        }
        for (const double degrees : joints) {
            const RowInputs in = Joint(degrees * kPi / 180.0, 20.0 * kPi / 180.0, 0.0, l);
            const D3 d = Unit(in.parent - in.grand, D3{ 0, 0, 1 });
            const D3 o = Rot(in.frameBefore, in.restOffset + in.bendShift);
            const D3 s = in.x - in.parent;
            const double alpha = 1.0e-6, rest = Len(in.restOffset);
            const auto energy = [&](double delta) {
                const D3 goal = Unit(Rot(AxisAngle(d, delta), o), d);
                const double f = Dot(goal, s), Q = Len(s - goal * f);
                const double theta = std::atan2(Q, f);
                return 0.5 * rest * rest * theta * theta / alpha;
            };
            const HairRodTwistLoad gn = HairRodBendTwistLoad(ToF(d), ToF(o), ToF(s), static_cast<float>(rest), static_cast<float>(alpha), false);
            const HairRodTwistLoad exact = HairRodBendTwistLoad(ToF(d), ToF(o), ToF(s), static_cast<float>(rest), static_cast<float>(alpha), true);
            const double e = 1e-4;
            const double slope = (energy(e) - energy(-e)) / (2 * e);
            const double curvature = (energy(e) - 2 * energy(0) + energy(-e)) / (e * e);
            const double forceError = std::abs(exact.force + slope) / std::max(std::abs(slope), 1e-6 * std::abs(exact.stiffness));
            std::printf("  fold load joint %5.1f deg: force %.4e vs -dE/dturn %.4e (rel. %.2e); stiffness %.4e (Gauss-Newton), %.4e (exact, floored) vs %.4e\n",
                degrees, exact.force, -slope, forceError, gn.stiffness, exact.stiffness, curvature);
            CHECK(forceError < 1.0e-3);
            if (curvature > 0.2 * gn.stiffness) CHECK(std::abs(exact.stiffness - curvature) <= 1.0e-2 * std::max(std::abs(curvature), gn.stiffness * 1e-3));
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
        const bool fold = true; // the solve's (arc) rows
        const auto energy = [&](const std::vector<D3>& p, bool frozen, const std::vector<std::array<D3, 2>>* bases) {
            double e = 0.0;
            for (int i = 2; i < n; ++i) {
                const RowValues v = Values(inputs(p, i), frozen ? (*bases)[i].data() : nullptr, fold);
                e += 0.5 * (v.v[0] * v.v[0] + v.v[1] * v.v[1]) / bendAlpha + 0.5 * v.v[2] * v.v[2] / stretchAlpha +
                    0.5 * v.v[3] * v.v[3] / (bendAlpha / twistRatio);
            }
            return e;
        };
        {
        std::vector<std::array<D3, 2>> bases(n);
        std::vector<D3> gradient(n);
        for (int i = 2; i < n; ++i) {
            const HairRodRows rows = AnalyticRows(inputs(x, i));
            const RowValues pair = Values(inputs(x, i), nullptr, fold);
            bases[i] = { fold ? pair.b0 : ToD(rows.own.r0), fold ? pair.b1 : ToD(rows.own.r1) };
            const RowValues v = Values(inputs(x, i), bases[i].data(), fold);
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
        std::printf("rod S0: whole-strand energy gradient (12 points, wavy rest, pulled out of shape, frames 0.4 mm off), %s bend rows: analytic vs "
                    "finite differences %.2e of its largest component (bend basis held), %.2e (basis turning with the goal: the energy's gradient)\n",
            "arc (S4c)", errorFrozen / largest, errorFull / largest);
        // The arc rows are the energy's gradient.
        CHECK(errorFull / largest < 1.0e-3);
        }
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
    // file>. It starts the CPU substep from the traced guide's state at substep HAIR_ROD_REPLAY_FROM (positions,
    // velocities, frames), compares the next substeps with the GPU's, then runs on for HAIR_ROD_REPLAY_SECONDS (4) with the
    // solver as the trace's run had it and with variants (HAIR_ROD_REPLAY_VARIANTS, a comma list of their numbers; all by
    // default), and prints how fast the guide still moves over the last second (round(1 / h) substeps). Not part of the
    // test run.
    //
    // The guide: a trace from step S4c on carries it (HAIR_SIM_TRACE_META: rest points and rows, material, settings, the
    // root's orientation, the colliders in the world), and the replay takes everything from there. An older trace is
    // rebuilt from its groom: HAIR_ROD_REPLAY_GROOM (straight, wavy, curly, combed, shoulder: hair_stress.cs's procedural
    // grooms; wstraight, wcurly: Cem Yuksel's files from HAIR_ROD_REPLAY_HAIR_DIR with hair_stress.cs's fit and colliders),
    // the root's yaw fitted to both kinematic points (HAIR_ROD_REPLAY_YAW, degrees, fixes it instead; a model's 90 degree
    // base yaw is part of it) and the head's translation from point 0 (the body follows the head's translation, turned by
    // HAIR_ROD_REPLAY_BODY_YAW); the run's settings from HAIR_ROD_REPLAY_PULL, _STICK, _TWIST_SCALE, _EXACT. For either,
    // the substep is the trace's own (row 0's w), and HAIR_ROD_REPLAY_ADMIT / _FOLD (1 or 0) set step S4c's options.

    struct TraceFile {
        std::uint32_t state = 0, instance = 0, rank = 0, points = 0, substeps = 0, headerRows = 2, pointRows = 8;
        std::vector<float> header; // the header rows (meta from row HAIR_SIM_TRACE_META), 4 floats a row
        std::vector<float> rows;   // [substep][point][pointRows][4]
        bool HasMeta() const { return headerRows > 2u; }
        const float* Meta(std::uint32_t row) const { return header.data() + 4u * (HAIR_SIM_TRACE_META + row); }
        const float* Row(std::uint32_t substep, std::uint32_t point, std::uint32_t slot) const
        {
            return rows.data() + ((static_cast<std::size_t>(substep) * points + point) * pointRows + slot) * 4u;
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
        // Since step S4c header[7] holds the header's rows (and a point has 12 rows); before, 0 (2 rows, 8 a point). Since step
        // S10a its high 16 bits hold a point's rows (14).
        trace.headerRows = header[7] != 0u ? (header[7] & 0xFFFFu) : 2u;
        trace.pointRows = header[7] == 0u ? 8u : ((header[7] >> 16u) != 0u ? (header[7] >> 16u) : 12u);
        const std::size_t headerBytes = 16u * trace.headerRows;
        if (bytes.size() < 8u + headerBytes) return false;
        trace.header.resize(4u * trace.headerRows);
        std::memcpy(trace.header.data(), bytes.data() + 8, headerBytes);
        const std::size_t available = (bytes.size() - 8u - headerBytes) / (16u * trace.pointRows * std::max<std::uint32_t>(trace.points, 1u));
        trace.substeps = static_cast<std::uint32_t>(std::min<std::size_t>(header[4], available));
        trace.rows.resize(static_cast<std::size_t>(trace.substeps) * trace.points * trace.pointRows * 4u);
        std::memcpy(trace.rows.data(), bytes.data() + 8 + headerBytes, trace.rows.size() * sizeof(float));
        return trace.points >= 3u;
    }

    const char* Env(const char* name) { return std::getenv(name); }
    bool EnvFlag(const char* name, bool fallback) { return Env(name) ? std::atoi(Env(name)) != 0 : fallback; }

    // The traced guide as a CPU strand, with its run's settings: its rest points and rows, normal, root and colliders.
    struct ReplayGuide {
        Strand strand;
        RodSettings settings;
        std::string name;
        float rootError = 0.0f; // how far the kinematic points are from the rigid pose the root gives them
    };

    // An old trace's groom, rebuilt as hair_stress.cs loads it (HAIR_ROD_REPLAY_GROOM).
    bool RebuildGroom(const std::string& groomName, BuiltGroom& groom, bool& body, bool& model, float& headRadius)
    {
        const float headScale = 0.18f;
        body = groomName == "shoulder" || EnvFlag("HAIR_ROD_REPLAY_BODY", false);
        model = groomName == "wstraight" || groomName == "wcurly";
        headRadius = 0.09f;
        std::string error;
        if (model) {
            // hair_stress.cs's ModelFit: Z-up onto +Y, unit scale, offset; vertex levels 5 / 6; head collider radius.
            const bool straight = groomName == "wstraight";
            const float unitScale = straight ? 0.016218f : 0.016735f;
            const Float3 offset = straight ? Float3{ 0.184055f, -0.471993f, -0.006498f } : Float3{ 0.186672f, -0.508775f, 0.000462f };
            headRadius = (straight ? 0.4405f : 0.4332f) * headScale;
            const std::string folder = Env("HAIR_ROD_REPLAY_HAIR_DIR") ? Env("HAIR_ROD_REPLAY_HAIR_DIR") : ".";
            GroomSource source;
            if (!LoadHairFile(folder + "/" + (straight ? "wStraight.hair" : "wCurly.hair"), source, &error)) {
                std::printf("replay: cannot read the model (%s)\n", error.c_str());
                return false;
            }
            for (Float3& p : source.positions) p = Float3{ p.x, p.z, -p.y } * unitScale + offset;
            for (float& w : source.widths) w *= unitScale;
            GroomBuildSettings build;
            // Guides at their strands' resolution, as these tests were written (the builder's defaults resample them since step S5).
            build.guideSegmentsPerTurn = 0.0f;
            build.guideBindShapeWeight = 0.0f;
            build.maxVertexLevel = straight ? 5u : 6u;
            if (!BuildGroom(source, nullptr, build, groom, &error)) {
                std::printf("replay: cannot build the model (%s)\n", error.c_str());
                return false;
            }
            return true;
        }
        // hair_stress.cs's procedural grooms, in the head's mesh space (the 0.5 sphere), the entity scaled by 0.18.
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
        if (body) {
            const float m = 1.0f / headScale;
            g.obstacles.push_back({ Float3{ 0.0f, -0.45f, 0.0f }, Float3{ 0.0f, -1.6f, 0.0f }, 0.28f });
            g.obstacles.push_back({ Float3{ -0.17f * m, -0.26f * m, 0.0f }, Float3{ 0.17f * m, -0.26f * m, 0.0f }, 0.05f * m });
            g.obstacles.push_back({ Float3{ 0.0f, -0.36f * m, 0.0f }, Float3{ 0.0f, -0.66f * m, 0.0f }, 0.13f * m });
        }
        GroomBuildSettings build;
        // Guides at their strands' resolution, as these tests were written (the builder's defaults resample them since step S5).
        build.guideSegmentsPerTurn = 0.0f;
        build.guideBindShapeWeight = 0.0f;
        build.maxVertexLevel = maxLevel;
        if (!BuildGroom(GenerateGroomOnSphereCap(g), nullptr, build, groom, &error)) {
            std::printf("replay: cannot build the groom (%s)\n", error.c_str());
            return false;
        }
        return true;
    }

    bool LoadReplayGuide(const TraceFile& trace, std::uint32_t from, ReplayGuide& guide)
    {
        const std::uint32_t count = trace.points;
        Strand& strand = guide.strand;
        RodSettings& settings = guide.settings;
        Float3 x0{}, x1{};
        {
            const float* a = trace.Row(from, 0u, 3u);
            const float* b = trace.Row(from, 1u, 3u);
            x0 = Float3{ a[0], a[1], a[2] };
            x1 = Float3{ b[0], b[1], b[2] };
        }
        if (trace.HasMeta()) {
            // Everything from the trace (HAIR_SIM_TRACE_META): world coordinates as the GPU had them.
            const float* m0 = trace.Meta(0u);
            const float* m1 = trace.Meta(1u);
            const float* m2 = trace.Meta(2u);
            const float* m3 = trace.Meta(3u);
            const float* m4 = trace.Meta(4u);
            const float* m5 = trace.Meta(5u);
            const float scale = m0[3];
            std::uint32_t flags = 0u, colliders = 0u;
            std::memcpy(&flags, &m2[1], 4);
            std::memcpy(&colliders, &m5[3], 4);
            settings.bendCompliance = m0[0];
            settings.twistRatio = m0[1];
            settings.restForces = m0[2] > 0.0f && (flags & HAIR_SIM_TEST_PLAIN_REST) == 0u;
            settings.gravity = Float3{ m3[0], m3[1], m3[2] };
            settings.margin = m1[0];
            settings.staticFriction = m1[1];
            settings.kineticFriction = m1[2];
            settings.damping = m1[3];
            settings.shapeCompliance = m2[0];
            settings.stickInSolve = (flags & HAIR_SIM_TEST_NO_STICK) == 0u;
            settings.frictionSolve = settings.stickInSolve && (flags & HAIR_SIM_TEST_FRICTION_SOLVE) != 0u;
            settings.head = false; // the colliders are the trace's (below)
            strand.root = strand.previousRoot = HairQuatMake(Float3{ m4[0], m4[1], m4[2] }, m4[3]);
            strand.normal = Float3{ m5[0], m5[1], m5[2] };
            std::vector<Float3> rigid(count);
            strand.rest.resize(count);
            strand.rod.bend.resize(count);
            strand.rod.tensions.resize(count);
            strand.rod.twists.resize(count);
            strand.stiffness.resize(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                const float* p0 = trace.Meta(HAIR_SIM_TRACE_META_POINTS + 3u * i);
                const float* p1 = trace.Meta(HAIR_SIM_TRACE_META_POINTS + 3u * i + 1u);
                const float* p2 = trace.Meta(HAIR_SIM_TRACE_META_POINTS + 3u * i + 2u);
                strand.rest[i] = Float3{ p0[0], p0[1], p0[2] } * scale;
                strand.stiffness[i] = p0[3] > 0.0f ? p0[3] : 1.0f;
                strand.rod.bend[i] = Float3{ p1[0], p1[1], p1[2] };
                strand.rod.tensions[i] = p1[3];
                strand.rod.twists[i] = p2[3] * scale; // hairRod.hlsli: rest.twist * p.scale
                rigid[i] = Float3{ p2[0], p2[1], p2[2] };
            }
            strand.offset = strand.previousOffset = rigid[0] - HairQuatRotate(strand.root, strand.rest[0]);
            guide.rootError = std::max(Length(HairQuatRotate(strand.root, strand.rest[1]) + strand.offset - rigid[1]), Length(rigid[0] - x0));
            guide.rootError = std::max(guide.rootError, Length(HairQuatRotate(strand.root, strand.rest[1]) + strand.offset - x1));
            // The colliders, in the world as the trace started, into the head's space (they follow the root, which stays).
            const HairQuat back = HairQuatConjugate(strand.root);
            for (std::uint32_t c = 0; c < std::min(colliders, HAIR_SIM_TRACE_COLLIDERS); ++c) {
                const float* a = trace.Meta(HAIR_SIM_TRACE_META_COLLIDERS + 2u * c);
                const float* b = trace.Meta(HAIR_SIM_TRACE_META_COLLIDERS + 2u * c + 1u);
                Capsule capsule;
                capsule.a = HairQuatRotate(back, Float3{ a[0], a[1], a[2] } - strand.offset);
                capsule.b = HairQuatRotate(back, Float3{ b[0], b[1], b[2] } - strand.offset);
                capsule.radius = a[3];
                settings.extra.push_back(capsule);
            }
            guide.name = "meta";
        } else {
            const std::string groomName = Env("HAIR_ROD_REPLAY_GROOM") ? Env("HAIR_ROD_REPLAY_GROOM") : "straight";
            BuiltGroom groom;
            bool body = false, model = false;
            float headRadius = 0.09f;
            if (!RebuildGroom(groomName, groom, body, model, headRadius)) return false;
            if (trace.rank >= groom.GuideCount()) {
                std::printf("replay: guide %u is not in the rebuilt groom (%u guides)\n", trace.rank, groom.GuideCount());
                return false;
            }
            const float headScale = 0.18f;
            std::size_t row = 0u;
            for (std::uint32_t rank = 0; rank < trace.rank; ++rank) {
                const HairStrandRecord& record = groom.strands[groom.guideStrandIndices[rank]];
                row += HairStrandPointCount(groom.clusters[record.clusterIndex].vertexLevel);
            }
            const std::uint32_t strandIndex = groom.guideStrandIndices[trace.rank];
            const HairStrandRecord& record = groom.strands[strandIndex];
            const HairClusterHeader& cluster = groom.clusters[record.clusterIndex];
            if (HairStrandPointCount(cluster.vertexLevel) != count) {
                std::printf("replay: guide %u has %u points here, %u in the trace: not the same groom\n", trace.rank, HairStrandPointCount(cluster.vertexLevel), count);
                return false;
            }
            for (std::uint32_t i = 0; i < count; ++i) strand.rest.push_back(DecodeHairPointPosition(cluster, groom.points[record.pointOffset + i]) * headScale);
            strand.rod = UnpackRodRest(std::span<const HairGuideRodRest>(groom.guideRodRest).subspan(row, count));
            for (float& twist : strand.rod.twists) twist *= headScale; // hairRod.hlsli: rest.twist * p.scale
            strand.normal = groom.rootBindings[strandIndex].restNormal;
            settings.shapeCompliance = Env("HAIR_ROD_REPLAY_PULL") ? static_cast<float>(std::atof(Env("HAIR_ROD_REPLAY_PULL"))) : 0.005f;
            settings.body = body;
            settings.headRadius = headRadius;
            if (model) {
                settings.neckRadius = 0.25f * headScale;
                settings.bodyDrop = 0.05f;
            }
            // HAIR_ROD_REPLAY_PLAIN=1: the plain rest state (hair.sim rod_sag_free false).
            settings.restForces = !EnvFlag("HAIR_ROD_REPLAY_PLAIN", false);
            settings.stickInSolve = EnvFlag("HAIR_ROD_REPLAY_STICK", false);
            // HAIR_ROD_REPLAY_TWIST_SCALE: a factor on GJ / EI (step S4a: 0.107 is a twist bonding exponent of 1 at the defaults).
            if (const char* t = Env("HAIR_ROD_REPLAY_TWIST_SCALE")) settings.twistRatio *= static_cast<float>(std::atof(t));
            // The root: hair_stress.cs's head is at (0, 1.6, 0) at home and may have moved (a drop): the yaw that puts both
            // kinematic points on the rigid pose (or HAIR_ROD_REPLAY_YAW), the translation from point 0.
            const Float3 home{ 0.0f, 1.6f, 0.0f };
            const auto fit = [&](float degrees, Float3& offset) {
                const HairQuat q = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, degrees * static_cast<float>(kPi) / 180.0f);
                offset = x0 - home - HairQuatRotate(q, strand.rest[0]);
                return Length(HairQuatRotate(q, strand.rest[1]) + offset - (x1 - home));
            };
            float yaw = 0.0f;
            Float3 offset{};
            if (const char* asked = Env("HAIR_ROD_REPLAY_YAW")) {
                yaw = static_cast<float>(std::atof(asked));
            } else {
                float best = 1e30f;
                for (float d = 0.0f; d < 360.0f; d += 0.25f) {
                    const float e = fit(d, offset);
                    if (e < best) { best = e; yaw = d; }
                }
                for (float step = 0.1f; step > 1e-4f; step *= 0.5f) {
                    for (const float d : { yaw - step, yaw + step }) {
                        const float e = fit(d, offset);
                        if (e < best) { best = e; yaw = d; }
                    }
                }
            }
            guide.rootError = fit(yaw, offset);
            strand.root = strand.previousRoot = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, yaw * static_cast<float>(kPi) / 180.0f);
            strand.offset = strand.previousOffset = offset + home;
            // The body (since step S3 an entity of its own): where the head went, not turned with it.
            strand.hasBody = body;
            const float bodyYaw = Env("HAIR_ROD_REPLAY_BODY_YAW") ? static_cast<float>(std::atof(Env("HAIR_ROD_REPLAY_BODY_YAW"))) : 0.0f;
            strand.body = strand.previousBody = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, bodyYaw * static_cast<float>(kPi) / 180.0f);
            strand.bodyOffset = strand.previousBodyOffset = offset + home;
            char name[96];
            std::snprintf(name, sizeof(name), "%s, yaw %.2f deg, head moved %.1f mm", groomName.c_str(), yaw, 1e3 * Length(offset));
            guide.name = name;
        }
        // The trace's own substep (row 0's w) unless HAIR_ROD_REPLAY_SUBSTEPS says how many a 1/60 s frame.
        settings.substepSeconds = trace.Row(from, 0u, 0u)[3] > 0.0f ? trace.Row(from, 0u, 0u)[3] : settings.substepSeconds;
        if (const char* k = Env("HAIR_ROD_REPLAY_SUBSTEPS")) settings.substepSeconds = 1.0f / (60.0f * static_cast<float>(std::max(std::atoi(k), 1)));
        // Step S4b's diagnostics: the drag (1/s), the twist's push in the solve, the frames' Newton steps and their tolerance.
        if (const char* k = Env("HAIR_ROD_REPLAY_DRAG")) settings.damping = static_cast<float>(std::atof(k));
        if (const char* k = Env("HAIR_ROD_REPLAY_SOLVE_TWIST")) settings.solveTwistScale = static_cast<float>(std::atof(k));
        if (const char* k = Env("HAIR_ROD_REPLAY_TWIST_ITERATIONS")) settings.twistIterations = std::atoi(k);
        if (const char* k = Env("HAIR_ROD_REPLAY_TWIST_TOLERANCE")) settings.twistTolerance = static_cast<float>(std::atof(k));
        if (trace.HasMeta()) {
            if (Env("HAIR_ROD_REPLAY_STICK")) settings.stickInSolve = EnvFlag("HAIR_ROD_REPLAY_STICK", false);
            if (const char* p = Env("HAIR_ROD_REPLAY_PULL")) settings.shapeCompliance = static_cast<float>(std::atof(p));
        }
        g_holdInStretch = EnvFlag("HAIR_ROD_REPLAY_HOLD", false); // step S4a's variant
        // Step S4d: the bounded stretch correction, selective refinement (substeps a 1/60 s, and the strain that triggers it),
        // and the GPU's old chord path for the rigid pose within a frame (the shake and turn drivers only: the rest of the
        // replay keeps the root where it is).
        settings.stretchBound = EnvFlag("HAIR_ROD_REPLAY_BOUND", settings.stretchBound);
        // Step S12a: HAIR_ROD_REPLAY_GOAL_OUTSIDE=1: the shape pull's goal out of the colliders (hair.sim rod_goal_outside, off by default).
        settings.pullGoalOutside = EnvFlag("HAIR_ROD_REPLAY_GOAL_OUTSIDE", settings.pullGoalOutside);
        // Step S4e: friction through the solve (and its parts: 1 the solve, 2 the stretch passes) and the pull in the solve.
        settings.frictionSolve = EnvFlag("HAIR_ROD_REPLAY_FRICTION", settings.frictionSolve);
        if (const char* k = Env("HAIR_ROD_REPLAY_FRICTION_PARTS")) settings.frictionParts = std::atoi(k);
        settings.pullInSolve = EnvFlag("HAIR_ROD_REPLAY_PULL_SOLVE", settings.pullInSolve);
        // The state at `from`.
        strand.x.resize(count);
        strand.previous.resize(count);
        strand.rigid.resize(count);
        strand.frames.resize(count - 1u);
        for (std::uint32_t i = 0; i < count; ++i) {
            const float* end = trace.Row(from, i, 3u);
            const float* previous = trace.Row(from, i, 4u);
            strand.x[i] = Float3{ end[0], end[1], end[2] };
            strand.previous[i] = Float3{ previous[0], previous[1], previous[2] };
            if (i + 1u < count) {
                const float* q = trace.Row(from, i, 7u);
                strand.frames[i] = HairQuatMake(Float3{ q[0], q[1], q[2] }, q[3]);
            }
        }
        for (std::uint32_t i = 0; i < count; ++i) strand.rigid[i] = HairQuatRotate(strand.root, strand.rest[i]) + strand.offset;
        // HAIR_ROD_REPLAY_FROM_REST=1: the guide at rest on its groomed shape instead of the traced state (its release).
        if (EnvFlag("HAIR_ROD_REPLAY_FROM_REST", false)) {
            strand.x = strand.previous = strand.rigid;
            ResetFrames(strand);
        }
        strand.reaction.assign(count, 0.0f);
        return true;
    }

    // What a run of the replay ends with: over the last second, the fastest point, mean kinetic energy, points on a
    // collider, the most reversed segment (the smallest cosine of a segment against its goal) and the most folded joint
    // (the smallest cosine between adjacent segments); over the whole run, contact events, solves and penetration.
    struct ReplayRun {
        double fastest = 0.0, kinetic = 0.0, contacts = 0.0, goalCosine = 1.0, jointCosine = 1.0, penetration = 0.0;
        int releases = 0, resolves = 0, admissions = 0, iterations = 0, steps = 0, fastestPoint = 0;
        int slips = 0, frictionSlides = 0, stretchReleases = 0; // held points that slid; of them with friction in the solve; released in the passes
        float residual = 0.0f;
        float strain = 0.0f; // the largest strain of the shake (HAIR_ROD_REPLAY_SHAKE) at the frames' ends
        // Step S4d: the largest strain at any substep's end in the shake or turn, its substeps, the frames that took the
        // refined substeps, the stretch passes the bound shortened or left out, and the deepest a pin (point 0 or 1) went
        // inside a collider's surface plus the margin (HAIR_ROD_REPLAY_TURN).
        float peakStrain = 0.0f;
        int drivenFrames = 0, drivenSubsteps = 0, shortenedPasses = 0, discardedPasses = 0;
        float pinDepth = 0.0f;
        bool finite = true;
    };

    // The pins' depth inside the colliders at every substep of a driven replay (g_substepHook, phase 0: the pins just placed).
    const RodSettings* g_pinSettings = nullptr;
    float g_pinDepth = 0.0f;
    void PinDepthHook(int phase, const Strand& strand, float)
    {
        if (phase != 0 || !g_pinSettings) return;
        for (int j = 0; j < 2; ++j) g_pinDepth = std::max(g_pinDepth, -NearestGap(strand, strand.x[j], *g_pinSettings));
    }

    // HAIR_ROD_REPLAY_PHASES=<n>: the largest strain after each phase of the first n substeps of a driven replay.
    int g_phaseSubsteps = 0;
    void PhaseHook(int phase, const Strand& strand, float)
    {
        if (g_phaseSubsteps <= 0) return;
        if (phase == 0) std::printf("    substep:");
        int at = 1;
        float worst = 0.0f;
        for (std::size_t c = 1; c + 1 < strand.x.size(); ++c) {
            const float e = HairRodSegmentStrain(strand.x[c], strand.x[c + 1], Length(strand.rest[c + 1] - strand.rest[c]));
            if (e > worst) { worst = e; at = static_cast<int>(c); }
        }
        std::printf(" %d:%.2f%%@%d", phase, 100.0 * worst, at);
        if (phase == 11) {
            std::printf("\n");
            --g_phaseSubsteps;
        }
    }

    void AddFrame(ReplayRun& run, const FrameResult& frame)
    {
        run.peakStrain = std::max(run.peakStrain, frame.peakStrain);
        ++run.drivenFrames;
        run.drivenSubsteps += frame.substeps;
        run.shortenedPasses += frame.shortenedPasses;
        run.discardedPasses += frame.discardedPasses;
    }

    ReplayRun RunReplay(Strand s, const RodSettings& v, float seconds, bool watch)
    {
        ReplayRun run;
        // HAIR_ROD_REPLAY_SHAKE=<degrees>,<hz>,<cycles> (step S4c): first hair_stress.cs's shake about the head's centre (the
        // first collider's), in frames of 1/60 s at the replay's substep, and the largest strain it gives (run.strain).
        if (const char* shake = Env("HAIR_ROD_REPLAY_SHAKE")) {
            float degrees = 40.0f, hz = 3.0f, cycles = 2.25f;
            std::sscanf(shake, "%f,%f,%f", &degrees, &hz, &cycles);
            const std::vector<Capsule> colliders = Colliders(v);
            const Float3 center = colliders.empty() ? s.offset : HairQuatRotate(s.root, colliders[0].a) + s.offset;
            const HairQuat root0 = s.root;
            const Float3 offset0 = s.offset;
            const int frames = static_cast<int>(std::ceil(cycles / hz * 60.0f));
            const int substeps = std::max(1, static_cast<int>(std::lround((1.0f / 60.0f) / v.substepSeconds)));
            if (Env("HAIR_ROD_REPLAY_PHASES")) {
                g_phaseSubsteps = std::atoi(Env("HAIR_ROD_REPLAY_PHASES"));
                g_substepHook = PhaseHook;
            }
            for (int f = 1; f <= frames; ++f) {
                const float t = static_cast<float>(f) / 60.0f;
                const HairQuat q = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, degrees * static_cast<float>(kPi) / 180.0f * std::sin(2.0f * static_cast<float>(kPi) * hz * t));
                const FrameResult frame = Frame(s, v, 1.0f / 60.0f, HairQuatMul(q, root0), center + HairQuatRotate(q, offset0 - center), s.body, s.bodyOffset, 0, substeps);
                AddFrame(run, frame);
                if (Env("HAIR_ROD_REPLAY_FRAMES")) {
                    std::printf("    frame %d: %d substeps%s, strain end %.3f%% peak %.3f%%, raised %d shortened %d\n", f, frame.substeps, "",
                        100.0 * frame.endStrain, 100.0 * frame.peakStrain, frame.raisedPasses, frame.shortenedPasses);
                }
                for (std::size_t j = 2; j < s.x.size(); ++j) run.strain = std::max(run.strain, std::abs(Length(s.x[j] - s.x[j - 1]) / Length(s.rest[j] - s.rest[j - 1]) - 1.0f));
            }
            g_substepHook = nullptr;
        }
        // HAIR_ROD_REPLAY_TURN=<degrees>,<seconds>,<stride> (step S4d): hair_stress.cs's turn (a yaw on a cosine profile about the
        // head's centre, the first collider's), in frames of `stride` / 60 s each (a publication that delivers every stride-th
        // pose: at stride 4 the turn's fastest frame is about 45 degrees), at stride times the replay's substeps a frame; the
        // pins' depth inside the colliders (run.pinDepth).
        if (const char* turn = Env("HAIR_ROD_REPLAY_TURN")) {
            float degrees = 180.0f, duration = 0.4f;
            int stride = 1;
            std::sscanf(turn, "%f,%f,%d", &degrees, &duration, &stride);
            stride = std::max(stride, 1);
            const std::vector<Capsule> colliders = Colliders(v);
            const Float3 center = colliders.empty() ? s.offset : HairQuatRotate(s.root, colliders[0].a) + s.offset;
            const HairQuat root0 = s.root;
            const Float3 offset0 = s.offset;
            const int frames = static_cast<int>(std::ceil(duration * 60.0f / static_cast<float>(stride)));
            const int substeps = std::max(1, static_cast<int>(std::lround((1.0f / 60.0f) / v.substepSeconds))) * stride;
            g_pinSettings = &v;
            g_pinDepth = 0.0f;
            g_substepHook = PinDepthHook;
            for (int f = 1; f <= frames; ++f) {
                const float t = std::min(static_cast<float>(f * stride) / 60.0f, duration);
                const float ramp = 0.5f - 0.5f * std::cos(static_cast<float>(kPi) * t / duration);
                const HairQuat q = HairQuatAxisAngle(Float3{ 0.0f, 1.0f, 0.0f }, degrees * static_cast<float>(kPi) / 180.0f * ramp);
                AddFrame(run, Frame(s, v, static_cast<float>(stride) / 60.0f, HairQuatMul(q, root0), center + HairQuatRotate(q, offset0 - center), s.body, s.bodyOffset, 0,
                    substeps));
                for (std::size_t j = 2; j < s.x.size(); ++j) run.strain = std::max(run.strain, std::abs(Length(s.x[j] - s.x[j - 1]) / Length(s.rest[j] - s.rest[j - 1]) - 1.0f));
            }
            g_substepHook = nullptr;
            g_pinSettings = nullptr;
            run.pinDepth = g_pinDepth;
        }
        const std::uint32_t count = static_cast<std::uint32_t>(s.x.size());
        run.steps = static_cast<int>(std::lround(seconds / v.substepSeconds));
        const int window = static_cast<int>(std::lround(1.0 / v.substepSeconds)); // one second of substeps
        int samples = 0, windowReleases = 0, windowSlips = 0, windowAdmissions = 0;
        for (int k = 0; k < run.steps; ++k) {
            const SubstepStats stats = Substep(s, v, Float3{});
            run.releases += stats.releases;
            run.resolves += stats.resolves;
            run.admissions += stats.admissions;
            run.slips += stats.slips;
            run.frictionSlides += stats.frictionSlides;
            run.stretchReleases += stats.stretchReleases;
            run.iterations += stats.iterations;
            run.residual = std::max(run.residual, stats.residual);
            run.penetration = std::max(run.penetration, static_cast<double>(stats.solvePenetration));
            windowReleases += stats.releases;
            windowSlips += stats.slips;
            windowAdmissions += stats.admissions;
            if (watch && (k + 1) % (window / 4) == 0) {
                std::uint32_t at = 2;
                float fastest = 0.0f;
                for (std::uint32_t i = 2; i < count; ++i) {
                    const float speed = Length(s.x[i] - s.previous[i]) / v.substepSeconds;
                    if (speed > fastest) { fastest = speed; at = i; }
                }
                std::printf("    t %.2f s: fastest point %u at %.1f mm/s, %.3f mm off the nearest collider; in contact:", (k + 1) * v.substepSeconds, at,
                    fastest * 1000.0f, NearestGap(s, s.x[at], v) * 1000.0f);
                for (std::uint32_t i = 2; i < count; ++i) if (NearestGap(s, s.x[i], v) <= 1.0e-4f) std::printf(" %u", i);
                std::printf("; %d releases (%d slides, %d admissions) in the window\n", windowReleases, windowSlips, windowAdmissions);
                windowReleases = windowSlips = windowAdmissions = 0;
            }
            if (k >= run.steps - window) {
                for (std::uint32_t i = 2; i < count; ++i) {
                    const double speed = Length(s.x[i] - s.previous[i]) / v.substepSeconds;
                    if (speed > run.fastest) { run.fastest = speed; run.fastestPoint = static_cast<int>(i); }
                    run.kinetic += 0.5 * speed * speed;
                    run.contacts += NearestGap(s, s.x[i], v) <= kContactBand ? 1 : 0; // on a collider's surface, held or not
                    const HairRodRows rows = Rows(s, static_cast<int>(i), v);
                    run.goalCosine = std::min(run.goalCosine, static_cast<double>(Dot(HairSfNormalize(s.x[i] - s.x[i - 1], s.normal), HairSfNormalize(rows.goal, s.normal))));
                    run.jointCosine = std::min(run.jointCosine, static_cast<double>(Dot(HairSfNormalize(s.x[i] - s.x[i - 1], s.normal), HairSfNormalize(s.x[i - 1] - s.x[i - 2], s.normal))));
                }
                ++samples;
            }
        }
        run.kinetic /= std::max(samples, 1);
        run.contacts /= std::max(samples, 1);
        run.finite = Finite(s);
        return run;
    }

    // Step S10f: HAIR_ROD_REPLAY_GUARD=1 replays a guarded trace frame by frame (for a still root and colliders, as
    // scratch scenario guard_inside.cs makes): each traced frame from the state the frame before ended in (row 3 positions, row 4
    // solverPrevious, row 7 frames, the last part's length), on the CPU with the guarded substep (its futility and frustrated
    // rules; the frustrated bit carried from the CPU's frame before), against the GPU's parts: their count, their lengths
    // and how many ended above the tolerance. Prints a line a frame and the totals.
    void ReplayGuardFrames(const TraceFile& trace, const ReplayGuide& guide)
    {
        std::vector<std::uint32_t> first; // the first part of each frame
        std::uint32_t lastFrame = 0xFFFFFFFFu;
        for (std::uint32_t k = 0; k < trace.substeps; ++k) {
            std::uint32_t frame = 0u;
            std::memcpy(&frame, &trace.Row(k, 0u, 1u)[3], 4);
            if (frame != lastFrame) first.push_back(k);
            lastFrame = frame;
        }
        first.push_back(trace.substeps);
        const std::uint32_t count = trace.points;
        RodSettings settings = guide.settings;
        settings.guarded = true;
        const auto strainOf = [&](const std::vector<Float3>& x) {
            float worst = 0.0f;
            for (std::uint32_t c = 1; c + 1 < count; ++c) {
                worst = std::max(worst, HairRodSegmentStrain(x[c], x[c + 1], Length(guide.strand.rest[c + 1] - guide.strand.rest[c])));
            }
            return worst;
        };
        bool frustrated = false;
        int agreeParts = 0, agreeCapped = 0, frames = 0, gpuPartsSum = 0, cpuPartsSum = 0, gpuCappedSum = 0, cpuCappedSum = 0, futileFrames = 0;
        for (std::size_t f = 1; f + 1 < first.size(); ++f) {
            const std::uint32_t begin = first[f], end = first[f + 1], before = begin - 1u;
            Strand cpu = guide.strand;
            for (std::uint32_t i = 0; i < count; ++i) {
                const float* x = trace.Row(before, i, 3u);
                const float* v = trace.Row(before, i, 4u);
                cpu.x[i] = Float3{ x[0], x[1], x[2] };
                cpu.previous[i] = Float3{ v[0], v[1], v[2] };
                if (i + 1u < count) {
                    const float* q = trace.Row(before, i, 7u);
                    cpu.frames[i] = HairQuatMake(Float3{ q[0], q[1], q[2] }, q[3]);
                }
            }
            cpu.lastSubstepSeconds = trace.Row(before, 0u, 0u)[3];
            cpu.reaction.assign(count, 0.0f);
            cpu.frustrated = frustrated;
            float seconds = 0.0f;
            int gpuCapped = 0;
            std::string gpuTicks;
            std::vector<Float3> x(count);
            for (std::uint32_t k = begin; k < end; ++k) {
                seconds += trace.Row(k, 0u, 0u)[3];
                for (std::uint32_t i = 0; i < count; ++i) {
                    const float* e = trace.Row(k, i, 3u);
                    x[i] = Float3{ e[0], e[1], e[2] };
                }
                gpuCapped += strainOf(x) > HAIR_ROD_GUARD_TOLERANCE ? 1 : 0;
                char t[16];
                std::snprintf(t, sizeof(t), " %.0f", trace.Row(k, 0u, 0u)[3] * 60.0f * 4.0f * static_cast<float>(HAIR_ROD_GUARD_TICKS));
                if (gpuTicks.size() < 120u) gpuTicks += t;
            }
            const FrameResult r = Frame(cpu, settings, seconds, cpu.root, cpu.offset, cpu.body, cpu.bodyOffset, 0, 4);
            frustrated = r.guardFutile;
            float apart = 0.0f;
            for (std::uint32_t i = 0; i < count; ++i) apart = std::max(apart, Length(cpu.x[i] - x[i]));
            const int gpuParts = static_cast<int>(end - begin);
            ++frames;
            agreeParts += gpuParts == r.substeps ? 1 : 0;
            agreeCapped += gpuCapped == r.guardCapped ? 1 : 0;
            gpuPartsSum += gpuParts;
            cpuPartsSum += r.substeps;
            gpuCappedSum += gpuCapped;
            cpuCappedSum += r.guardCapped;
            futileFrames += r.guardFutile ? 1 : 0;
            std::printf("  frame %2zu: GPU %2d parts (ticks%s) %d above tolerance | CPU %2d parts, %d capped, %d halvings, futile %d, frustrated %d | "
                        "frame end %.2e m apart\n",
                f, gpuParts, gpuTicks.c_str(), gpuCapped, r.substeps, r.guardCapped, r.guardSplits + r.guardRetries, r.guardFutile ? 1 : 0,
                cpu.frustrated ? 1 : 0, apart);
        }
        std::printf("replay guard: %d frames: parts agree in %d, capped in %d; parts GPU %d CPU %d, capped GPU %d CPU %d; CPU futile frames %d\n", frames,
            agreeParts, agreeCapped, gpuPartsSum, cpuPartsSum, gpuCappedSum, cpuCappedSum, futileFrames);
    }

    void ReplayTrace(const char* path)
    {
        TraceFile trace;
        if (!ReadTrace(path, trace)) {
            std::printf("replay: cannot read trace %s\n", path);
            return;
        }
        const std::uint32_t from = Env("HAIR_ROD_REPLAY_FROM") ? static_cast<std::uint32_t>(std::atoi(Env("HAIR_ROD_REPLAY_FROM"))) : 0u;
        if (from >= trace.substeps) {
            std::printf("replay: the trace has %u substeps, not %u\n", trace.substeps, from + 1u);
            return;
        }
        ReplayGuide guide;
        if (!LoadReplayGuide(trace, from, guide)) return;
        if (EnvFlag("HAIR_ROD_REPLAY_GUARD", false)) { // step S10f
            ReplayGuardFrames(trace, guide);
            return;
        }
        const RodSettings& settings = guide.settings;
        const std::uint32_t count = trace.points;
        std::printf("replay: guide %u (%u points, %s), %u substeps traced, from substep %u, h 1/%.0f s; kinematic points off their rigid pose by %.2e m; "
                    "pull %.4g, stick %d, GJ/EI %.4f, friction through the solve %d\n",
            trace.rank, count, guide.name.c_str(), trace.substeps, from, 1.0 / settings.substepSeconds, guide.rootError, settings.shapeCompliance,
            settings.stickInSolve ? 1 : 0, settings.twistRatio, settings.frictionSolve ? 1 : 0);
        // Fidelity: the CPU's next substeps against the GPU's (close only when the trace is of the solver as it is now).
        Strand cpu = guide.strand;
        for (std::uint32_t k = from + 1u; k < std::min(trace.substeps, from + 65u); ++k) {
            RodSettings step = settings;
            if (trace.Row(k, 0u, 0u)[3] > 0.0f) step.substepSeconds = trace.Row(k, 0u, 0u)[3];
            Substep(cpu, step, Float3{});
            float worst = 0.0f;
            for (std::uint32_t i = 0; i < count; ++i) {
                const float* end = trace.Row(k, i, 3u);
                worst = std::max(worst, Length(cpu.x[i] - Float3{ end[0], end[1], end[2] }));
            }
            const std::uint32_t n = k - from;
            if (n == 1u || n == 4u || n == 16u || n == 64u) std::printf("  after %2u substeps the CPU is %.3e m from the GPU (largest point)\n", n, worst);
        }
        const float seconds = Env("HAIR_ROD_REPLAY_SECONDS") ? static_cast<float>(std::atof(Env("HAIR_ROD_REPLAY_SECONDS"))) : 4.0f;
        // Run on, the solver as it is (unilateral contact, frames carried, twist to equilibrium) and variants.
        const char* names[] = { "as built (unilateral, carried, twist to equilibrium):", "bilateral contact (stage 2's lock):",
            "bilateral, frames not carried, one twist step:", "contacts only projected after the solve:", "twist 100 times weaker:",
            "pull 0.0025:", "pull 0:", "no friction:", "one twist step a substep:", "frames not carried:",
            "stage 2 (bilateral, not carried, one Gauss-Newton step, its friction):", "stage 2 with Coulomb friction:",
            "stage 2 with unilateral contact:", "stage 2 with frames carried and twist to equilibrium:", "as built with stage 2's friction:",
            "stage 2, its friction without the 0.5 mm band:", "stage 2, its friction keeping inward velocity:", "stage 2, its friction only inward:",
            "stage 2, no friction at all:", "step S1's friction (no static friction in the solve):", "bend rows the other way (exact <-> Gauss-Newton, S4b):",
            "bend rows the other way, pull 0:", "contact admission the other way (S4c):", "fold-aware bend the other way (S4c):",
            "admission and fold-aware bend both the other way (S4c):", "friction through the solve the other way (S4e):",
            "pull in the solve the other way (S4e):", "friction through the solve, the solve's part only (S4e):",
            "friction through the solve, the stretch passes' part only (S4e):" };
        constexpr int kVariants = 29;
        std::vector<int> variants;
        if (const char* list = Env("HAIR_ROD_REPLAY_VARIANTS")) {
            for (const char* c = list; *c;) {
                variants.push_back(std::atoi(c));
                while (*c && *c != ',') ++c;
                if (*c == ',') ++c;
            }
        } else {
            for (int variant = 0; variant < kVariants; ++variant) variants.push_back(variant);
        }
        for (const int variant : variants) {
            if (variant < 0 || variant >= kVariants) continue;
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
            if (variant == 21) v.shapeCompliance = 0.0f;
            if (variant >= 20 && variant <= 24 && variant != 21) continue; // step S4b's and S4c's options: the only paths since S4e
            if (variant == 25) v.frictionSolve = !settings.frictionSolve;
            if (variant == 26) v.pullInSolve = !settings.pullInSolve;
            if (variant == 27 || variant == 28) {
                v.frictionSolve = true;
                v.frictionParts = variant == 27 ? 1 : 2;
            }
            g_frictionAudit = FrictionAudit{};
            const ReplayRun run = RunReplay(guide.strand, v, seconds, variant == 0 && Env("HAIR_ROD_REPLAY_WATCH"));
            std::printf("  %-72s last second: fastest point %.4f m/s (point %d), mean kinetic energy %.3e J/kg, %.1f points on a collider, goal cosine %+.3f, "
                        "joint cosine %+.3f; %d releases, %d admissions, %.3f solves a substep, solve penetration %.1f um, %.2f twist steps a substep "
                        "(largest last turn %.1e rad); shake strain %.1f%%%s\n",
                names[variant], run.fastest, run.fastestPoint, run.kinetic, run.contacts, run.goalCosine, run.jointCosine, run.releases, run.admissions,
                1.0 + static_cast<double>(run.resolves) / run.steps, 1e6 * run.penetration, static_cast<double>(run.iterations) / run.steps,
                static_cast<double>(run.residual), 100.0 * run.strain, run.finite ? "" : " (NOT FINITE)");
            std::printf("    contact: %d slides (%d with kinetic friction in the next solve), %d released in a stretch pass; friction audit: %lld after-solve "
                        "applications (largest growth %.2e m), %lld in-solve (largest move along the friction from the hold %.2e m)\n",
                run.slips, run.frictionSlides, run.stretchReleases, g_frictionAudit.applications, static_cast<double>(g_frictionAudit.worstGrowth),
                g_frictionAudit.solveApplications, static_cast<double>(g_frictionAudit.solveWorstAlong));
            if (run.drivenFrames > 0) {
                std::printf("    driven: %d frames, %d substeps (%.2f a frame); strain at frame ends %.3f%%, at substep ends %.3f%%; "
                            "stretch passes shortened %d, left out %d; pins up to %.2f mm inside a collider\n",
                    run.drivenFrames, run.drivenSubsteps, static_cast<double>(run.drivenSubsteps) / run.drivenFrames, 100.0 * run.strain,
                    100.0 * run.peakStrain, run.shortenedPasses, run.discardedPasses, 1e3 * run.pinDepth);
            }
        }
        // The same state under the cosserat solver (step S2): its frames are the rod's (groom rest space -> world), its
        // settings g_cosserat's (HAIR_COS_*), at HAIR_COS_SUBSTEPS substeps a frame (16 by default here).
        if (!Env("HAIR_ROD_REPLAY_VARIANTS")) {
            Strand s = guide.strand;
            RodSettings v = settings;
            const int perRodStep = Env("HAIR_COS_SUBSTEPS") ? std::max(std::atoi(Env("HAIR_COS_SUBSTEPS")) / 4, 1) : 4;
            v.substepSeconds = settings.substepSeconds / static_cast<float>(perRodStep);
            CosseratSettings c = g_cosserat;
            if (!Env("HAIR_COS_STRETCH")) c.stretchPasses = 1;
            // The traced velocity is a move over a rod substep: the same velocity over the cosserat substep.
            for (std::size_t i = 0; i < s.x.size(); ++i) s.previous[i] = s.x[i] - (guide.strand.x[i] - guide.strand.previous[i]) * (1.0f / static_cast<float>(perRodStep));
            double fastestEnd = 0.0, kinetic = 0.0;
            int samples = 0;
            const int steps = static_cast<int>(std::lround(seconds / v.substepSeconds));
            const int window = static_cast<int>(std::lround(1.0 / v.substepSeconds));
            for (int k = 0; k < steps; ++k) {
                CosseratSubstep(s, v, c, Float3{});
                if (k >= steps - window) {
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
    FoldDerivativeChecks();
    EnergyGradientCheck();
    PhysicsSuite();
    return g_failures;
}
