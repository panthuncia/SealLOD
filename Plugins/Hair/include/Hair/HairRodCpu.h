#pragma once

// A CPU version of the rod solver's substep, shared by the rod's tests and, since step S4b, by the rest state's stability
// check at build (RodStabilityCheck in HairRod.h; HairRodStability.cpp): the same steps in the
// same order as hairRod.hlsli and hairSimulate.hlsl, with the rows, frames, contact and block arithmetic of
// HairRodShared.h, the text the shader compiles. The colliders are capsules in the head's space, which turns about the
// origin and moves by the strand's offset: a sphere about the origin (the head), and for the stress grooms
// hair_stress.cs's neck capsule under it and, with `body`, its shoulders and torso. With Strand::hasBody the body
// capsules are in a body space of their own instead (MoveBody), as hair_stress.cs's body entity is since step S3.

#include "Hair/HairRod.h"
#include "Hair/HairRodShared.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace br::hair::rodcpu {

// A capsule in the head's space (a sphere when a == b), or with `body` in the body's (Strand::hasBody).
struct Capsule {
    Float3 a{};
    Float3 b{};
    float radius = 0.0f;
    bool body = false;
};

// Step S4c's options as every RodSettings starts (false, as the runtime's): HairCoreTests sets them from HAIR_ROD_TEST_ADMIT
// and HAIR_ROD_TEST_FOLD, so that every CPU test can be run with them on.
inline bool g_defaultAdmit = false;
inline bool g_defaultFold = false;

// The solver's defaults (HairSimSettings' rod fields and GroomPhysicalMaterial's).
struct RodSettings {
    float substepSeconds = 1.0f / 240.0f;
    float bendCompliance = RodCompliancesOf(GroomPhysicalMaterial{}).bendCompliance; // s^2, a bend row's at 1 cm segments
    float twistRatio = RodCompliancesOf(GroomPhysicalMaterial{}).twistRatio;         // GJ / EI
    float shapeCompliance = 0.005f; // s^2 at the tip; 0: no pull
    Float3 gravity{ 0.0f, -9.81f, 0.0f };
    float damping = GroomPhysicalMaterial{}.drag; // 1/s: the groom's drag
    float staticFriction = GroomPhysicalMaterial{}.staticFriction;
    float kineticFriction = GroomPhysicalMaterial{}.kineticFriction;
    bool restForces = true;   // false: the plain rest state (no sag-free shift)
    bool contactSolve = true; // false: colliders only projected, after the solve
    bool head = true;         // the head (and neck, and body) colliders exist
    float headRadius = 0.09f;
    bool neck = true;
    bool body = false; // hair_stress.cs's shoulders and torso (HAIR_STRESS_BODY)
    float neckRadius = 0.0504f; // hair_stress.cs's (a Yuksel model's: 0.045)
    float bodyDrop = 0.0f;      // metres the shoulders and torso sit lower (a Yuksel model's: 0.05)
    float margin = 0.002f;
    // Test loads, per unit mass as the solve's quantities are: an acceleration of the tip point, and a generalized force
    // on the last frame's turn about its segment (the twist step's units).
    Float3 tipLoad{};
    float tipTorque = 0.0f;
    // Extra colliders in the head's space, after the others (tests).
    std::vector<Capsule> extra;
    // Diagnostic: above 0, stage 2's friction in place of Coulomb's (this share of the sliding velocity lost per substep
    // within 0.5 mm of a surface).
    float legacyFriction = 0.0f;
    float legacyBand = 5.0e-4f; // its band
    bool legacyInward = true;   // and whether it took the inward velocity off
    // Diagnostic: false holds every contact for the whole solve (stage 2's bilateral lock).
    bool unilateral = true;
    // Diagnostic: false drops the outward velocity the last collision would keep (what a projection gave the point).
    bool keepOutward = true;
    // Diagnostic: carry each frame to its segment's integrated direction before the rows are built (the shader does).
    bool carryFrames = true;
    // The frames' Newton steps a substep: at most this many, until no frame turns by more than twistTolerance (the
    // shader's HAIR_ROD_TWIST_ITERATIONS and HAIR_ROD_TWIST_TOLERANCE).
    int twistIterations = 4;
    float twistTolerance = 1.0e-4f;
    // Diagnostics (step S3): Coulomb friction in the last collision of the substep (after the stretch solves) and not the
    // first; and its bound from the projections' normal reaction only, without what the solve's contact filter took out.
    bool frictionLast = false;
    bool frictionProjectionOnly = false;
    int contactSolves = 3; // kContactSolves: the most solves a substep takes (the last keeps the contacts it has)
    // Static friction inside the solve (step S3; hair.sim rod_stick, off by default as there): a point in contact starts
    // the solve held on the collider's material point it lay on (W = 0), and slides (W = I - n n^T, kinetic friction
    // after) only when holding it would take more than mu_s times its normal reaction.
    bool stickInSolve = false;
    // The bend rows as the exact gradient of the bend energy (step S4b; hair.sim rod_exact_bend, off by default as there).
    bool exactBend = false;
    // Diagnostic (step S4b): a factor on the twist rows' stiffness in the position solve only (the frames' update keeps
    // the material's): 0 leaves the twist's push on the points out of the solve.
    float solveTwistScale = 1.0f;
    // Step S4c (hair.sim rod_admit, rod_fold; off by default as there): contact admission (a free point a solve takes into
    // a collider is a contact row of the next solve, with its gap: HairRodAdmittedMove) and the fold-aware bend energy
    // (HairMakeBendRowFold, HairRodBendTwistLoadFold, the twist's guard HAIR_ROD_FOLD_GUARD_SMALL in rows and frames alike).
    bool admitContacts = g_defaultAdmit;
    bool foldBend = g_defaultFold;
    // Diagnostic (step S4c): which parts of foldBend are on: 1 the bend rows and their frame load, 2 the twist's small guard, 3 both.
    int foldParts = 3;
};

inline bool g_holdInStretch = false; // StretchSolve's holdFixed in Substep (a test variant, step S4a)
inline constexpr float kContactBand = 1.0e-5f; // a point this close to the margin's surface is in contact (HAIR_ROD_CONTACT_BAND)
inline constexpr int kContactSolves = 3;       // HAIR_ROD_CONTACT_SOLVES

// Every application of Coulomb friction (Collide), for the test that it never adds energy against the surface: the
// largest growth of a point's slide relative to the collider's material point that a friction move made (metres; at
// most rounding), and the largest component of a move along the slide (it should only ever oppose it).
struct FrictionAudit {
    long long applications = 0;
    float worstGrowth = 0.0f;
    float worstAlong = 0.0f;
};
inline thread_local FrictionAudit g_frictionAudit; // per thread: the stability check runs guides on several

// Diagnostic: called by Substep after each of its phases (the phase's number), for energy accounting.
inline void (*g_substepHook)(int phase, const struct Strand& strand, float h) = nullptr;

struct Strand {
    std::vector<Float3> rest; // groom space; the root turns it into the world by `root` (and moves it by `offset`)
    RodRest rod;
    Float3 normal;
    std::vector<Float3> x, previous, rigid;
    std::vector<HairQuat> frames; // by segment
    std::vector<float> reaction;  // by point, within a substep: the normal reaction its contacts gave it (metres)
    std::vector<Float3> lastVelocity; // by point: the cosserat solver's velocity a substep ago (HairCosseratCpu.h)
    std::vector<float> stiffness; // by point: its rows' stiffness factor (local stiffening, step S4a: RodStiffening); empty: 1
    HairQuat root = HairQuatIdentity();
    HairQuat previousRoot = HairQuatIdentity();
    Float3 offset{};
    Float3 previousOffset{};
    // The length of the last substep, when substeps change length between frames (Frame): a point's last move is its
    // velocity over that long, as the shader's solverSeconds. 0: every substep is s.substepSeconds.
    float lastSubstepSeconds = 0.0f;
    // Static friction in the solve (RodSettings::stickInSolve): the points held on a collider this substep (1; 2: held,
    // then slid in a solve) and the move holding them took (HoldOnSurfaces).
    std::vector<char> stuck;
    std::vector<Float3> held;
    // The body's pose (MoveBody), which `body` capsules follow when hasBody; without it they follow the root.
    bool hasBody = false;
    HairQuat body = HairQuatIdentity();
    HairQuat previousBody = HairQuatIdentity();
    Float3 bodyOffset{};
    Float3 previousBodyOffset{};
};

// What the last substep did, for tests and the trace replay.
struct SubstepStats {
    int releases = 0;     // contact normals let go of
    int resolves = 0;     // solves taken again
    int iterations = 0;   // the frames' Newton steps
    float residual = 0.0f; // the largest turn the last one made
    int tunnels = 0;       // points a collider passed through (Collide's count)
    int slips = 0;         // held points that slid (stickInSolve)
    int admissions = 0;    // contacts the solves crossed and took in (admitContacts)
    float solvePenetration = 0.0f; // the deepest a point ended the last solve inside a collider, before the projections (metres)
};

inline float ForceScale(const RodSettings& s) { return s.restForces ? Length(s.gravity) / kRodBuildGravity : 0.0f; }

inline Float3 RestDirection(const Strand& strand, int k) { return HairSfNormalize(strand.rest[k + 1] - strand.rest[k], strand.normal); }

inline float SegmentLength(const Strand& strand, int k) { return Length(strand.rest[k + 1] - strand.rest[k]); }

// Point i's bend rows' compliance (they measure segment i-1 in its parent's frame).
inline float BendCompliance(const Strand& strand, int i, const RodSettings& s)
{
    const float factor = static_cast<std::size_t>(i) < strand.stiffness.size() ? std::max(strand.stiffness[i], 1.0f) : 1.0f;
    return HairRodBendCompliance(s.bendCompliance, SegmentLength(strand, i - 1)) / factor;
}
// Joint k's (between frames k-1 and k) twist compliance and rest twist.
inline float TwistCompliance(const Strand& strand, int k, const RodSettings& s)
{
    return HairRodTwistCompliance(BendCompliance(strand, k + 1, s), s.twistRatio, SegmentLength(strand, k));
}
inline float RestTwist(const Strand& strand, int k, const RodSettings& s)
{
    return HairRodRestTwist(strand.rod.twists[k + 1], TwistCompliance(strand, k, s), ForceScale(s));
}
// Point i's sag-free move of its rest offset.
inline Float3 RestShift(const Strand& strand, int i, const RodSettings& s)
{
    return HairRodRestShift(strand.rod.bend[i], BendCompliance(strand, i, s), ForceScale(s), SegmentLength(strand, i - 1));
}

// The colliders in the head's space, in the shader's order (hair_stress.cs's: head, neck, shoulders, torso).
inline std::vector<Capsule> Colliders(const RodSettings& s)
{
    std::vector<Capsule> colliders;
    if (s.head) {
        colliders.push_back({ Float3{}, Float3{}, s.headRadius });
        if (s.neck) colliders.push_back({ Float3{ 0.0f, -0.081f, 0.0f }, Float3{ 0.0f, -0.288f, 0.0f }, s.neckRadius });
        if (s.body) {
            colliders.push_back({ Float3{ -0.17f, -0.26f - s.bodyDrop, 0.0f }, Float3{ 0.17f, -0.26f - s.bodyDrop, 0.0f }, 0.05f, true });
            colliders.push_back({ Float3{ 0.0f, -0.36f - s.bodyDrop, 0.0f }, Float3{ 0.0f, -0.66f - s.bodyDrop, 0.0f }, 0.13f, true });
        }
    }
    colliders.insert(colliders.end(), s.extra.begin(), s.extra.end());
    return colliders;
}

// A point's gap to a collider's surface plus the margin, and the nearest point of its axis, colliders where the root now
// has them.
inline bool FollowsBody(const Strand& strand, const Capsule& c) { return c.body && strand.hasBody; }

// A capsule's end in the world now (`previous`: at the pose before the last Turn or MoveBody).
inline Float3 CapsulePoint(const Strand& strand, const Capsule& c, Float3 p, bool previous = false)
{
    if (FollowsBody(strand, c)) {
        return previous ? HairQuatRotate(strand.previousBody, p) + strand.previousBodyOffset : HairQuatRotate(strand.body, p) + strand.bodyOffset;
    }
    return previous ? HairQuatRotate(strand.previousRoot, p) + strand.previousOffset : HairQuatRotate(strand.root, p) + strand.offset;
}

inline float CapsuleGap(const Strand& strand, const Capsule& c, Float3 x, float margin, Float3& nearest)
{
    const Float3 a = CapsulePoint(strand, c, c.a);
    const Float3 b = CapsulePoint(strand, c, c.b);
    const Float3 axis = b - a;
    const float axisSquared = Dot(axis, axis);
    const float t = axisSquared > 1.0e-12f ? std::clamp(Dot(x - a, axis) / axisSquared, 0.0f, 1.0f) : 0.0f;
    nearest = a + axis * t;
    return Length(x - nearest) - (c.radius + margin);
}

// The smallest gap over the colliders (1e6 without), and that collider's normal.
inline float NearestGap(const Strand& strand, Float3 x, const RodSettings& s, Float3* normal = nullptr)
{
    float best = 1.0e6f;
    for (const Capsule& c : Colliders(s)) {
        Float3 nearest;
        const float gap = CapsuleGap(strand, c, x, s.margin, nearest);
        if (gap < best) {
            best = gap;
            if (normal) *normal = HairSfNormalize(x - nearest, Float3{ 0.0f, 1.0f, 0.0f });
        }
    }
    return best;
}

// The first two colliders' normals at a point on their surface (hairRod.hlsli's HairRodContactNormals).
inline void ContactNormals(const Strand& strand, int j, const RodSettings& s, Float3& a, Float3& b)
{
    a = b = Float3{};
    if (j < 2 || !s.contactSolve) return;
    int found = 0;
    for (const Capsule& c : Colliders(s)) {
        Float3 nearest;
        if (CapsuleGap(strand, c, strand.x[j], s.margin, nearest) <= kContactBand && found < 2) {
            (found == 0 ? a : b) = HairSfNormalize(strand.x[j] - nearest, Float3{ 0.0f, 1.0f, 0.0f });
            ++found;
        }
    }
}

// How far the collider's material point under x moves over the substep: the head's rigid motion from the last root to
// this one (or, for a capsule that follows the body, the body's).
inline Float3 SurfaceStep(const Strand& strand, Float3 x, const Capsule* c = nullptr)
{
    if (c && FollowsBody(strand, *c)) {
        const Float3 local = HairQuatRotate(HairQuatConjugate(strand.body), x - strand.bodyOffset);
        return x - (HairQuatRotate(strand.previousBody, local) + strand.previousBodyOffset);
    }
    const Float3 local = HairQuatRotate(HairQuatConjugate(strand.root), x - strand.offset);
    return x - (HairQuatRotate(strand.previousRoot, local) + strand.previousOffset);
}

inline HairRodRows Rows(const Strand& strand, int i, const RodSettings& s)
{
    const float scale = ForceScale(s);
    const auto make = [&](bool fold) {
        return HairMakeRodRowsFold(strand.x[i], strand.x[i - 1], strand.x[i - 2], strand.frames[i - 2], RestDirection(strand, i - 2), strand.frames[i - 1],
            RestDirection(strand, i - 1), strand.rest[i] - strand.rest[i - 1], RestShift(strand, i, s),
            HAIR_ROD_STRETCH_COMPLIANCE * strand.rod.tensions[i] * scale, RestTwist(strand, i - 1, s), strand.normal, s.exactBend, fold);
    };
    if (!s.foldBend || s.foldParts == 3) return make(s.foldBend);
    // A diagnostic split: the bend rows of one form with the twist row of the other.
    HairRodRows rows = make(s.foldParts == 1), twist = make(s.foldParts == 2);
    rows.own.r3 = twist.own.r3;
    rows.parent.r3 = twist.parent.r3;
    rows.grand.r3 = twist.grand.r3;
    rows.value.w = twist.value.w;
    return rows;
}

// Frames parallel transported from the root along the strand as it is (Bishop frames, no twist): where a guide starts.
inline void ResetFrames(Strand& strand)
{
    const int n = static_cast<int>(strand.x.size());
    strand.frames[0] = HairRodRootFrame(strand.root, RestDirection(strand, 0), HairSfNormalize(strand.x[1] - strand.x[0], strand.normal));
    for (int k = 1; k + 1 < n; ++k) {
        strand.frames[k] = HairRodNextFrame(strand.frames[k - 1], RestDirection(strand, k - 1), RestDirection(strand, k),
            HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal), 0.0f);
    }
}

// Each frame carried onto its segment as it now is (hairRod.hlsli's HairRodCarryFrames).
inline void CarryFrames(Strand& strand)
{
    const int n = static_cast<int>(strand.x.size());
    for (int k = 0; k + 1 < n; ++k) {
        const HairQuat frame = k == 0 ? strand.root : strand.frames[k];
        const Float3 direction = HairSfNormalize(strand.x[k + 1] - strand.x[k], HairQuatRotate(frame, RestDirection(strand, k)));
        strand.frames[k] = HairRodTransportFrame(frame, RestDirection(strand, k), direction);
    }
}

// Joint k's twist stiffness in the frames' solve: 1 / alpha_t, with the fold-aware rows times the fold weight w of the joint as
// the points now are (HairRodFoldWeight; the twist row is sqrt(w) times the unguarded one).
inline float Coupling(const Strand& strand, int k, const RodSettings& s)
{
    const float w = s.foldBend && (s.foldParts & 2) ? HairRodFoldWeight(strand.x[k] - strand.x[k - 1], strand.x[k + 1] - strand.x[k], HAIR_ROD_FOLD_GUARD_SMALL) : 1.0f;
    return w / TwistCompliance(strand, k, s);
}

// The frames after the substep's moves (hairRod.hlsli's HairRodUpdateFrames): each is carried to its segment's new
// direction (time-parallel transport, which is what the rows assumed), then the frames' turns about their segments are
// solved for with the points held: one Newton step of the energy over the turns (each joint's twist, and the bend of the
// point whose goal each frame carries), a tridiagonal system eliminated from the tip and solved from the root.
// `s.tipTorque` is added to the last frame's row (a test load; the shader has none). Returns the largest turn.
inline float UpdateFrames(Strand& strand, const RodSettings& s, bool exact = false)
{
    const int n = static_cast<int>(strand.x.size());
    const int last = n - 2;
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
            load = s.foldBend && (s.foldParts & 1) ? HairRodBendTwistLoadFold(direction[k], goal, strand.x[i] - strand.x[i - 1], SegmentLength(strand, i - 1), compliance, exact)
                              : HairRodBendTwistLoad(direction[k], goal, strand.x[i] - strand.x[i - 1], compliance, exact);
        }
        if (k == last) load.force += s.tipTorque;
        const float coupling = s.foldBend ? Coupling(strand, k, s) : 1.0f / TwistCompliance(strand, k, s);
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
    float turn = 0.0f, largest = 0.0f;
    for (int k = 1; k <= last; ++k) {
        // (Divided, not multiplied, without the fold-aware rows: the drape checks are sensitive to the rounding.)
        turn = (reduced[k] + (s.foldBend ? turn * Coupling(strand, k, s) : turn / TwistCompliance(strand, k, s))) / pivot[k];
        if (!std::isfinite(turn)) turn = 0.0f;
        largest = std::max(largest, std::abs(turn));
        strand.frames[k] = HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction[k], turn), carried[k]));
    }
    return largest;
}

// What the combined solve did, for tests that look inside it: each point's multipliers, the move before the contact
// filter took its normal part out, and its contact span.
struct SolveTrace {
    std::vector<Float4> lambda;
    std::vector<Float3> wanted;
    std::vector<HairRodContact> contacts;
};

// One solve (hairRod.hlsli's HairRodSolve): the banded system of four rows a point with the contact filter. Unless
// `lastSolve` (or the contact is bilateral), a contact normal the solve would pull on is let go of (`releasedA`/`B`); the
// count of those is returned, and the caller takes the moves back and solves again.
// Contact admission (RodSettings::admitContacts, step S4c): the colliders each point was taken in for this substep, by
// their place in Colliders(s) (-1: none), after the ones it lies on.
using AdmittedContacts = std::vector<std::array<int, 2>>;

// A point's contact normals for the solve: those of the colliders it lies on (within kContactBand, gap 0), then those of
// the colliders admitted for it (at the point as it is, with their gaps), the first two; and the move the admitted ones
// prescribe (HairRodAdmittedMove).
inline void SolveContactNormals(const Strand& strand, int j, const RodSettings& s, const AdmittedContacts* admitted, const std::vector<char>& releasedA,
    const std::vector<char>& releasedB, Float3& a, Float3& b, Float3& prescribed)
{
    ContactNormals(strand, j, s, a, b);
    prescribed = Float3{};
    if (!admitted || ((*admitted)[j][0] < 0 && (*admitted)[j][1] < 0)) return;
    const std::vector<Capsule> colliders = Colliders(s);
    float gapA = 0.0f, gapB = 0.0f;
    for (const int c : (*admitted)[j]) {
        if (c < 0) continue;
        Float3 nearest;
        const float gap = CapsuleGap(strand, colliders[c], strand.x[j], s.margin, nearest);
        const Float3 normal = HairSfNormalize(strand.x[j] - nearest, Float3{ 0.0f, 1.0f, 0.0f });
        if (Dot(a, a) < 0.5f) {
            a = normal;
            gapA = gap;
        } else if (Dot(b, b) < 0.5f) {
            b = normal;
            gapB = gap;
        }
    }
    prescribed = HairRodAdmittedMove(a, gapA, b, gapB, !releasedA[j], !releasedB[j]);
}

inline int BandedSolve(Strand& strand, const RodSettings& s, std::vector<char>& releasedA, std::vector<char>& releasedB, bool lastSolve,
    SolveTrace* trace = nullptr, std::vector<char>* stuck = nullptr, const std::vector<Float3>* held = nullptr,
    const std::vector<float>* reactionBefore = nullptr, AdmittedContacts* admitted = nullptr, int* admissions = nullptr)
{
    const int n = static_cast<int>(strand.x.size());
    const float h2 = s.substepSeconds * s.substepSeconds;
    std::vector<HairBlock4> lowerNear(static_cast<std::size_t>(n)), lowerDiag(static_cast<std::size_t>(n));
    std::vector<Float4> y(static_cast<std::size_t>(n));
    std::vector<HairRodContact> contacts(static_cast<std::size_t>(n), HairRodNoContact());
    std::vector<Float3> normalA(static_cast<std::size_t>(n)), normalB(static_cast<std::size_t>(n)), prescribed(static_cast<std::size_t>(n));
    for (int j = 2; j < n; ++j) {
        SolveContactNormals(strand, j, s, admitted, releasedA, releasedB, normalA[j], normalB[j], prescribed[j]);
        contacts[j] = HairRodContactSpan(normalA[j], normalB[j], !releasedA[j], !releasedB[j]);
        if (stuck && (*stuck)[j] && Dot(contacts[j].e0, contacts[j].e0) > 0.5f) contacts[j].keep = 0.0f;
    }
    HairRodRows previous{}, previous2{};
    HairBlock4 lDiag1 = HairBlock4Diagonal({ 1, 1, 1, 1 }), lDiag2 = lDiag1, lBefore1 = HairBlock4Zero();
    Float4 y1{}, y2{};
    for (int i = 2; i < n; ++i) {
        const HairRodRows rows = Rows(strand, i, s);
        const float bend = BendCompliance(strand, i, s);
        const HairBlock4 compliance = HairBlock4Diagonal(Float4{ bend, bend, HAIR_ROD_STRETCH_COMPLIANCE, bend / (s.twistRatio * std::max(s.solveTwistScale, 1.0e-12f)) } * (1.0f / h2));
        HairBlock4 diagonal = HairBlock4Add(HairGrad4Outer(rows.own, rows.own, contacts[i]), compliance);
        HairBlock4 nearBlock = HairBlock4Zero(), farBlock = HairBlock4Zero();
        if (i - 1 >= 2) {
            diagonal = HairBlock4Add(diagonal, HairGrad4Outer(rows.parent, rows.parent, contacts[i - 1]));
            nearBlock = HairGrad4Outer(rows.parent, previous.own, contacts[i - 1]);
        }
        if (i - 2 >= 2) {
            diagonal = HairBlock4Add(diagonal, HairGrad4Outer(rows.grand, rows.grand, contacts[i - 2]));
            nearBlock = HairBlock4Add(nearBlock, HairGrad4Outer(rows.grand, previous.parent, contacts[i - 2]));
            farBlock = HairGrad4Outer(rows.grand, previous2.own, contacts[i - 2]);
        }
        HairBlock4 lNear, lDiag;
        Float4 yi;
        // The admitted contacts' prescribed moves (zero without): -J p on the right side.
        Float4 rhs = Float4{} - rows.value - HairGrad4Normal(rows.own, prescribed[i]);
        if (i - 1 >= 2) rhs = rhs - HairGrad4Normal(rows.parent, prescribed[i - 1]);
        if (i - 2 >= 2) rhs = rhs - HairGrad4Normal(rows.grand, prescribed[i - 2]);
        HairFactorRow4(diagonal, nearBlock, farBlock, rhs, lDiag1, lBefore1, y1, lDiag2, y2, lNear, lDiag, yi);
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
    if (trace) {
        trace->lambda.assign(static_cast<std::size_t>(n), Float4{});
        trace->wanted.assign(static_cast<std::size_t>(n), Float3{});
        trace->contacts = contacts;
    }
    std::vector<Float3> moved(static_cast<std::size_t>(n));
    Float4 lambda1{}, lambda2{};
    HairRodRows next{}, next2{};
    int releases = 0;
    for (int i = n - 1; i >= 2; --i) {
        const HairRodRows rows = Rows(strand, i, s);
        const HairBlock4 nearAfter = i + 1 < n ? lowerNear[i + 1] : HairBlock4Zero();
        const HairBlock4 farAfterT = i + 2 < n ? HairBlock4Transpose(HairGrad4Outer(next2.grand, rows.own, contacts[i])) : HairBlock4Zero();
        const Float4 lambda = HairBackRow4(lowerDiag[i], y[i], nearAfter, lambda1, farAfterT, lambda2);
        moved[i] = moved[i] + HairGrad4Apply(rows.own, lambda);
        if (i - 1 >= 2) moved[i - 1] = moved[i - 1] + HairGrad4Apply(rows.parent, lambda);
        if (i - 2 >= 2) moved[i - 2] = moved[i - 2] + HairGrad4Apply(rows.grand, lambda);
        // A point is written when the loop reaches it: the rows of i+1 and i+2 that also move it came first. `wanted`: the
        // move the rows give it against what its admitted contacts prescribe (moved itself without them).
        const Float3 wanted = moved[i] - prescribed[i];
        if (!lastSolve && s.admitContacts && admitted && !releasedA[i] && !releasedB[i] && !(stuck && (*stuck)[i])) {
            // Contact admission (step S4c): a collider the point was not on that this solve takes it into is taken in.
            const Float3 end = strand.x[i] + HairContactFilter(moved[i], contacts[i]) + prescribed[i];
            const std::vector<Capsule> colliders = Colliders(s);
            std::array<int, 2>& slots = (*admitted)[i];
            const int had = (Dot(contacts[i].e0, contacts[i].e0) > 0.5f ? 1 : 0) + (Dot(contacts[i].e1, contacts[i].e1) > 0.5f ? 1 : 0);
            int count = had;
            for (int c = 0; c < static_cast<int>(colliders.size()) && count < 2; ++c) {
                if (c == slots[0] || c == slots[1]) continue;
                Float3 nearest;
                if (CapsuleGap(strand, colliders[c], strand.x[i], s.margin, nearest) <= kContactBand) continue; // lies on it already
                if (CapsuleGap(strand, colliders[c], end, s.margin, nearest) >= -kContactBand) continue;
                (slots[0] < 0 ? slots[0] : slots[1]) = c;
                ++count;
            }
            if (count > had) {
                releases += count - had;
                if (admissions) *admissions += count - had;
            }
        }
        if (!lastSolve && s.unilateral) {
            bool releaseA = false, releaseB = false;
            HairRodContactRelease(wanted, normalA[i], normalB[i], !releasedA[i], !releasedB[i], releaseA, releaseB);
            // A held point the solve would pull off is first let slide (its normal kept): holding it in all directions makes
            // the solve's reaction on it no guide to whether it leaves the surface (step S3).
            if (stuck && (*stuck)[i] == 1 && contacts[i].keep == 0.0f && (releaseA || releaseB)) {
                (*stuck)[i] = 2;
                ++releases;
                releaseA = releaseB = false;
            }
            releasedA[i] = releasedA[i] || releaseA;
            releasedB[i] = releasedB[i] || releaseB;
            releases += (releaseA ? 1 : 0) + (releaseB ? 1 : 0);
            // A held point slides when holding it takes more than static friction can: its integration's slide against the
            // surface (`held`, which holding took back) and the solve's move along the surface, against mu_s times its
            // normal reaction (the projection's and the solve's).
            if (stuck && (*stuck)[i] == 1 && contacts[i].keep == 0.0f) {
                const Float3 along = moved[i] - contacts[i].e0 * Dot(moved[i], contacts[i].e0) - contacts[i].e1 * Dot(moved[i], contacts[i].e1);
                const float normal = (*reactionBefore)[i] + HairContactReaction(wanted, contacts[i]);
                if (Length(along - (*held)[i]) > s.staticFriction * normal) {
                    (*stuck)[i] = 2; // slides from the next solve
                    ++releases;
                }
            }
        }
        strand.x[i] = strand.x[i] + HairContactFilter(moved[i], contacts[i]) + prescribed[i];
        if (!s.frictionProjectionOnly) strand.reaction[i] += HairContactReaction(wanted, contacts[i]);
        if (trace) {
            trace->lambda[i] = lambda;
            trace->wanted[i] = moved[i];
        }
        next2 = next;
        next = rows;
        lambda2 = lambda1;
        lambda1 = lambda;
    }
    return releases;
}

// The solves of a substep: taken again without the contacts each would pull on, at most kContactSolves times.
inline void ContactSolve(Strand& strand, const RodSettings& s, SubstepStats& stats, SolveTrace* trace = nullptr)
{
    const std::size_t n = strand.x.size();
    std::vector<char> releasedA(n, 0), releasedB(n, 0);
    std::vector<char>& stuck = strand.stuck;
    std::vector<Float3>& held = strand.held;
    if (stuck.size() != n) {
        stuck.assign(n, 0);
        held.assign(n, Float3{});
    }
    std::vector<Float3> before = strand.x;
    const std::vector<float> reactionBefore = strand.reaction;
    AdmittedContacts admitted(n, { -1, -1 });
    for (int solve = 0; solve < s.contactSolves; ++solve) {
        const int releases = BandedSolve(strand, s, releasedA, releasedB, solve + 1 == s.contactSolves, trace, s.stickInSolve ? &stuck : nullptr, &held,
            &reactionBefore, s.admitContacts ? &admitted : nullptr, &stats.admissions);
        if (releases == 0) break;
        stats.releases += releases;
        ++stats.resolves;
        // A point that slides, or whose contact was let go of, is no longer held: its slide is given back.
        for (std::size_t j = 0; j < n; ++j) {
            stats.slips += stuck[j] == 2 ? 1 : 0;
            if (stuck[j] && (stuck[j] == 2 || releasedA[j])) {
                before[j] = before[j] - held[j];
                held[j] = Float3{};
                stuck[j] = 0;
            }
        }
        strand.x = before;
        strand.reaction = reactionBefore;
    }
    // How deep the last solve left any point inside a collider (what the projections after it then take out).
    for (std::size_t j = 2; j < n; ++j) stats.solvePenetration = std::max(stats.solvePenetration, -NearestGap(strand, strand.x[j], s));
}

// The closest the segment p0 p1 comes to the segment a b (hairSimulate.hlsl's HairSegmentDistance).
inline float SegmentDistance(Float3 p0, Float3 p1, Float3 a, Float3 b)
{
    const Float3 d1 = p1 - p0, d2 = b - a, r = p0 - a;
    const float aa = Dot(d1, d1), ee = Dot(d2, d2), ff = Dot(d2, r);
    float s = 0.0f, t = 0.0f;
    if (aa > 1.0e-12f && ee > 1.0e-12f) {
        const float bb = Dot(d1, d2), cc = Dot(d1, r);
        const float denominator = aa * ee - bb * bb;
        s = denominator > 1.0e-12f ? std::clamp((bb * ff - cc * ee) / denominator, 0.0f, 1.0f) : 0.0f;
        t = (bb * s + ff) / ee;
        if (t < 0.0f || t > 1.0f) {
            t = std::clamp(t, 0.0f, 1.0f);
            s = std::clamp((t * bb - cc) / aa, 0.0f, 1.0f);
        }
    } else if (aa > 1.0e-12f) {
        s = std::clamp(-Dot(d1, r) / aa, 0.0f, 1.0f);
    } else if (ee > 1.0e-12f) {
        t = std::clamp(ff / ee, 0.0f, 1.0f);
    }
    return Length((p0 + d1 * s) - (a + d2 * t));
}

// hairSimulate.hlsl's HairTunnelled: whether the capsule, going from (a0, b0) to (a1, b1), passes through the point that
// went from `start` to `end` (a substep's integration).
inline bool Tunnelled(Float3 start, Float3 end, Float3 a0, Float3 b0, Float3 a1, Float3 b1, float radius)
{
    const Float3 axis0 = b0 - a0, axis = b1 - a1;
    if (Dot(axis0, axis0) > 1.0e-12f && Dot(axis, axis) > 1.0e-12f) {
        const Float3 from = Normalize(axis0), to = Normalize(axis);
        // The smallest rotation from `from` to `to` (hairCommon.hlsli's HairRotateBetween).
        Float3 v = start - a0;
        const float w = 1.0f + Dot(from, to);
        if (w < 1.0e-4f) {
            const Float3 across = Normalize(std::abs(from.x) < 0.9f ? Cross(from, Float3{ 1.0f, 0.0f, 0.0f }) : Cross(from, Float3{ 0.0f, 1.0f, 0.0f }));
            v = across * (2.0f * Dot(across, v)) - v;
        } else {
            Float3 c = Cross(from, to);
            const float scale = 1.0f / std::sqrt(Dot(c, c) + w * w);
            c = c * scale;
            const float ws = w * scale;
            v = v + Cross(c, Cross(c, v) + v * ws) * 2.0f;
        }
        start = a1 + v;
    } else {
        start = start - a0 + a1;
    }
    const float axisSquared = Dot(axis, axis);
    const float t = axisSquared > 1.0e-12f ? std::clamp(Dot(start - a1, axis) / axisSquared, 0.0f, 1.0f) : 0.0f;
    const Float3 outward = start - (a1 + axis * t);
    if (Dot(outward, outward) < radius * radius * 0.81f) return false;
    return Dot(end - (a1 + axis * t), outward) < 0.0f && SegmentDistance(start, end, a1, b1) < 0.5f * radius;
}

// Static friction in the solve (step S3; hairSimulate.hlsl's step 4r): every point on a collider's surface after the
// projection starts the solve held where the collider's material point under it has taken it: its slide over the
// substep against the surface is taken back (Strand::held) and the solve does not move it (W = 0) unless it slides.
inline void HoldOnSurfaces(Strand& strand, const RodSettings& s)
{
    const std::size_t n = strand.x.size();
    strand.stuck.assign(n, 0);
    strand.held.assign(n, Float3{});
    if (!s.stickInSolve) return;
    const std::vector<Capsule> colliders = Colliders(s);
    for (std::size_t j = 2; j < n; ++j) {
        for (const Capsule& c : colliders) {
            Float3 nearest;
            if (CapsuleGap(strand, c, strand.x[j], s.margin, nearest) > kContactBand) continue;
            const Float3 normal = HairSfNormalize(strand.x[j] - nearest, Float3{ 0.0f, 1.0f, 0.0f });
            const Float3 relative = strand.x[j] - strand.previous[j] - SurfaceStep(strand, strand.x[j], &c);
            Float3 moved = strand.x[j] - (relative - normal * Dot(relative, normal));
            // Back onto the surface it lay on (the slide was along its tangent plane).
            CapsuleGap(strand, c, moved, s.margin, nearest);
            moved = nearest + HairSfNormalize(moved - nearest, normal) * (c.radius + s.margin);
            strand.held[j] = moved - strand.x[j];
            strand.x[j] = moved;
            strand.stuck[j] = 1;
            break;
        }
    }
}

// Projection out of the colliders. `friction` 1: Coulomb friction against the collider's material point, bounded by the
// normal reaction the substep's contacts gave the point so far (the first collision after the solve); 2: no velocity
// into the surface kept (the last).
inline void Collide(Strand& strand, const RodSettings& s, int friction, int* tunnels = nullptr)
{
    const std::vector<Capsule> colliders = Colliders(s);
    for (std::size_t j = 2; j < strand.x.size(); ++j) {
        // The substep's first projection takes the colliders from their last substep's pose to this one's: a point it
        // would put out on the far side of one is a pass through (hairSimulate.hlsl's count).
        if (tunnels) {
            for (const Capsule& c : colliders) {
                *tunnels += Tunnelled(strand.previous[j], strand.x[j], CapsulePoint(strand, c, c.a, true), CapsulePoint(strand, c, c.b, true),
                    CapsulePoint(strand, c, c.a), CapsulePoint(strand, c, c.b), c.radius) ? 1 : 0;
            }
        }
        Float3 contactNormal{};
        const Capsule* contact = nullptr; // the collider the contact normal is of
        for (const Capsule& c : colliders) {
            Float3 nearest;
            const float gap = CapsuleGap(strand, c, strand.x[j], s.margin, nearest);
            const Float3 normal = HairSfNormalize(strand.x[j] - nearest, Float3{ 0.0f, 1.0f, 0.0f });
            if (gap <= kContactBand && Dot(contactNormal, contactNormal) == 0.0f) {
                contactNormal = normal;
                contact = &c;
            }
            if (gap >= 0.0f) continue;
            strand.x[j] = strand.x[j] - normal * gap;
            strand.reaction[j] -= gap;
        }
        if (friction == 2 && s.legacyFriction > 0.0f) {
            // Stage 2's friction (diagnostic): within 0.5 mm of a surface, the share legacyFriction of the sliding
            // velocity taken off, the inward velocity too; no positions moved.
            Float3 normal{};
            if (NearestGap(strand, strand.x[j], s, &normal) < s.legacyBand) {
                const Float3 step = SurfaceStep(strand, strand.x[j]);
                const Float3 rel = strand.x[j] - strand.previous[j] - step;
                const float outward = Dot(rel, normal);
                const Float3 kept = (rel - normal * outward) * (1.0f - s.legacyFriction) + normal * (s.legacyInward ? std::max(outward, 0.0f) : outward);
                strand.previous[j] = strand.x[j] - kept - step;
            }
            continue;
        }
        if (friction == 0 || Dot(contactNormal, contactNormal) == 0.0f) continue;
        const Float3 relative = strand.x[j] - strand.previous[j] - SurfaceStep(strand, strand.x[j], contact);
        if (friction == 1 && strand.reaction[j] > 0.0f && s.legacyFriction == 0.0f) {
            const Float3 move = HairRodFrictionMove(relative, contactNormal, strand.reaction[j], s.staticFriction, s.kineticFriction);
            // Friction may only shorten the slide against the surface (FrictionAudit).
            const Float3 slide = relative - contactNormal * Dot(relative, contactNormal);
            g_frictionAudit.applications += 1;
            g_frictionAudit.worstGrowth = std::max(g_frictionAudit.worstGrowth, Length(slide + move) - Length(slide));
            g_frictionAudit.worstAlong = std::max(g_frictionAudit.worstAlong, Dot(move, slide));
            strand.x[j] = strand.x[j] + move;
        }
        if (friction == 2) {
            const float inward = Dot(relative, contactNormal);
            strand.previous[j] = strand.previous[j] + contactNormal * std::min(inward, 0.0f);
            if (!s.keepOutward) strand.previous[j] = strand.previous[j] + contactNormal * std::max(inward, 0.0f);
        }
    }
}

// `holdFixed` (a test variant from step S4a, HAIR_ROD_REPLAY_HOLD=1): a point static friction holds (Strand::stuck 1) has
// no inverse mass in it, as the kinematic point 1 has none. It removed the 40 mm/s hops of points held in the replays but
// made drapes and the GPU's shoulder groom worse (docs/hair.md, "Pull-off dynamics and support options (S4a)").
inline void StretchSolve(Strand& strand, bool holdFixed = false)
{
    const int n = static_cast<int>(strand.x.size());
    std::vector<float> pivot(static_cast<std::size_t>(n)), solved(static_cast<std::size_t>(n));
    const auto weight = [&](int j) { return j <= 1 || (holdFixed && static_cast<std::size_t>(j) < strand.stuck.size() && strand.stuck[j] == 1) ? 0.0f : 1.0f; };
    Float3 normalBefore{};
    float pivotBefore = 1.0f, solvedBefore = 0.0f;
    for (int c = 1; c + 1 < n; ++c) {
        const Float3 delta = strand.x[c + 1] - strand.x[c];
        const Float3 normal = Normalize(delta);
        const float lowerWeight = weight(c);
        const float offDiagonal = -lowerWeight * Dot(normalBefore, normal);
        const float pv = std::max(lowerWeight + weight(c + 1) - offDiagonal * offDiagonal / pivotBefore, 1.0e-6f); // 1e-6: both ends held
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
        if (weight(c + 1) > 0.0f) strand.x[c + 1] = strand.x[c + 1] + normal * multiplier - normalAfter * multiplierAfter;
        normalAfter = normal;
        multiplierAfter = multiplier;
    }
}

// The body's new pose (Strand::hasBody): rotation `body` about the origin of the body space, then `offset`.
inline void MoveBody(Strand& strand, HairQuat body, Float3 offset = Float3{})
{
    strand.hasBody = true;
    strand.previousBody = strand.body;
    strand.previousBodyOffset = strand.bodyOffset;
    strand.body = body;
    strand.bodyOffset = offset;
}

// The root's new pose: rotation `root`, then `offset`.
inline void Turn(Strand& strand, HairQuat root, Float3 offset = Float3{})
{
    strand.previousRoot = strand.root;
    strand.previousOffset = strand.offset;
    strand.root = root;
    strand.offset = offset;
    for (std::size_t j = 0; j < strand.rest.size(); ++j) strand.rigid[j] = HairQuatRotate(root, strand.rest[j]) + offset;
}

// One substep: kinematic root, integrate (drag across the strand at `damping` and along it at half that, toward the
// air; gravity), the optional shape pull, colliders projected (points on a surface are then in contact in the solve),
// the frames carried onto their segments, the solves, collide (the first time with friction) and the exact stretch solve
// three times, collide, the frames' update to torque equilibrium.
inline SubstepStats Substep(Strand& strand, const RodSettings& s, Float3 air, SolveTrace* trace = nullptr)
{
    SubstepStats stats;
    const int n = static_cast<int>(strand.x.size());
    const float h = s.substepSeconds;
    strand.reaction.assign(static_cast<std::size_t>(n), 0.0f);
    for (int j = 0; j < 2; ++j) {
        strand.previous[j] = strand.x[j];
        strand.x[j] = strand.rigid[j];
    }
    const float across = 1.0f - std::exp(-s.damping * h), along = 1.0f - std::exp(-0.5f * s.damping * h);
    if (g_substepHook) g_substepHook(0, strand, h);
    const float stepScale = strand.lastSubstepSeconds > 0.0f ? h / strand.lastSubstepSeconds : 1.0f;
    if (strand.lastSubstepSeconds > 0.0f) strand.lastSubstepSeconds = h;
    for (int j = 2; j < n; ++j) {
        Float3 step = (strand.x[j] - strand.previous[j]) * stepScale;
        const Float3 tangent = HairSfNormalize(strand.x[j] - strand.x[j - 1], strand.normal);
        const Float3 relative = air * h - step;
        const Float3 relativeAlong = tangent * Dot(relative, tangent);
        step = step + (relative - relativeAlong) * across + relativeAlong * along;
        strand.previous[j] = strand.x[j];
        strand.x[j] = strand.x[j] + step + (s.gravity + (j == n - 1 ? s.tipLoad : Float3{})) * (h * h);
    }
    if (g_substepHook) g_substepHook(1, strand, h);
    for (int j = 2; j < n && s.shapeCompliance > 0.0f; ++j) {
        const float u = static_cast<float>(j) / static_cast<float>(n - 1);
        const float c = s.shapeCompliance * u * u / (h * h);
        strand.x[j] = strand.x[j] + (strand.rigid[j] - strand.x[j]) * (1.0f / (1.0f + c));
    }
    if (g_substepHook) g_substepHook(2, strand, h);
    if (s.contactSolve) Collide(strand, s, 0, &stats.tunnels);
    if (s.contactSolve) HoldOnSurfaces(strand, s);
    if (g_substepHook) g_substepHook(3, strand, h);
    if (s.carryFrames) CarryFrames(strand);
    ContactSolve(strand, s, stats, trace);
    if (g_substepHook) g_substepHook(4, strand, h);
    for (int pass = 0; pass < 3; ++pass) { // HAIR_STRETCH_PASSES
        Collide(strand, s, pass == 0 && !s.frictionLast ? 1 : 0);
        if (g_substepHook) g_substepHook(5 + 2 * pass, strand, h);
        StretchSolve(strand, s.stickInSolve && g_holdInStretch);
        if (g_substepHook) g_substepHook(6 + 2 * pass, strand, h);
    }
    if (s.frictionLast) Collide(strand, s, 1);
    Collide(strand, s, 2);

    if (g_substepHook) g_substepHook(11, strand, h);
    // Gauss-Newton steps while the turns are large, exact ones once they are small (HairRodBendTwistLoad).
    stats.residual = 1.0f;
    for (int iteration = 0; iteration < s.twistIterations; ++iteration) {
        stats.residual = UpdateFrames(strand, s, stats.residual < HAIR_ROD_TWIST_EXACT_BELOW);
        ++stats.iterations;
        if (stats.residual <= s.twistTolerance) break;
    }
    return stats;
}

// --------------------------------------------------------------------------------------------------------------------
// Frames of the shader's kind (step S3): the substeps a frame takes, and the count of points a collider passed through.

// The shader's substeps for a frame: enough that the root, the fastest point at its speed and every collider each move at
// most HAIR_SIM_SUBSTEP_TRAVEL in one, at least `asked`, at most HAIR_SIM_MAX_SUBSTEPS.
inline int FrameSubsteps(float travel, int asked)
{
    return std::clamp(static_cast<int>(std::ceil(travel / 0.008f)), asked, std::max(asked, 64));
}

struct FrameResult {
    int substeps = 0;
    int tunnels = 0; // point substeps in which a collider passed through the point (Collide's count), over every collider
};

// One frame of `seconds`, as the shader takes it: the root goes from its pose now to (root, offset) and the body (with
// Strand::hasBody) to (body, bodyOffset), each interpolated over the substeps; `substeps` 0 takes the shader's count
// (FrameSubsteps, at least `asked`; `colliderTravel` false leaves the colliders' travel out of it, as before step S3).
inline FrameResult Frame(Strand& strand, RodSettings s, float seconds, HairQuat root, Float3 offset, HairQuat body, Float3 bodyOffset,
    int substeps = 0, int asked = 4, bool colliderTravel = true, Float3 air = Float3{})
{
    const std::vector<Capsule> colliders = Colliders(s);
    const HairQuat root0 = strand.root, body0 = strand.body;
    const Float3 offset0 = strand.offset, bodyOffset0 = strand.bodyOffset;
    std::vector<Float3> a0, b0;
    for (const Capsule& c : colliders) {
        a0.push_back(CapsulePoint(strand, c, c.a));
        b0.push_back(CapsulePoint(strand, c, c.b));
    }
    // The poses at the end, for the travel.
    Strand end = strand;
    end.root = root;
    end.offset = offset;
    end.body = body;
    end.bodyOffset = bodyOffset;
    float travel = Length((HairQuatRotate(root, strand.rest[0]) + offset) - strand.x[0]);
    const float last = strand.lastSubstepSeconds > 0.0f ? strand.lastSubstepSeconds : s.substepSeconds;
    for (std::size_t j = 2; j < strand.x.size(); ++j) travel = std::max(travel, Length(strand.x[j] - strand.previous[j]) / last * seconds);
    if (colliderTravel) {
        for (std::size_t c = 0; c < colliders.size(); ++c) {
            travel = std::max(travel, std::max(Length(CapsulePoint(end, colliders[c], colliders[c].a) - a0[c]),
                Length(CapsulePoint(end, colliders[c], colliders[c].b) - b0[c])));
        }
    }
    FrameResult result;
    result.substeps = substeps > 0 ? substeps : FrameSubsteps(travel, asked);
    s.substepSeconds = seconds / static_cast<float>(result.substeps);
    if (strand.lastSubstepSeconds <= 0.0f) strand.lastSubstepSeconds = last;
    for (int k = 1; k <= result.substeps; ++k) {
        const float share = static_cast<float>(k) / static_cast<float>(result.substeps);
        Turn(strand, HairQuatNlerp(root0, root, share), offset0 + (offset - offset0) * share);
        if (strand.hasBody) MoveBody(strand, HairQuatNlerp(body0, body, share), bodyOffset0 + (bodyOffset - bodyOffset0) * share);
        result.tunnels += Substep(strand, s, air).tunnels;
    }
    return result;
}

} // namespace br::hair::rodcpu
