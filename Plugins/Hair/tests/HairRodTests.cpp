// Tests of the rod solver: its rest state (HairRod.h) and a CPU version of its substep, the same steps in the same order
// as hairRod.hlsli and hairSimulate.hlsl with the rows, frames and block arithmetic of HairRodShared.h, the text the
// shader compiles. The head is a sphere collider about the origin and turns about it (the shake); the air is still or a
// gusting wind. Run from HairCoreTests.cpp's main() (HAIR_ROD_ONLY=1 runs these alone). The numbers it prints are the
// ones docs/hair.md quotes. HAIR_ROD_SHAKE=0|1|2 runs one reproduction (rest, hard shake, gusts) and prints it, with
// HAIR_ROD_BEND, HAIR_ROD_TWIST (GJ / EI), HAIR_ROD_SHAPE (shape pull at the tip), HAIR_ROD_NO_CONTACT (colliders only
// projected after the solve) and HAIR_ROD_NO_HEAD overriding the defaults.

#include "Hair/GroomBuilder.h"
#include "Hair/HairRod.h"
#include "Hair/HairRodShared.h"
#include "Hair/HairSagFree.h"
#include "Hair/ProceduralGroom.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <string>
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

    float EnvFloat(const char* name, float fallback)
    {
        const char* value = std::getenv(name);
        return value != nullptr ? static_cast<float>(std::atof(value)) : fallback;
    }

    // The solver's defaults (HairSimSettings' rod fields) that these tests run at.
    struct RodSettings {
        float substepSeconds = 1.0f / 240.0f;
        float bendCompliance = 1.0e-6f; // s^2
        float twistRatio = 0.7f;        // GJ / EI
        float shapeCompliance = 0.005f; // s^2 at the tip; 0: no pull
        Float3 gravity{ 0.0f, -9.81f, 0.0f };
        float damping = 3.0f;
        float friction = 0.3f;
        bool restForces = true;   // false: the plain rest state (no sag-free shift)
        bool contactSolve = true; // false: colliders only projected, after the solve (the sagfree solver's way)
        bool head = true;
    };

    RodSettings DefaultSettings()
    {
        RodSettings s;
        s.bendCompliance = EnvFloat("HAIR_ROD_BEND", s.bendCompliance);
        s.twistRatio = EnvFloat("HAIR_ROD_TWIST", s.twistRatio);
        s.shapeCompliance = EnvFloat("HAIR_ROD_SHAPE", s.shapeCompliance);
        s.contactSolve = std::getenv("HAIR_ROD_NO_CONTACT") == nullptr;
        s.head = std::getenv("HAIR_ROD_NO_HEAD") == nullptr;
        s.restForces = std::getenv("HAIR_ROD_PLAIN") == nullptr;
        return s;
    }

    // The head's radius: the stress grooms'; HAIR_ROD_GROOM=sim runs hair_sim.cs's groom on its 0.5 m sphere instead.
    float kHeadRadius = 0.09f;
    constexpr float kMargin = 0.002f;
    constexpr float kContactBand = 1.0e-5f; // a point this close to the margin's surface is in contact
    constexpr float kFrictionBand = 5.0e-4f; // and this close takes friction (HAIR_ROD_FRICTION_BAND in the shader)

    struct Strand {
        std::vector<Float3> rest; // groom space; the head turns it into the world by `root`
        RodRest rod;
        Float3 normal;
        std::vector<Float3> x, previous, rigid;
        std::vector<HairQuat> frames; // by segment
        HairQuat root = HairQuatIdentity();
        HairQuat previousRoot = HairQuatIdentity();
    };

    float ForceScale(const RodSettings& s) { return s.restForces ? Length(s.gravity) / kSagFreeBuildGravity : 0.0f; }

    Float3 RestDirection(const Strand& strand, int k) { return HairSfNormalize(strand.rest[k + 1] - strand.rest[k], strand.normal); }

    float SegmentLength(const Strand& strand, int k) { return Length(strand.rest[k + 1] - strand.rest[k]); }

    // Joint k's (between frames k-1 and k) twist compliance and rest twist.
    // Point i's bend rows' compliance (they measure segment i-1 in its parent's frame).
    float BendCompliance(const Strand& strand, int i, const RodSettings& s) { return HairRodBendCompliance(s.bendCompliance, SegmentLength(strand, i - 1)); }
    float TwistCompliance(const Strand& strand, int k, const RodSettings& s)
    {
        return HairRodTwistCompliance(BendCompliance(strand, k + 1, s), s.twistRatio, SegmentLength(strand, k));
    }
    float RestTwist(const Strand& strand, int k, const RodSettings& s)
    {
        return HairRodRestTwist(strand.rod.twists[k + 1], TwistCompliance(strand, k, s), ForceScale(s));
    }
    // Point i's sag-free move of its rest offset.
    Float3 RestShift(const Strand& strand, int i, const RodSettings& s)
    {
        return HairRodRestShift(strand.rod.bend[i], BendCompliance(strand, i, s), ForceScale(s), SegmentLength(strand, i - 1));
    }

    // The colliders: the head, a sphere about the origin, and (the stress grooms') hair_stress.cs's neck, a capsule under
    // it along the turning axis. The point on the nearer surface's axis and its gap to the surface plus the margin.
    bool g_neck = true;
    Float3 NearestAxisPoint(Float3 x, float& gap)
    {
        gap = Length(x) - (kHeadRadius + kMargin);
        Float3 nearest{};
        if (g_neck) {
            const float y = std::clamp(x.y, -0.288f, -0.081f);
            const Float3 axis{ 0.0f, y, 0.0f };
            const float neckGap = Length(x - axis) - (0.0504f + kMargin);
            if (neckGap < gap) {
                gap = neckGap;
                nearest = axis;
            }
        }
        return nearest;
    }

    Float3 ContactNormal(const Strand& strand, int j, const RodSettings& s)
    {
        if (j < 2 || !s.head || !s.contactSolve) return Float3{};
        float gap;
        const Float3 axis = NearestAxisPoint(strand.x[j], gap);
        return gap <= kContactBand ? Normalize(strand.x[j] - axis) : Float3{};
    }

    HairRodRows Rows(const Strand& strand, int i, const RodSettings& s)
    {
        const float scale = ForceScale(s);
        return HairMakeRodRows(strand.x[i], strand.x[i - 1], strand.x[i - 2], strand.frames[i - 2], RestDirection(strand, i - 2), strand.frames[i - 1],
            RestDirection(strand, i - 1), strand.rest[i] - strand.rest[i - 1], RestShift(strand, i, s),
            HAIR_SAGFREE_STRETCH_COMPLIANCE * strand.rod.tensions[i] * scale, RestTwist(strand, i - 1, s), strand.normal);
    }

    // Frames parallel transported from the root along the strand as it is (Bishop frames, no twist): where a guide
    // starts.
    void ResetFrames(Strand& strand)
    {
        const int n = static_cast<int>(strand.x.size());
        strand.frames[0] = HairRodRootFrame(strand.root, RestDirection(strand, 0), HairSfNormalize(strand.x[1] - strand.x[0], strand.normal));
        for (int k = 1; k + 1 < n; ++k) {
            strand.frames[k] = HairRodNextFrame(strand.frames[k - 1], RestDirection(strand, k - 1), RestDirection(strand, k),
                HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal), 0.0f);
        }
    }

    // The frames after the substep's moves (hairRod.hlsli's HairRodUpdateFrames): each is carried to its segment's new
    // direction (time-parallel transport, which is what the rows assumed), then the frames' turns about their segments
    // are solved for with the points held: one Newton step of the energy over the turns (each joint's twist, and the
    // bend of the point whose goal each frame carries), a tridiagonal system eliminated from the tip and solved from
    // the root.
    void UpdateFrames(Strand& strand, const RodSettings& s)
    {
        const int n = static_cast<int>(strand.x.size());
        const int last = n - 2;
        const float scale = ForceScale(s);
        std::vector<HairQuat> carried(static_cast<std::size_t>(n - 1));
        std::vector<Float3> direction(static_cast<std::size_t>(n - 1));
        for (int k = 0; k <= last; ++k) {
            direction[k] = HairSfNormalize(strand.x[k + 1] - strand.x[k], HairQuatRotate(strand.frames[k], RestDirection(strand, k)));
            carried[k] = k == 0 ? HairRodRootFrame(strand.root, RestDirection(strand, 0), direction[0])
                                : HairRodTransportFrame(strand.frames[k], RestDirection(strand, k), direction[k]);
        }
        std::vector<float> pivot(static_cast<std::size_t>(n - 1)), reduced(static_cast<std::size_t>(n - 1));
        float nextCoupling = 0.0f, nextResidual = 0.0f, nextPivot = 1.0f, nextReduced = 0.0f;
        for (int k = last; k >= 1; --k) {
            HairRodTwistLoad load{ 0.0f, 0.0f };
            if (k + 2 < n) {
                const int i = k + 2;
                const float compliance = BendCompliance(strand, i, s);
                const Float3 goal = HairQuatRotate(carried[k], strand.rest[i] - strand.rest[i - 1] + RestShift(strand, i, s));
                load = HairRodBendTwistLoad(direction[k], goal, strand.x[i] - strand.x[i - 1], compliance);
            }
            const float coupling = 1.0f / TwistCompliance(strand, k, s);
            const float residual = HairRodTwistAngle(carried[k - 1], RestDirection(strand, k - 1), carried[k], RestDirection(strand, k), direction[k]) -
                RestTwist(strand, k, s);
            // Row k: (stiffness + b_k + b_{k+1}) d_k - b_k d_{k-1} - b_{k+1} d_{k+1} = force - b_k r_k + b_{k+1} r_{k+1}.
            const float diagonal = load.stiffness + coupling + nextCoupling;
            const float rhs = load.force - coupling * residual + nextCoupling * nextResidual;
            pivot[k] = diagonal - (k < last ? nextCoupling * nextCoupling / nextPivot : 0.0f);
            reduced[k] = rhs + (k < last ? nextCoupling * nextReduced / nextPivot : 0.0f);
            nextCoupling = coupling;
            nextResidual = residual;
            nextPivot = pivot[k];
            nextReduced = reduced[k];
        }
        strand.frames[0] = carried[0];
        float turn = 0.0f;
        for (int k = 1; k <= last; ++k) {
            turn = (reduced[k] + turn / TwistCompliance(strand, k, s)) / pivot[k];
            strand.frames[k] = HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction[k], turn), carried[k]));
        }
    }

    // The combined solve (hairRod.hlsli's): the banded system of four rows a point with the contact filter.
    void BandedSolve(Strand& strand, const RodSettings& s)
    {
        const int n = static_cast<int>(strand.x.size());
        const float h2 = s.substepSeconds * s.substepSeconds;
        std::vector<HairBlock4> lowerNear(static_cast<std::size_t>(n)), lowerDiag(static_cast<std::size_t>(n));
        std::vector<Float4> y(static_cast<std::size_t>(n));
        std::vector<Float3> normals(static_cast<std::size_t>(n));
        for (int j = 0; j < n; ++j) normals[j] = ContactNormal(strand, j, s);
        HairRodRows previous{}, previous2{};
        HairBlock4 lDiag1 = HairBlock4Diagonal({ 1, 1, 1, 1 }), lDiag2 = lDiag1, lBefore1 = HairBlock4Zero();
        Float4 y1{}, y2{};
        for (int i = 2; i < n; ++i) {
            const HairRodRows rows = Rows(strand, i, s);
            const float bend = BendCompliance(strand, i, s);
            const HairBlock4 compliance = HairBlock4Diagonal(
                Float4{ bend, bend, HAIR_SAGFREE_STRETCH_COMPLIANCE, bend / s.twistRatio } * (1.0f / h2));
            HairBlock4 diagonal = HairBlock4Add(HairGrad4Outer(rows.own, rows.own, normals[i]), compliance);
            HairBlock4 nearBlock = HairBlock4Zero(), farBlock = HairBlock4Zero();
            if (i - 1 >= 2) {
                diagonal = HairBlock4Add(diagonal, HairGrad4Outer(rows.parent, rows.parent, normals[i - 1]));
                nearBlock = HairGrad4Outer(rows.parent, previous.own, normals[i - 1]);
            }
            if (i - 2 >= 2) {
                diagonal = HairBlock4Add(diagonal, HairGrad4Outer(rows.grand, rows.grand, normals[i - 2]));
                nearBlock = HairBlock4Add(nearBlock, HairGrad4Outer(rows.grand, previous.parent, normals[i - 2]));
                farBlock = HairGrad4Outer(rows.grand, previous2.own, normals[i - 2]);
            }
            HairBlock4 lNear, lDiag;
            Float4 yi;
            HairFactorRow4(diagonal, nearBlock, farBlock, Float4{} - rows.value, lDiag1, lBefore1, y1, lDiag2, y2, lNear, lDiag, yi);
            lowerNear[i] = lNear;
            lowerDiag[i] = lDiag;
            y[i] = yi;
            previous2 = previous;
            previous = rows;
            lDiag2 = lDiag1;
            lDiag1 = lDiag;
            lBefore1 = lNear;
            y2 = y1;
            y1 = yi;
        }
        std::vector<Float3> moved(static_cast<std::size_t>(n));
        Float4 lambda1{}, lambda2{};
        HairRodRows next{}, next2{};
        for (int i = n - 1; i >= 2; --i) {
            const HairRodRows rows = Rows(strand, i, s);
            const HairBlock4 nearAfter = i + 1 < n ? lowerNear[i + 1] : HairBlock4Zero();
            const HairBlock4 farAfterT = i + 2 < n ? HairBlock4Transpose(HairGrad4Outer(next2.grand, rows.own, normals[i])) : HairBlock4Zero();
            const Float4 lambda = HairBackRow4(lowerDiag[i], y[i], nearAfter, lambda1, farAfterT, lambda2);
            moved[i] = moved[i] + HairGrad4Apply(rows.own, lambda);
            if (i - 1 >= 2) moved[i - 1] = moved[i - 1] + HairGrad4Apply(rows.parent, lambda);
            if (i - 2 >= 2) moved[i - 2] = moved[i - 2] + HairGrad4Apply(rows.grand, lambda);
            // A point is written when the loop reaches it: the rows of i+1 and i+2 that also move it came first.
            strand.x[i] = strand.x[i] + HairContactFilter(moved[i], normals[i]);
            next2 = next;
            next = rows;
            lambda2 = lambda1;
            lambda1 = lambda;
        }
    }

    void Collide(Strand& strand, const RodSettings& s, bool friction)
    {
        if (!s.head) return;
        for (std::size_t j = 2; j < strand.x.size(); ++j) {
            float gap;
            const Float3 axis = NearestAxisPoint(strand.x[j], gap);
            // A point the solve held on the surface, or that its tangential move left just above it, is in contact too:
            // it takes friction (without, strands lying on the head kept sliding round it).
            if (gap >= (friction ? kFrictionBand : 0.0f)) continue;
            const Float3 normal = Normalize(strand.x[j] - axis);
            strand.x[j] = strand.x[j] - normal * std::min(gap, 0.0f);
            if (friction) {
                // The head turns about its centre: its surface moves with the root's rotation.
                const Float3 surfaceStep = HairQuatRotate(strand.root, HairQuatRotate(HairQuatConjugate(strand.previousRoot), strand.x[j])) - strand.x[j];
                const Float3 relative = strand.x[j] - strand.previous[j] - surfaceStep;
                const float outward = Dot(relative, normal);
                const Float3 kept = (relative - normal * outward) * (1.0f - s.friction) + normal * std::max(outward, 0.0f);
                strand.previous[j] = strand.x[j] - kept - surfaceStep;
            }
        }
    }

    void StretchSolve(Strand& strand)
    {
        const int n = static_cast<int>(strand.x.size());
        std::vector<float> pivot(static_cast<std::size_t>(n)), solved(static_cast<std::size_t>(n));
        Float3 normalBefore{};
        float pivotBefore = 1.0f, solvedBefore = 0.0f;
        for (int c = 1; c + 1 < n; ++c) {
            const Float3 delta = strand.x[c + 1] - strand.x[c];
            const Float3 normal = Normalize(delta);
            const float lowerWeight = c == 1 ? 0.0f : 1.0f;
            const float offDiagonal = -lowerWeight * Dot(normalBefore, normal);
            const float pv = lowerWeight + 1.0f - offDiagonal * offDiagonal / pivotBefore;
            const float sv = (Length(strand.rest[c + 1] - strand.rest[c]) - Length(delta) - offDiagonal * solvedBefore) / pv;
            pivot[c + 1] = pv;
            solved[c + 1] = sv;
            normalBefore = normal;
            pivotBefore = pv;
            solvedBefore = sv;
        }
        Float3 normalAfter{};
        float multiplierAfter = 0.0f;
        for (int c = n - 2; c >= 1; --c) {
            const Float3 normal = Normalize(strand.x[c + 1] - strand.x[c]);
            const float multiplier = solved[c + 1] + Dot(normal, normalAfter) * multiplierAfter / pivot[c + 1];
            strand.x[c + 1] = strand.x[c + 1] + normal * multiplier - normalAfter * multiplierAfter;
            normalAfter = normal;
            multiplierAfter = multiplier;
        }
    }

    void Turn(Strand& strand, HairQuat root)
    {
        strand.previousRoot = strand.root;
        strand.root = root;
        for (std::size_t j = 0; j < strand.rest.size(); ++j) strand.rigid[j] = HairQuatRotate(root, strand.rest[j]);
    }

    // One substep: kinematic root, integrate (drag across the strand at `damping` and along it at half that, toward the
    // air; gravity), the optional shape pull, colliders projected (points in contact are then held on the surface by the
    // solve), the combined solve, collide and the exact stretch solve three times, collide with friction, the frames'
    // update.
    void Substep(Strand& strand, const RodSettings& s, Float3 air)
    {
        const int n = static_cast<int>(strand.x.size());
        const float h = s.substepSeconds;
        for (int j = 0; j < 2; ++j) {
            strand.previous[j] = strand.x[j];
            strand.x[j] = strand.rigid[j];
        }
        const float across = 1.0f - std::exp(-s.damping * h), along = 1.0f - std::exp(-0.5f * s.damping * h);
        for (int j = 2; j < n; ++j) {
            Float3 step = strand.x[j] - strand.previous[j];
            const Float3 tangent = HairSfNormalize(strand.x[j] - strand.x[j - 1], strand.normal);
            const Float3 relative = air * h - step;
            const Float3 relativeAlong = tangent * Dot(relative, tangent);
            step = step + (relative - relativeAlong) * across + relativeAlong * along;
            strand.previous[j] = strand.x[j];
            strand.x[j] = strand.x[j] + step + s.gravity * (h * h);
        }
        for (int j = 2; j < n && s.shapeCompliance > 0.0f; ++j) {
            const float u = static_cast<float>(j) / static_cast<float>(n - 1);
            const float c = s.shapeCompliance * u * u / (h * h);
            strand.x[j] = strand.x[j] + (strand.rigid[j] - strand.x[j]) * (1.0f / (1.0f + c));
        }
        if (s.contactSolve) Collide(strand, s, false);
        BandedSolve(strand, s);
        for (int pass = 0; pass < 3; ++pass) { // HAIR_ROD_STRETCH_PASSES
            Collide(strand, s, false);
            StretchSolve(strand);
        }
        Collide(strand, s, true);
        UpdateFrames(strand, s);
    }

    std::vector<Strand> GuidesOf(const ProceduralGroomSettings& groomSettings, std::uint32_t maxVertexLevel, std::uint32_t guides)
    {
        GroomBuildSettings build;
        build.maxVertexLevel = maxVertexLevel;
        build.minVertexLevel = maxVertexLevel;
        build.maxGuideCount = guides;
        BuiltGroom groom;
        std::string error;
        const bool built = BuildGroom(GenerateGroomOnSphereCap(groomSettings), nullptr, build, groom, &error);
        CHECK(built);
        std::vector<Strand> strands;
        std::size_t row = 0u;
        for (std::uint32_t rank = 0; rank < groom.GuideCount(); ++rank) {
            const std::uint32_t strandIndex = groom.guideStrandIndices[rank];
            const HairStrandRecord& record = groom.strands[strandIndex];
            const HairClusterHeader& cluster = groom.clusters[record.clusterIndex];
            const std::uint32_t count = HairStrandPointCount(cluster.vertexLevel);
            Strand strand;
            for (std::uint32_t i = 0; i < count; ++i) strand.rest.push_back(DecodeHairPointPosition(cluster, groom.points[record.pointOffset + i]));
            strand.rod = UnpackRodRest(std::span<const HairGuideRodRest>(groom.guideRodRest).subspan(row, count));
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
                    const Float3 value = strand.x[i] - strand.x[i - 1] - goal;
                    const Float3 across = HairSfNormalize(goal, d);
                    const Float3 perpendicular = value - across * Dot(across, value);
                    e += 0.5 * Dot(perpendicular, perpendicular) / compliance;
                }
                const double twist = HairRodTwistAngle(frames[k - 1], RestDirection(strand, k - 1), frames[k], RestDirection(strand, k), d) - RestTwist(strand, k, s);
                e += 0.5 * twist * twist / TwistCompliance(strand, k, s);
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
        for (int iteration = 0; iteration < 8; ++iteration) UpdateFrames(strand, s);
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
                Substep(strand, s, air);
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
        std::cout << "rod: " << name << ", " << what << ": stretch max " << r.stretchMax * 100.0f << "% (" << r.blownUp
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
        if (const char* shake = std::getenv("HAIR_ROD_SHAKE")) {
            const int mode = std::atoi(shake);
            Print(name, mode == 1 ? "shake_hard, 3 s" : (mode == 2 ? "wind_gust, 4 s" : "rest, 2 s"),
                Run(strands, settings, mode, mode == 0 ? 2.0f : (mode == 1 ? 3.0f : 4.0f)));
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
        CHECK(residual.force < 1.0e-3f * 9.81f);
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

int RunHairRodTests()
{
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
