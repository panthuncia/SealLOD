// Tests of physically guided interpolation on the CPU (step S8b; HairInterpShared.h, the text the evaluate pass compiles):
// the rotation vector, the local solve's response, the force transfer's inverse, a strand rebuilt from its own guide's
// turns, arc length kept, and the penalty keeping a strand out of a plane without a kink. Run from HairCoreTests.cpp's
// main() (HAIR_INTERP_ONLY=1 alone).

#include "Hair/HairInterpShared.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <random>
#include <vector>

using namespace br::hair;

namespace {

    int g_failures = 0;

#define CHECK(condition) \
    do { \
        if (!(condition)) { \
            std::cerr << __FILE__ << "(" << __LINE__ << "): check failed: " #condition "\n"; \
            ++g_failures; \
        } \
    } while (false)

    float Distance(Float3 a, Float3 b) { return Length(a - b); }

    // The angle between two unit quaternions as rotations.
    float QuatAngle(HairQuat a, HairQuat b)
    {
        return Length(HairQuatRotationVector(HairQuatMul(a, HairQuatConjugate(b))));
    }

    HairQuat RandomQuat(std::mt19937& rng)
    {
        std::normal_distribution<float> n(0.0f, 1.0f);
        return HairQuatNormalize(HairQuatMake(Float3{ n(rng), n(rng), n(rng) }, n(rng)));
    }

    void TestRotationVector()
    {
        std::mt19937 rng(7);
        float worst = 0.0f;
        for (int i = 0; i < 200; ++i) {
            const HairQuat q = RandomQuat(rng);
            worst = std::max(worst, QuatAngle(HairQuatFromRotationVector(HairQuatRotationVector(q)), q));
        }
        CHECK(worst < 1.0e-5f);
        CHECK(Length(HairQuatRotationVector(HairQuatIdentity())) < 1.0e-7f);
    }

    void TestLocalSolve()
    {
        std::mt19937 rng(11);
        const Float3 rest = HairSfNormalize(Float3{ 0.3f, -0.9f, 0.2f }, Float3{ 0.0f, -1.0f, 0.0f });
        for (int i = 0; i < 50; ++i) {
            const HairQuat preferred = RandomQuat(rng);
            // No force: the preferred frame.
            CHECK(QuatAngle(HairPgiSolveSegment(preferred, rest, Float3{}), preferred) < 1.0e-6f);
            const Float3 direction = HairQuatRotate(preferred, rest);
            // A force along the segment does not turn it.
            CHECK(QuatAngle(HairPgiSolveSegment(preferred, rest, direction * 0.7f), preferred) < 1.0e-5f);
            // A small force across it turns it by about |s| about direction x s.
            Float3 across = Cross(direction, Float3{ 0.0f, 0.0f, 1.0f });
            across = HairSfNormalize(across, Float3{ 1.0f, 0.0f, 0.0f }) * 1.0e-3f;
            const HairQuat q = HairPgiSolveSegment(preferred, rest, across);
            const Float3 turn = HairQuatRotationVector(HairQuatMul(q, HairQuatConjugate(preferred)));
            CHECK(Length(turn - Cross(direction, across)) < 1.0e-5f);
        }
    }

    void TestForceFromTurn()
    {
        std::mt19937 rng(13);
        std::uniform_real_distribution<float> angle(0.01f, 1.3f);
        float worst = 0.0f;
        for (int i = 0; i < 200; ++i) {
            const HairQuat preferred = RandomQuat(rng);
            const Float3 rest = HairSfNormalize(Float3{ 0.1f, 1.0f, -0.4f }, Float3{ 0.0f, 1.0f, 0.0f });
            const Float3 direction = HairQuatRotate(preferred, rest);
            // A bend about an axis across the segment.
            const Float3 axis = HairSfNormalize(Cross(direction, HairSfNormalize(Float3{ 0.2f, 0.5f, 0.9f }, direction)), Float3{ 1.0f, 0.0f, 0.0f });
            const Float3 bend = axis * angle(rng);
            float twist = 1.0f;
            const Float3 force = HairPgiForceFromTurn(bend, direction, twist);
            CHECK(std::abs(twist) < 1.0e-5f);
            const HairQuat q = HairPgiSolveSegment(preferred, rest, force);
            worst = std::max(worst, Length(HairQuatRotationVector(HairQuatMul(q, HairQuatConjugate(preferred))) - bend));
        }
        CHECK(worst < 2.0e-4f);
    }

    // The penalty's gain and how many times a segment is solved again for it (the evaluate pass's).
    float g_penaltyGain = 1.0f;
    int g_penaltySolves = 2;

    // A rest helix and a deformed state of it: frames turned by a smooth bend and twist field, points following them.
    struct Rod {
        std::vector<Float3> rest;   // rest points
        std::vector<HairQuat> frames; // by segment, rest space -> world
        std::vector<Float3> x;      // points
    };

    Rod MakeRod(int segments, float amount)
    {
        Rod r;
        for (int i = 0; i <= segments; ++i) {
            const float t = static_cast<float>(i) / segments;
            r.rest.push_back(Float3{ 0.01f * std::cos(12.0f * t), -0.25f * t, 0.01f * std::sin(12.0f * t) });
        }
        HairQuat q = HairQuatIdentity();
        r.x.push_back(r.rest[0]);
        for (int i = 0; i < segments; ++i) {
            const float t = static_cast<float>(i) / segments;
            if (i > 0) q = HairQuatNormalize(HairQuatMul(HairQuatFromRotationVector(Float3{ amount * std::sin(3.0f * t), 0.3f * amount, amount * t } * (1.0f / segments)), q));
            r.frames.push_back(q);
            r.x.push_back(r.x.back() + HairQuatRotate(q, r.rest[i + 1] - r.rest[i]));
        }
        return r;
    }

    Float3 TurnAt(const Rod& g, float parameter)
    {
        const int segments = static_cast<int>(g.frames.size());
        const float along = std::clamp(parameter, 0.0f, 1.0f) * segments;
        const int k = std::min(static_cast<int>(along), segments);
        const float share = along - k;
        const auto joint = [&](int j) { return j <= 0 || j >= segments ? Float3{} : HairPgiJointTurn(g.frames[j - 1], g.frames[j]); };
        return (joint(k) * (1.0f - share) + joint(k + 1) * share) * static_cast<float>(segments);
    }

    // The evaluate pass's sweep (rotation transfer), one guide of weight 1, no target (drift 0) and no collider unless
    // `plane` (y >= planeHeight) is asked for, with the drift toward `target`.
    std::vector<Float3> Sweep(const Rod& guide, const std::vector<Float3>& rest, const std::vector<Float3>* target, float drift, bool plane,
        float planeHeight, int* penalties)
    {
        const int n = static_cast<int>(rest.size()) - 1;
        std::vector<Float3> x{ rest[0] };
        HairQuat frame = HairQuatIdentity();
        for (int p = 0; p < n; ++p) {
            const Float3 segment = rest[p + 1] - rest[p];
            const float length = Length(segment);
            const Float3 restDirection = HairSfNormalize(segment, Float3{ 0.0f, -1.0f, 0.0f });
            const HairQuat preferred = HairQuatNormalize(HairQuatMul(HairQuatFromRotationVector(TurnAt(guide, static_cast<float>(p) / n) * (1.0f / n)), frame));
            Float3 force{};
            if (target) force = HairPgiDriftForce(x[p], (*target)[p + 1], HairQuatRotate(preferred, restDirection), length) * drift;
            HairQuat q = HairPgiSolveSegment(preferred, restDirection, force);
            Float3 next = x[p] + HairQuatRotate(q, restDirection) * length;
            for (int solve = 0; plane && p + 1 >= 2 && solve < g_penaltySolves && next.y < planeHeight; ++solve) {
                force = force + HairPgiPenaltyForce(next.y - planeHeight, Float3{ 0.0f, 1.0f, 0.0f }, 0.0f, g_penaltyGain, length);
                q = HairPgiSolveSegment(preferred, restDirection, force);
                next = x[p] + HairQuatRotate(q, restDirection) * length;
                if (penalties) ++*penalties;
            }
            frame = q;
            x.push_back(next);
        }
        return x;
    }

    float PolylineLength(const std::vector<Float3>& x)
    {
        float sum = 0.0f;
        for (std::size_t i = 0; i + 1 < x.size(); ++i) sum += Distance(x[i + 1], x[i]);
        return sum;
    }

    void TestRebuildsItsGuide()
    {
        // A strand on its own guide's turns and rest shape is the guide.
        const Rod guide = MakeRod(32, 2.0f);
        const std::vector<Float3> x = Sweep(guide, guide.rest, nullptr, 0.0f, false, 0.0f, nullptr);
        float worst = 0.0f;
        for (std::size_t i = 0; i < x.size(); ++i) worst = std::max(worst, Distance(x[i], guide.x[i]));
        CHECK(worst < 1.0e-5f);
        // A finer strand of the same rest shape on the coarse guide: its curl and length kept, its shape near the guide's.
        const Rod coarse = MakeRod(8, 2.0f);
        Rod fineRest = MakeRod(32, 0.0f);
        const std::vector<Float3> fine = Sweep(coarse, fineRest.rest, nullptr, 0.0f, false, 0.0f, nullptr);
        CHECK(std::abs(PolylineLength(fine) - PolylineLength(fineRest.rest)) < 1.0e-5f);
        const Rod fineTruth = MakeRod(32, 2.0f);
        float tipError = Distance(fine.back(), fineTruth.x.back());
        CHECK(tipError < 0.01f); // the coarse guide's turns integrate to the fine strand's within a centimetre over 25 cm
    }

    void TestPenalty()
    {
        // A straight strand whose guide bends down through a plane (its joints turn it by 0.9 rad along its length; the
        // drift toward a target on the plane, at the default share): with the penalty no point (from the third) is more than
        // a millimetre into it, its length is kept, and no joint turns more sharply than where projecting the points onto the
        // plane would fold it.
        std::vector<Float3> rest;
        for (int i = 0; i <= 32; ++i) rest.push_back(Float3{ 0.25f * i / 32.0f, 0.0f, 0.0f });
        Rod still = MakeRod(32, 0.0f);
        for (int k = 0; k < 32; ++k) still.frames[k] = HairQuatAxisAngle(Float3{ 0.0f, 0.0f, -1.0f }, 0.9f * k / 32.0f);
        std::vector<Float3> target;
        for (int i = 0; i <= 32; ++i) target.push_back(Float3{ 0.25f * i / 32.0f, -0.01f, 0.0f });
        if (const char* v = std::getenv("HAIR_INTERP_GAIN")) g_penaltyGain = static_cast<float>(std::atof(v));
        if (const char* v = std::getenv("HAIR_INTERP_SOLVES")) g_penaltySolves = std::atoi(v);
        int penalties = 0;
        const std::vector<Float3> free = Sweep(still, rest, &target, 0.05f, false, 0.0f, nullptr);
        const std::vector<Float3> held = Sweep(still, rest, &target, 0.05f, true, -0.01f, &penalties);
        float deepestFree = 0.0f, deepestHeld = 0.0f, sharpest = 0.0f;
        for (std::size_t i = 2; i < held.size(); ++i) {
            deepestFree = std::max(deepestFree, -0.01f - free[i].y);
            deepestHeld = std::max(deepestHeld, -0.01f - held[i].y);
        }
        // The other way: the free strand's points projected onto the plane.
        std::vector<Float3> projected = free;
        for (std::size_t i = 2; i < projected.size(); ++i) projected[i].y = std::max(projected[i].y, -0.01f);
        float sharpestProjected = 0.0f;
        for (std::size_t i = 1; i + 1 < held.size(); ++i) {
            const auto turn = [&](const std::vector<Float3>& x) {
                const Float3 a = HairSfNormalize(x[i] - x[i - 1], Float3{ 1.0f, 0.0f, 0.0f }), b = HairSfNormalize(x[i + 1] - x[i], a);
                return std::acos(std::clamp(Dot(a, b), -1.0f, 1.0f));
            };
            sharpest = std::max(sharpest, turn(held));
            sharpestProjected = std::max(sharpestProjected, turn(projected));
        }
        if (std::getenv("HAIR_INTERP_VERBOSE")) std::cout << "penalty: free " << deepestFree << " held " << deepestHeld << " sharpest " << sharpest << " (projected " << sharpestProjected << ", length " << PolylineLength(projected) << ") penalties " << penalties << std::endl;
        CHECK(deepestFree > 0.005f); // the target does take it into the plane
        CHECK(penalties > 0);
        CHECK(deepestHeld < 0.001f);
        CHECK(sharpest <= sharpestProjected + 1.0e-3f); // no sharper than projecting the points, which also shortens it
        CHECK(std::abs(PolylineLength(held) - 0.25f) < 1.0e-5f);
    }

} // namespace

int RunHairInterpTests()
{
    g_failures = 0;
    TestRotationVector();
    TestLocalSolve();
    TestForceFromTurn();
    TestRebuildsItsGuide();
    TestPenalty();
    std::cout << "HairInterpTests: " << (g_failures == 0 ? "passed" : "FAILED") << " (" << g_failures << " failed checks)\n";
    return g_failures;
}
