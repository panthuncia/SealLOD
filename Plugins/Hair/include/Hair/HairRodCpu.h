#pragma once

// A CPU version of the rod solver's substep, shared by the rod's tests and, since step S4b, by the rest state's stability
// check at build (RodStabilityCheck in HairRod.h; HairRodStability.cpp): the same steps in the
// same order as hairRod.hlsli and hairSimulate.hlsl, with the rows, frames, contact and block arithmetic of
// HairRodShared.h, the text the shader compiles. The colliders are capsules in the head's space, which turns about the
// origin and moves by the strand's offset: a sphere about the origin (the head), and for the stress grooms
// hair_stress.cs's neck capsule under it and, with `body`, its shoulders and torso. With Strand::hasBody the body
// capsules are in a body space of their own instead (MoveBody), as hair_stress.cs's body entity is since step S3.

#include "Hair/HairDragShared.h"
#include "Hair/HairRod.h"
#include "Hair/HairRodShared.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace br::hair::rodcpu {

// A capsule in the head's space (a sphere when a == b), or with `body` in the body's (Strand::hasBody).
struct Capsule {
    Float3 a{};
    Float3 b{};
    float radius = 0.0f;
    bool body = false;
};

// Step S4e's options as every RodSettings starts (false, as the runtime's): HairCoreTests sets them from
// HAIR_ROD_TEST_FRICTION and HAIR_ROD_TEST_PULL_SOLVE, so that every CPU test can be run with them on.
inline bool g_defaultFriction = false;
inline bool g_defaultPullSolve = false;
// Step S10c: HairCoreTests sets this from HAIR_ROD_TEST_TWIST_RATIO (GJ / EI; 0: the material's), so every CPU test can be
// run with the twist bonding exponent's GJ / EI (b_t = 1 at the default material: 0.0754).
inline float g_defaultTwistRatio = 0.0f;
// The frames' line search (UpdateFrames): steps searched, halvings taken, searches that ran out of halvings.
inline long long g_framesSearchCount[3] = { 0, 0, 0 };

// The solver's defaults (HairSimSettings' rod fields and GroomPhysicalMaterial's).
struct RodSettings {
    float substepSeconds = 1.0f / 240.0f;
    float bendCompliance = RodCompliancesOf(GroomPhysicalMaterial{}).bendCompliance; // s^2, a bend row's at 1 cm segments
    float twistRatio = g_defaultTwistRatio > 0.0f ? g_defaultTwistRatio : RodCompliancesOf(GroomPhysicalMaterial{}).twistRatio; // GJ / EI
    float shapeCompliance = 0.005f; // s^2 at the tip; 0: no pull
    Float3 gravity{ 0.0f, -9.81f, 0.0f };
    float damping = GroomPhysicalMaterial{}.drag; // 1/s: the groom's drag
    // Stage 4 M0: physical drag (HairDragShared.h) from `drag` in place of the rate `damping`, with buoyancy and the option
    // of added mass. Off here by default so that the earlier steps' tests keep their exponential rate.
    bool physicalDrag = false;
    // Stage 4 M1 (hair.medium drag_in_solve, with the physical drag; on by default there): the drag in the solve's mass. Each free
    // point's inverse mass in the solve, the stretch passes and the shape pull is HairDragSolveWeight of its drag rate across at
    // the substep's start (Strand::weight; times the pull's when pullInSolve).
    bool dragInSolve = false;
    HairDragCoefficients drag = DragCoefficientsOf(GroomPhysicalMaterial{}, kHairMediumAir);
    float staticFriction = GroomPhysicalMaterial{}.staticFriction;
    float kineticFriction = GroomPhysicalMaterial{}.kineticFriction;
    bool restForces = true;   // false: the plain rest state (no sag-free shift)
    // Step S12a (hair.sim rod_goal_outside, off by default as there): the shape pull's goal is taken out of the colliders it lies in
    // (GoalOutside, as the shader's HairRodGoalOutside). HAIR_ROD_REPLAY_GOAL_OUTSIDE=1 in a replay.
    bool pullGoalOutside = false;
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
    // Step S10c (diagnostic): false leaves out the frames' line search (HAIR_ROD_FRAMES_SEARCH_*).
    bool framesSearch = true;
    // Diagnostics (step S3): Coulomb friction in the last collision of the substep (after the stretch solves) and not the
    // first; and its bound from the projections' normal reaction only, without what the solve's contact filter took out.
    bool frictionLast = false;
    bool frictionProjectionOnly = false;
    int contactSolves = 3; // kContactSolves: the most solves a substep takes (the last keeps the contacts it has)
    // Static friction inside the solve (step S3; hair.sim rod_stick, off by default as there): a point in contact starts
    // the solve held on the collider's material point it lay on (W = 0), and slides (W = I - n n^T, kinetic friction
    // after) only when holding it would take more than mu_s times its normal reaction.
    bool stickInSolve = false;
    // Diagnostic (step S4b): a factor on the twist rows' stiffness in the position solve only (the frames' update keeps
    // the material's): 0 leaves the twist's push on the points out of the solve.
    float solveTwistScale = 1.0f;
    // Since step S4e contact admission (step S4c: a free point a solve takes into a collider is a contact row of the next
    // solve, with its gap: HairRodAdmittedMove) and the arc bend energy (HairMakeBendRowFold, HairRodBendTwistLoad, the
    // twist's guard HAIR_ROD_FOLD_GUARD_SMALL in rows and frames alike) are the only paths.
    // Step S4d's bounded stretch correction (StretchSolve, HAIR_ROD_STRETCH_BOUND_ABOVE in HairRodShared.h): on, as the
    // shader always has it since step S4e; false only for comparisons.
    bool stretchBound = true;
    // Step S4e (hair.sim rod_friction_solve, off by default as there; with stickInSolve): friction through the solve and the
    // stretch passes, one decision a contact. A held point's holding impulse (Strand::friction: tangential, impulse per unit
    // mass in metres) and normal impulse (Strand::frictionNormal) are measured in the solve; one outside the cone (more than
    // mu_s times the normal) slides from the next solve with kinetic friction, mu_k times the normal along the holding
    // impulse, as an impulse of that solve (prescribed, like an admitted contact's move: stuck 3), and is not given friction
    // again after the solve. A held point stays anchored in the stretch passes (inverse mass 0); a pass whose length rows
    // take its holding impulse out of the cone lets it slide from the next pass, and a row between two anchors keeps its
    // residual. A point whose slide over the substep is already outside the cone of the projection's normal impulse is not
    // held at all: it slides from the first solve (kinetic friction against its slide). frictionParts (diagnostic): 1 the
    // solve's part, 2 the stretch passes' part, 4 that kinematic part; 7 all (the option).
    bool frictionSolve = g_defaultFriction;
    int frictionParts = 7;
    // Step S4e (hair.sim rod_pull_in_solve, off by default as there): the shape pull inside the solve. Its predictor move is
    // as before (toward the rigid pose, 1 / (1 + c) of the way, c its compliance over h^2 at the point), and the spring's
    // stiffness is a point's mass in the solve and the stretch passes: inverse mass c / (1 + c) (Strand::weight), impulses
    // measured per unit mass.
    bool pullInSolve = g_defaultPullSolve;
    // Step S10a (hair.sim rod_guarded, off by default as there): Frame takes the guarded substep (HAIR_ROD_GUARD_* in
    // HairRodShared.h): a forecast after the integration that halves a part, extra stretch passes while they make progress,
    // and a part taken back whole and halved when it still ends above the tolerance. The shader's arithmetic.
    bool guarded = false;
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
    // Friction through the solve (step S4e): the kinetic friction impulses a solve applied, and the largest work one did on
    // the point's slide from where it was held (impulse . slide, m^2 per unit mass; at most 0: friction never put energy in).
    long long solveApplications = 0;
    float solveWorstAlong = -1.0e30f;
    long long overshoots = 0; // kinetic impulses the solve's move would have taken past the point's hold (stopped there)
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
    std::vector<float> stiffness; // by point: its rows' stiffness factor (local stiffening, step S4a: RodStiffening; step S6's material); empty: 1
    float frictionFactor = 1.0f;  // step S6: the factor on the guide's static and kinetic friction (HairGuideRodRest::friction); Frame applies it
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
    // Friction through the solve (RodSettings::frictionSolve, step S4e): per point this substep, a held point's holding
    // impulse and a sliding one's kinetic friction impulse (stuck 3), and the normal impulse that bounds them.
    std::vector<Float3> friction;
    std::vector<float> frictionNormal;
    std::vector<Float3> frictionAnchor; // where a sliding point was held before it slid
    // Step S7: pinned points (by point, 1; empty: none), held on their rigid pose as the kinematic points are: not
    // integrated, not collided, W = 0 in the solve, anchors of the stretch passes. `pinReaction`: each pinned point's
    // reaction over the substep, the move the solve's rows and the stretch passes would have given it (per unit mass,
    // metres): what holds it.
    std::vector<char> pinned;
    std::vector<Float3> pinReaction;
    std::vector<char> stretchAnchors; // step S7: points the stretch passes do not move (a free tie's members' tie points)
    // Step S10b: an acceleration by point (m/s^2), constant over the frame, that the integration adds to gravity: the guide
    // contacts' forces (HairContactCpu.h) and test loads. Empty: none.
    std::vector<Float3> load;
    // Step S10b: a move by point that Frame makes before its first substep, with the point's velocity kept (its previous
    // position moved too): the guide contacts' push out of a penetration (HairContactCpu.h), which adds no velocity.
    std::vector<Float3> shift;
    // Step S17e: the fast solver's rest multipliers by point (SolveFastRest, groom space, per unit build gravity; HairFastCpu.h). Empty: none.
    std::vector<Float3> fastRest;
    // Step S17g: a move added to a pinned point's rigid pose (a sliding tie's slide along its axis; HairFastCpu.h only). Empty: none.
    std::vector<Float3> pinShift;

    // The shape pull in the solve (RodSettings::pullInSolve): each point's inverse mass this substep (empty: 1).
    std::vector<float> weight;
    // Step S4f: the material length each segment stands for (HairRodBendComplianceOf): the mean of the rest chords, set at
    // every substep's start (Substep); 0: worked out where needed.
    float materialLength = 0.0f;
    // The body's pose (MoveBody), which `body` capsules follow when hasBody; without it they follow the root.
    bool hasBody = false;
    HairQuat body = HairQuatIdentity();
    HairQuat previousBody = HairQuatIdentity();
    Float3 bodyOffset{};
    Float3 previousBodyOffset{};
    // Step S10f: the guarded frame before stopped halving because a part started with point 1 inside a collider (the shader's
    // HAIR_GUIDE_STATE_FRUSTRATED): this frame's substep count leaves the fastest point out (Frame).
    bool frustrated = false;
};

// What the last substep did, for tests and the trace replay.
struct SubstepStats {
    int releases = 0;     // contact normals let go of
    int resolves = 0;     // solves taken again
    int iterations = 0;   // the frames' Newton steps
    float residual = 0.0f; // the largest turn the last one made
    int tunnels = 0;       // points a collider passed through (Collide's count)
    int slips = 0;         // held points that slid (stickInSolve)
    int admissions = 0;    // contacts the solves crossed and took in (contact admission)
    float solvePenetration = 0.0f; // the deepest a point ended the last solve inside a collider, before the projections (metres)
    // Step S4d: the largest |strain| at the substep's end (MaxStrain), and the stretch passes whose full correction raised the
    // largest strain (RodSettings::stretchBound only), of them those taken shorter and those left out.
    float peakStrain = 0.0f;
    int raisedPasses = 0;
    int shortenedPasses = 0;
    int discardedPasses = 0;
    // Step S4e: held points that left the friction cone in a solve (and slid with kinetic friction in the next), and in a
    // stretch pass.
    int frictionSlides = 0;
    int stretchReleases = 0;
};

// Step S7: the net reaction of the fixed points holding point t (the run of pinned points through it, and the kinematic
// points when the run reaches them): the force the free hair on either side puts on its clamp, per unit mass over the substep.
inline Float3 ClampReaction(const struct Strand& strand, int at);

// Step S7: whether point j is pinned (Strand::pinned).
inline bool Pinned(const Strand& strand, int j) { return j >= 2 && static_cast<std::size_t>(j) < strand.pinned.size() && strand.pinned[j] != 0; }

inline Float3 ClampReaction(const Strand& strand, int at)
{
    Float3 sum{};
    if (strand.pinReaction.empty()) return sum;
    int p = at;
    for (; p >= 2 && Pinned(strand, p); --p) sum = sum + strand.pinReaction[p];
    if (p < 2) sum = sum + strand.pinReaction[0] + strand.pinReaction[1];
    return sum;
}

// A point's inverse mass in the solve and the stretch passes (RodSettings::pullInSolve; 1 without).
inline float SolveWeight(const Strand& strand, int j) { return strand.weight.empty() ? 1.0f : strand.weight[j]; }

// The part of v along the tangent plane of a contact span.
inline Float3 ContactTangential(Float3 v, const HairRodContact& c) { return v - c.e0 * Dot(v, c.e0) - c.e1 * Dot(v, c.e1); }

inline float ForceScale(const RodSettings& s) { return s.restForces ? Length(s.gravity) / kRodBuildGravity : 0.0f; }

inline Float3 RestDirection(const Strand& strand, int k) { return HairSfNormalize(strand.rest[k + 1] - strand.rest[k], strand.normal); }

inline float SegmentLength(const Strand& strand, int k) { return Length(strand.rest[k + 1] - strand.rest[k]); }

// The mean rest chord of a strand: the material length each of its segments stands for (step S4f; HairRodBendComplianceOf).
inline float MaterialLength(const Strand& strand)
{
    if (strand.materialLength > 0.0f) return strand.materialLength;
    float sum = 0.0f;
    for (std::size_t k = 0; k + 1 < strand.rest.size(); ++k) sum += SegmentLength(strand, static_cast<int>(k));
    return strand.rest.size() > 1 ? sum / static_cast<float>(strand.rest.size() - 1) : 0.0f;
}

// Point i's bend rows' compliance (they measure segment i-1 in its parent's frame).
inline float BendCompliance(const Strand& strand, int i, const RodSettings& s)
{
    const float factor = static_cast<std::size_t>(i) < strand.stiffness.size() && strand.stiffness[i] > 0.0f ? strand.stiffness[i] : 1.0f; // as the shader (step S6: below 1 too)
    return HairRodBendComplianceOf(s.bendCompliance, SegmentLength(strand, i - 1), MaterialLength(strand)) / factor;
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

// Step S12a: the shape pull's goal out of the colliders (RodSettings::pullGoalOutside): put on the surface plus the margin of each
// it lies inside, sweeping over them again while one moved it (at most HAIR_ROD_GOAL_SWEEPS: a goal in the crease of two).
inline Float3 GoalOutside(const Strand& strand, const RodSettings& s, Float3 goal)
{
    const std::vector<Capsule> colliders = Colliders(s);
    for (int sweep = 0; sweep < HAIR_ROD_GOAL_SWEEPS; ++sweep) {
        bool moved = false;
        for (const Capsule& c : colliders) {
            Float3 nearest;
            const float gap = CapsuleGap(strand, c, goal, s.margin, nearest);
            if (gap >= 0.0f) continue;
            goal = goal - HairSfNormalize(goal - nearest, Float3{ 0.0f, 1.0f, 0.0f }) * gap;
            moved = true;
        }
        if (!moved) break;
    }
    return goal;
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
    return HairMakeRodRows(strand.x[i], strand.x[i - 1], strand.x[i - 2], strand.frames[i - 2], RestDirection(strand, i - 2), strand.frames[i - 1],
        RestDirection(strand, i - 1), strand.rest[i] - strand.rest[i - 1], RestShift(strand, i, s),
        HAIR_ROD_STRETCH_COMPLIANCE * strand.rod.tensions[i] * ForceScale(s), RestTwist(strand, i - 1, s), strand.normal);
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

// Joint k's twist stiffness in the frames' solve: 1 / alpha_t times the fold weight w of the joint as the points now are
// (HairRodFoldWeight; the twist row is sqrt(w) times the unguarded one).
inline float Coupling(const Strand& strand, int k, const RodSettings& s)
{
    const float w = HairRodFoldWeight(strand.x[k] - strand.x[k - 1], strand.x[k + 1] - strand.x[k], HAIR_ROD_FOLD_GUARD_SMALL);
    return w / TwistCompliance(strand, k, s);
}

// The energy the frames' step minimizes, with the points held (step S10c): each frame k >= 1's bend of point k + 2 (the arc
// energy, HairRodBendTwistLoad's) and each joint's guarded twist, for `frames` lying on their segments, each first turned
// about its segment by `share` times `turns[k]` (none when `turns` is empty).
inline double FramesEnergy(const Strand& strand, const RodSettings& s, const std::vector<HairQuat>& frames, const std::vector<float>& turns = {},
    float share = 0.0f)
{
    const int n = static_cast<int>(strand.x.size());
    const auto turned = [&](int k) {
        if (k == 0 || turns.empty()) return frames[k];
        const Float3 d = HairSfNormalize(strand.x[k + 1] - strand.x[k], HairQuatRotate(frames[k], RestDirection(strand, k)));
        return HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(d, turns[k] * share), frames[k]));
    };
    double e = 0.0;
    HairQuat before = turned(0);
    for (int k = 1; k + 1 < n; ++k) {
        const HairQuat frame = turned(k);
        const Float3 d = HairSfNormalize(strand.x[k + 1] - strand.x[k], HairQuatRotate(frame, RestDirection(strand, k)));
        if (k + 2 < n) {
            const int i = k + 2;
            const Float3 goal = HairQuatRotate(frame, strand.rest[i] - strand.rest[i - 1] + RestShift(strand, i, s));
            e += HairRodBendEnergy(d, goal, strand.x[i] - strand.x[i - 1], SegmentLength(strand, i - 1), BendCompliance(strand, i, s));
        }
        const float twist = HairRodTwistAngle(before, RestDirection(strand, k - 1), frame, RestDirection(strand, k), d) - RestTwist(strand, k, s);
        e += 0.5 * static_cast<double>(Coupling(strand, k, s)) * twist * twist;
        before = frame;
    }
    return e;
}

// The frames after the substep's moves (hairRod.hlsli's HairRodUpdateFrames): each is carried to its segment's new
// direction (time-parallel transport, which is what the rows assumed), then the frames' turns about their segments are
// solved for with the points held: one Newton step of the energy over the turns (each joint's twist, and the bend of the
// point whose goal each frame carries; the bend's exact curvature, floored at HAIR_ROD_TWIST_CURVATURE_FLOOR of
// Gauss-Newton's), a tridiagonal system eliminated from the tip and solved from the root. Step S10c: a step that turns a
// frame by more than HAIR_ROD_FRAMES_SEARCH_ABOVE and raises the frames' energy (FramesEnergy) is halved, up to
// HAIR_ROD_FRAMES_SEARCH_HALVINGS times, until it does not. `s.tipTorque` is added to the last frame's row (a test load; the
// shader has none). Returns the largest turn taken. `exact` false: Gauss-Newton's curvature (tests).
inline float UpdateFrames(Strand& strand, const RodSettings& s, bool exact = true)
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
            load = HairRodBendTwistLoad(direction[k], goal, strand.x[i] - strand.x[i - 1], SegmentLength(strand, i - 1), compliance, exact);
        }
        if (k == last) load.force += s.tipTorque;
        const float coupling = Coupling(strand, k, s);
        const float residual = HairRodTwistAngle(carried[k - 1], RestDirection(strand, k - 1), carried[k], RestDirection(strand, k), direction[k]) -
            RestTwist(strand, k, s);
        // Row k: (stiffness + b_k + b_{k+1}) d_k - b_k d_{k-1} - b_{k+1} d_{k+1} = force - b_k r_k + b_{k+1} r_{k+1}.
        // Step S7: a frame whose segment lies between pinned (or kinematic) points is held as the root's is: it does not turn.
        const bool held = (k <= 1 || Pinned(strand, k)) && Pinned(strand, k + 1);
        const float diagonal = load.stiffness + coupling + nextCoupling + (held ? 1.0e30f : 0.0f);
        const float rhs = load.force - coupling * residual + nextCoupling * nextResidual;
        pivot[k] = diagonal - (k < last ? nextCoupling * nextCoupling / nextPivot : 0.0f);
        reduced[k] = rhs + (k < last ? nextCoupling * nextReduced / nextPivot : 0.0f);
        nextCoupling = coupling;
        nextResidual = residual;
        nextPivot = pivot[k];
        nextReduced = reduced[k];
    }
    strand.frames[0] = carried[0];
    std::vector<float> turns(static_cast<std::size_t>(n - 1), 0.0f);
    float turn = 0.0f, largest = 0.0f;
    for (int k = 1; k <= last; ++k) {
        turn = (reduced[k] + turn * Coupling(strand, k, s)) / pivot[k];
        if (!std::isfinite(turn)) turn = 0.0f;
        turns[k] = turn;
        largest = std::max(largest, std::abs(turn));
        strand.frames[k] = HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction[k], turn), carried[k]));
    }
    // The line search (step S10c), as the shader's: the frames are written at the full step; the energy before it is theirs
    // turned back by it, and a smaller share is theirs turned back by the rest.
    if (!s.framesSearch || largest <= HAIR_ROD_FRAMES_SEARCH_ABOVE) return largest;
    ++g_framesSearchCount[0];
    const double before = FramesEnergy(strand, s, strand.frames, turns, -1.0f);
    float share = 1.0f;
    double now = FramesEnergy(strand, s, strand.frames);
    for (int halving = 0; halving < HAIR_ROD_FRAMES_SEARCH_HALVINGS && now > before * (1.0 + HAIR_ROD_FRAMES_SEARCH_TOLERANCE); ++halving) {
        share *= 0.5f;
        now = FramesEnergy(strand, s, strand.frames, turns, share - 1.0f);
        ++g_framesSearchCount[1];
    }
    if (now > before * (1.0 + HAIR_ROD_FRAMES_SEARCH_TOLERANCE)) ++g_framesSearchCount[2];
    if (share < 1.0f) {
        for (int k = 1; k <= last; ++k) strand.frames[k] = HairQuatNormalize(HairQuatMul(HairQuatAxisAngle(direction[k], turns[k] * (share - 1.0f)), strand.frames[k]));
    }
    return largest * share;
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
// Contact admission (step S4c): the colliders each point was taken in for this substep, by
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
    if (!strand.pinReaction.empty()) strand.pinReaction[0] = strand.pinReaction[1] = Float3{}; // step S7: this solve's
    std::vector<HairBlock4> lowerNear(static_cast<std::size_t>(n)), lowerDiag(static_cast<std::size_t>(n));
    std::vector<Float4> y(static_cast<std::size_t>(n));
    std::vector<HairRodContact> contacts(static_cast<std::size_t>(n), HairRodNoContact());
    std::vector<Float3> normalA(static_cast<std::size_t>(n)), normalB(static_cast<std::size_t>(n)), prescribed(static_cast<std::size_t>(n));
    for (int j = 2; j < n; ++j) {
        SolveContactNormals(strand, j, s, admitted, releasedA, releasedB, normalA[j], normalB[j], prescribed[j]);
        contacts[j] = HairRodContactSpan(normalA[j], normalB[j], !releasedA[j], !releasedB[j]);
        if (stuck && (*stuck)[j] == 1 && Dot(contacts[j].e0, contacts[j].e0) > 0.5f) contacts[j].keep = 0.0f;
        // Friction through the solve (step S4e): a point that slides carries its kinetic friction impulse into the solve.
        if (stuck && (*stuck)[j] == 3) prescribed[j] = prescribed[j] + strand.friction[j] * SolveWeight(strand, j);
        if (!strand.weight.empty()) contacts[j].keep *= SolveWeight(strand, j); // the pull in the solve, the drag in the mass
        if (Pinned(strand, j)) { // step S7: held where it is, no contact of its own
            contacts[j] = HairRodNoContact();
            contacts[j].keep = 0.0f;
            normalA[j] = normalB[j] = prescribed[j] = Float3{};
        }
    }
    // Friction through the solve (step S4e): a stretch row between two points the solve cannot move (held by static
    // friction, or kinematic) has no solution but its residual, and its multiplier (the residual over a compliance of 1e-9)
    // is no reaction of anything: such a row is left out (a compliance of kAnchorCompliance), and its residual is kept as a
    // demand on its held ends instead (each holding the share of it it would take if it were free), tested with their
    // holding. (Bend and twist rows over fixed points keep their finite compliance: their multipliers are real elastic forces.)
    constexpr float kAnchorCompliance = 1.0e20f;
    const auto fixedPoint = [&](int j) { return j < 2 || contacts[j].keep == 0.0f; };
    std::vector<Float3> anchorDemand(static_cast<std::size_t>(n));
    HairRodRows previous{}, previous2{};
    HairBlock4 lDiag1 = HairBlock4Diagonal({ 1, 1, 1, 1 }), lDiag2 = lDiag1, lBefore1 = HairBlock4Zero();
    Float4 y1{}, y2{};
    for (int i = 2; i < n; ++i) {
        const HairRodRows rows = Rows(strand, i, s);
        const float bend = BendCompliance(strand, i, s);
        Float4 rowCompliance{ bend, bend, HAIR_ROD_STRETCH_COMPLIANCE, bend / (s.twistRatio * std::max(s.solveTwistScale, 1.0e-12f)) };
        if (s.frictionSolve && fixedPoint(i) && fixedPoint(i - 1)) {
            rowCompliance.z = kAnchorCompliance * h2;
            const float share = i - 1 < 2 ? 1.0f : 0.5f; // what the free end would take: all of it against the kinematic point 1
            anchorDemand[i] = anchorDemand[i] + rows.own.r2 * (rows.value.z * share);
            if (i - 1 >= 2) anchorDemand[i - 1] = anchorDemand[i - 1] - rows.own.r2 * (rows.value.z * share);
        }
        // Step S7: rows over pinned points only move nothing; they are left out (and so are not part of a pin's reaction).
        if (Pinned(strand, i) && fixedPoint(i - 1)) rowCompliance.z = kAnchorCompliance * h2;
        if (Pinned(strand, i) && fixedPoint(i - 1) && fixedPoint(i - 2)) rowCompliance = Float4{ 1.0f, 1.0f, 1.0f, 1.0f } * (kAnchorCompliance * h2);
        const HairBlock4 compliance = HairBlock4Diagonal(rowCompliance * (1.0f / h2));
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
        // Step S7: the kinematic points' share too, for a pin's reaction (the clamp's couple reaches them).
        if (i - 1 < 2 && !strand.pinReaction.empty()) strand.pinReaction[i - 1] = strand.pinReaction[i - 1] + HairGrad4Apply(rows.parent, lambda);
        if (i - 2 < 2 && !strand.pinReaction.empty()) strand.pinReaction[i - 2] = strand.pinReaction[i - 2] + HairGrad4Apply(rows.grand, lambda);
        // A point is written when the loop reaches it: the rows of i+1 and i+2 that also move it came first. `wanted`: the
        // move the rows give it against what its admitted contacts prescribe (moved itself without them).
        const Float3 wanted = moved[i] - prescribed[i];
        if (!lastSolve && admitted && !releasedA[i] && !releasedB[i] && !(stuck && (*stuck)[i])) {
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
        // Friction through the solve (step S4e): the impulse that holds a held point (the slide its holding took back and the
        // solve's push along the surface, per unit mass) against the cone of its normal impulse; outside it the point slides
        // with kinetic friction along it.
        bool overCone = false;
        Float3 kinetic{};
        if (s.frictionSolve && stuck && (*stuck)[i] == 1 && contacts[i].keep == 0.0f) {
            const float mass = 1.0f / std::max(SolveWeight(strand, i), 1.0e-6f);
            const Float3 required = ContactTangential((*held)[i] * mass - moved[i] + anchorDemand[i], contacts[i]);
            const float normal = std::max((*reactionBefore)[i] * mass + HairContactReaction(wanted, contacts[i]), 0.0f);
            const float length = Length(required);
            overCone = length > s.staticFriction * normal;
            kinetic = length > 0.0f ? required * std::min(1.0f, s.kineticFriction * normal / length) : required;
            strand.friction[i] = overCone && !lastSolve ? kinetic : required; // the last solve's hold stands (the passes may release it)
            strand.frictionNormal[i] = normal;
            static int debugLeft = std::getenv("HAIR_ROD_FRICTION_DEBUG") ? std::atoi(std::getenv("HAIR_ROD_FRICTION_DEBUG")) : 0;
            if (debugLeft > 0 && overCone) {
                --debugLeft;
                std::printf("    friction debug: point %d |required| %.3e (held %.3e, solve %.3e) normal %.3e (projection %.3e) mu_s %.2f\n", i, Length(required),
                    Length((*held)[i]), Length(ContactTangential(moved[i], contacts[i])), normal, (*reactionBefore)[i], s.staticFriction);
            }
        }
        if (!lastSolve && s.unilateral) {
            bool releaseA = false, releaseB = false;
            HairRodContactRelease(wanted, normalA[i], normalB[i], !releasedA[i], !releasedB[i], releaseA, releaseB);
            // A held point the solve would pull off is first let slide (its normal kept): holding it in all directions makes
            // the solve's reaction on it no guide to whether it leaves the surface (step S3).
            if (stuck && (*stuck)[i] == 1 && contacts[i].keep == 0.0f && (releaseA || releaseB)) {
                if (s.frictionSolve) strand.friction[i] = kinetic;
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
                if (s.frictionSolve ? overCone : Length(along - (*held)[i]) > s.staticFriction * normal) {
                    (*stuck)[i] = 2; // slides from the next solve
                    ++releases;
                }
            }
        }
        strand.x[i] = strand.x[i] + HairContactFilter(moved[i], contacts[i]) + prescribed[i];
        if (Pinned(strand, i) && static_cast<std::size_t>(i) < strand.pinReaction.size()) strand.pinReaction[i] = moved[i];
        // Friction through the solve (step S4e): kinetic friction only slows a slide. The impulse was set against the push that
        // held point met (along `friction`); where the solve's move with it takes the point back past where it was held, along
        // the friction, the slide went the other way: friction is turned to oppose it (at most stopping the point at its hold,
        // static, or reversing the impulse, kinetic against the new slide).
        if (stuck && (*stuck)[i] == 3 && i < static_cast<int>(strand.frictionAnchor.size())) {
            const float length = Length(strand.friction[i]) * SolveWeight(strand, i);
            if (length > 0.0f) {
                const Float3 along = strand.friction[i] * (1.0f / Length(strand.friction[i]));
                const float past = Dot(ContactTangential(strand.x[i] - strand.frictionAnchor[i], contacts[i]), along);
                float correction = 0.0f;
                if (past > 0.0f) {
                    correction = std::min(past, 2.0f * length);
                    strand.x[i] = strand.x[i] - along * correction;
                    ++g_frictionAudit.overshoots;
                }
                // The audit: the friction impulse applied, against the slide from the hold, never does positive work.
                const Float3 applied = along * (length - correction);
                const Float3 slide = ContactTangential(strand.x[i] - strand.frictionAnchor[i], contacts[i]);
                ++g_frictionAudit.solveApplications;
                g_frictionAudit.solveWorstAlong = std::max(g_frictionAudit.solveWorstAlong, Dot(applied, slide));
            }
        }
        if (!s.frictionProjectionOnly) strand.reaction[i] += HairContactReaction(wanted, contacts[i]) * SolveWeight(strand, i);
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
    if (strand.friction.size() != n) {
        strand.friction.assign(n, Float3{});
        strand.frictionNormal.assign(n, 0.0f);
        strand.frictionAnchor.assign(n, Float3{});
    }
    std::vector<Float3> before = strand.x;
    const std::vector<float> reactionBefore = strand.reaction;
    AdmittedContacts admitted(n, { -1, -1 });
    for (int solve = 0; solve < s.contactSolves; ++solve) {
        const int releases = BandedSolve(strand, s, releasedA, releasedB, solve + 1 == s.contactSolves, trace, s.stickInSolve ? &stuck : nullptr, &held,
            &reactionBefore, &admitted, &stats.admissions);
        if (releases == 0) break;
        stats.releases += releases;
        ++stats.resolves;
        // A point that slides, or whose contact was let go of, is no longer held: its slide is given back.
        for (std::size_t j = 0; j < n; ++j) {
            stats.slips += stuck[j] == 2 ? 1 : 0;
            if (stuck[j] && (stuck[j] == 2 || releasedA[j])) {
                if (strand.frictionAnchor.size() == n) strand.frictionAnchor[j] = before[j]; // where it was held (step S4e)
                before[j] = before[j] - held[j];
                held[j] = Float3{};
                // Friction through the solve (step S4e): one that slides keeps its contact and its kinetic friction impulse.
                const bool slides = s.frictionSolve && (s.frictionParts & 1) && stuck[j] == 2 && !releasedA[j];
                stats.frictionSlides += slides ? 1 : 0;
                stuck[j] = slides ? 3 : 0;
                if (!slides) strand.friction[j] = Float3{};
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
    const bool sliding = s.frictionSolve && (s.frictionParts & 4);
    if (sliding && strand.friction.size() != n) {
        strand.friction.assign(n, Float3{});
        strand.frictionNormal.assign(n, 0.0f);
        strand.frictionAnchor.assign(n, Float3{});
    }
    const std::vector<Capsule> colliders = Colliders(s);
    for (std::size_t j = 2; j < n; ++j) {
        if (Pinned(strand, static_cast<int>(j))) continue;
        for (const Capsule& c : colliders) {
            Float3 nearest;
            if (CapsuleGap(strand, c, strand.x[j], s.margin, nearest) > kContactBand) continue;
            const Float3 normal = HairSfNormalize(strand.x[j] - nearest, Float3{ 0.0f, 1.0f, 0.0f });
            const Float3 relative = strand.x[j] - strand.previous[j] - SurfaceStep(strand, strand.x[j], &c);
            Float3 moved = strand.x[j] - (relative - normal * Dot(relative, normal));
            // Back onto the surface it lay on (the slide was along its tangent plane).
            CapsuleGap(strand, c, moved, s.margin, nearest);
            moved = nearest + HairSfNormalize(moved - nearest, normal) * (c.radius + s.margin);
            // Friction through the solve, its kinematic part (frictionParts 4, step S4e): a point whose slide over the substep
            // is outside the cone of the projection's normal impulse is not held; it slides from the first solve, kinetic
            // friction against its slide as the solve's impulse.
            const Float3 hold = moved - strand.x[j];
            if (sliding && Length(hold) > s.staticFriction * strand.reaction[j]) {
                strand.stuck[j] = 3;
                strand.friction[j] = hold * std::min(1.0f, s.kineticFriction * strand.reaction[j] / Length(hold));
                strand.frictionNormal[j] = strand.reaction[j];
                strand.frictionAnchor[j] = moved;
                break;
            }
            strand.held[j] = hold;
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
        if (Pinned(strand, static_cast<int>(j))) continue;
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
        // Friction through the solve (step S4e): a point the solve held or let slide with kinetic friction has had its friction.
        const bool decided = s.frictionSolve && (s.frictionParts & 1) && j < strand.stuck.size() && strand.stuck[j] != 0;
        if (friction == 1 && strand.reaction[j] > 0.0f && s.legacyFriction == 0.0f && !decided) {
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

// The largest |strain| of the segments the stretch solve works on (1 .. n-2; segment 0 joins the two kinematic points), as
// the shader's metrics measure it.
inline float MaxStrain(const Strand& strand)
{
    float worst = 0.0f;
    for (std::size_t c = 1; c + 1 < strand.x.size(); ++c) {
        if ((c <= 1u || Pinned(strand, static_cast<int>(c))) && Pinned(strand, static_cast<int>(c + 1))) continue; // step S7: between pins
        worst = std::max(worst, HairRodSegmentStrain(strand.x[c], strand.x[c + 1], Length(strand.rest[c + 1] - strand.rest[c])));
    }
    return worst;
}

// `holdFixed` (a test variant from step S4a, HAIR_ROD_REPLAY_HOLD=1): a point static friction holds (Strand::stuck 1) has
// no inverse mass in it, as the kinematic point 1 has none. It removed the 40 mm/s hops of points held in the replays but
// made drapes and the GPU's shoulder groom worse (docs/hair.md, "Rejected approaches").
// `bound` (step S4d, RodSettings::stretchBound): the pass's correction is worked out whole first, and taken shorter, or not
// at all, when it would raise the largest strain (HAIR_ROD_STRETCH_BOUND_ABOVE); `stats` counts those passes.
// `weights` (step S4e: RodSettings::frictionSolve, pullInSolve): each point's inverse mass (0 for an anchor), in the
// elimination and in the moves; a row between two anchors (or an anchor and point 1) moves nothing and keeps its residual,
// its multiplier the share of the residual each end would take if free. `reactions`: each point's move at unit inverse
// mass from the pass's rows (what an anchor's holding takes).
inline void StretchSolveWeighted(Strand& strand, const std::vector<float>& weights, bool bound, SubstepStats* stats, std::vector<Float3>* reactions,
    std::vector<Float3>* anchorReactions = nullptr)
{
    const int n = static_cast<int>(strand.x.size());
    std::vector<float> pivot(static_cast<std::size_t>(n)), solved(static_cast<std::size_t>(n));
    const auto weight = [&](int j) { return j <= 1 ? 0.0f : weights[j]; };
    Float3 normalBefore{};
    float pivotBefore = 1.0f, solvedBefore = 0.0f;
    for (int c = 1; c + 1 < n; ++c) {
        const Float3 delta = strand.x[c + 1] - strand.x[c];
        const Float3 normal = Normalize(delta);
        const float lowerWeight = weight(c), upperWeight = weight(c + 1);
        const float offDiagonal = -lowerWeight * Dot(normalBefore, normal);
        const float residual = Length(strand.rest[c + 1] - strand.rest[c]) - Length(delta);
        float pv = lowerWeight + upperWeight - offDiagonal * offDiagonal / pivotBefore;
        if (lowerWeight == 0.0f && upperWeight == 0.0f) pv = c == 1 ? 1.0f : 2.0f; // between anchors: decoupled (anchorReactions)
        pv = std::max(pv, 1.0e-6f);
        const float sv = (residual - offDiagonal * solvedBefore) / pv;
        pivot[c + 1] = pv;
        solved[c + 1] = sv;
        normalBefore = normal;
        pivotBefore = pv;
        solvedBefore = sv;
    }
    std::vector<Float3> move(static_cast<std::size_t>(n));
    if (reactions) reactions->assign(static_cast<std::size_t>(n), Float3{});
    if (anchorReactions) anchorReactions->assign(static_cast<std::size_t>(n), Float3{});
    // A row's push on its two ends (n lambda on the upper, -n lambda on the lower): into `reactions`, or for a row between
    // anchors (which moves nothing, so every pass finds the same residual) into `anchorReactions`.
    const auto push = [&](int c, Float3 normal, float multiplier) {
        const bool between = weight(c) == 0.0f && weight(c + 1) == 0.0f;
        std::vector<Float3>* into = between ? anchorReactions : reactions;
        if (!into) return;
        (*into)[c + 1] = (*into)[c + 1] + normal * multiplier;
        (*into)[c] = (*into)[c] - normal * multiplier;
    };
    Float3 normalAfter{};
    float multiplierAfter = 0.0f;
    for (int c = n - 2; c >= 1; --c) {
        const Float3 normal = Normalize(strand.x[c + 1] - strand.x[c]);
        const float upperWeight = weight(c + 1);
        const float multiplier = solved[c + 1] + upperWeight * Dot(normal, normalAfter) * multiplierAfter / pivot[c + 1];
        move[c + 1] = (normal * multiplier - normalAfter * multiplierAfter) * upperWeight;
        push(c, normal, multiplier);
        normalAfter = normal;
        multiplierAfter = multiplier;
    }
    float share = 1.0f;
    if (bound) {
        const auto worstAt = [&](float t) {
            float worst = 0.0f;
            for (int c = 1; c + 1 < n; ++c) {
                worst = std::max(worst, HairRodSegmentStrain(strand.x[c] + move[c] * t, strand.x[c + 1] + move[c + 1] * t, Length(strand.rest[c + 1] - strand.rest[c])));
            }
            return worst;
        };
        const float before = MaxStrain(strand);
        if (before > HAIR_ROD_STRETCH_BOUND_ABOVE && worstAt(1.0f) > before) {
            share = 0.0f;
            float trial = 1.0f;
            for (unsigned halving = 0u; halving < HAIR_ROD_STRETCH_BOUND_HALVINGS; ++halving) {
                trial *= 0.5f;
                if (worstAt(trial) <= before) {
                    share = trial;
                    break;
                }
            }
            if (stats) {
                ++stats->raisedPasses;
                ++(share > 0.0f ? stats->shortenedPasses : stats->discardedPasses);
            }
        }
    }
    for (int j = 2; j < n; ++j) strand.x[j] = strand.x[j] + move[j] * share;
    if (reactions && share != 1.0f) {
        for (Float3& r : *reactions) r = r * share;
    }
    if (anchorReactions && share != 1.0f) {
        for (Float3& r : *anchorReactions) r = r * share;
    }
}

inline void StretchSolve(Strand& strand, bool holdFixed = false, bool bound = false, SubstepStats* stats = nullptr)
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
    if (!bound) {
        for (int c = n - 2; c >= 1; --c) {
            const Float3 normal = Normalize(strand.x[c + 1] - strand.x[c]);
            const float multiplier = solved[c + 1] + Dot(normal, normalAfter) * multiplierAfter / pivot[c + 1];
            if (weight(c + 1) > 0.0f) strand.x[c + 1] = strand.x[c + 1] + normal * multiplier - normalAfter * multiplierAfter;
            normalAfter = normal;
            multiplierAfter = multiplier;
        }
        return;
    }
    // The bounded correction: the whole pass's moves first (the same arithmetic, the points not yet moved), then the share of
    // them taken.
    // (The two parts of a point's move are kept apart, so that the whole pass adds them in the unbounded order.)
    std::vector<Float3> move(static_cast<std::size_t>(n)), along(static_cast<std::size_t>(n)), back(static_cast<std::size_t>(n));
    for (int c = n - 2; c >= 1; --c) {
        const Float3 normal = Normalize(strand.x[c + 1] - strand.x[c]);
        const float multiplier = solved[c + 1] + Dot(normal, normalAfter) * multiplierAfter / pivot[c + 1];
        if (weight(c + 1) > 0.0f) {
            along[c + 1] = normal * multiplier;
            back[c + 1] = normalAfter * multiplierAfter;
            move[c + 1] = along[c + 1] - back[c + 1];
        }
        normalAfter = normal;
        multiplierAfter = multiplier;
    }
    const auto worstAt = [&](float share) {
        float worst = 0.0f;
        for (int c = 1; c + 1 < n; ++c) {
            worst = std::max(worst, HairRodSegmentStrain(strand.x[c] + move[c] * share, strand.x[c + 1] + move[c + 1] * share,
                Length(strand.rest[c + 1] - strand.rest[c])));
        }
        return worst;
    };
    const float before = MaxStrain(strand);
    float share = 1.0f;
    if (before > HAIR_ROD_STRETCH_BOUND_ABOVE && worstAt(1.0f) > before) {
        share = 0.0f;
        float trial = 1.0f;
        for (unsigned halving = 0u; halving < HAIR_ROD_STRETCH_BOUND_HALVINGS; ++halving) {
            trial *= 0.5f;
            if (worstAt(trial) <= before) {
                share = trial;
                break;
            }
        }
        if (stats) {
            ++stats->raisedPasses;
            ++(share > 0.0f ? stats->shortenedPasses : stats->discardedPasses);
        }
    }
    for (int j = 2; j < n; ++j) strand.x[j] = strand.x[j] + along[j] * share - back[j] * share;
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

// Stage 4 M0 (HairDragShared.h): a point's move over a substep of h seconds from its last move `step`, the air's velocity
// `air`, the strand's direction `tangent` there and the acceleration `acceleration` (gravity less buoyancy, and any load):
// the velocity relative to the air, across and along the strand, relaxes exactly toward its terminal value at the drag
// rates of its speeds at the substep's start; the added mass divides what acts across. hairSimulate.hlsl's step 2r is the
// same arithmetic.
// `rateAcross` (when given): the drag rate across at the substep's start speed, without the added mass (stage 4 M1).
inline Float3 HairDragRelaxedStep(Float3 step, Float3 air, Float3 tangent, Float3 acceleration, const HairDragCoefficients& c, float h,
    float* rateAcrossOut = nullptr)
{
    const Float3 relative = step * (1.0f / h) - air;
    const float along = Dot(relative, tangent);
    const Float3 across = relative - tangent * along;
    const float accelerationAlong = Dot(acceleration, tangent);
    const Float3 accelerationAcross = acceleration - tangent * accelerationAlong;
    const float inertia = 1.0f / (1.0f + c.addedMass);
    const float rateRaw = HairDragRateAcross(Length(across), c.viscousRate * c.exposure, c.reynoldsPerSpeed);
    if (rateAcrossOut) *rateAcrossOut = rateRaw;
    const float rateAcross = rateRaw * inertia;
    const float rateAlong = HairDragRateAlong(std::fabs(along), c.viscousRate * c.exposure, c.reynoldsPerSpeed);
    const Float3 newAcross = across * HairDragRelaxFactor(rateAcross, h) + accelerationAcross * (inertia * HairDragDriveFactor(rateAcross, h));
    const float newAlong = along * HairDragRelaxFactor(rateAlong, h) + accelerationAlong * HairDragDriveFactor(rateAlong, h);
    return (air + newAcross + tangent * newAlong) * h;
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
// Step S7: a substep in three parts, so that a tie across strands can act between them (HairTieTests.cpp): SubstepSolve
// (kinematic and pinned points, integration, the shape pull, the first collision, the solves), SubstepStretchPass (a
// collision and a stretch pass, the first with friction; three of them), SubstepFinish (the last collision and the frames).
// Step S10a: SubstepSolve in two parts, so the guarded substep can forecast between them: SubstepIntegrate (kinematic and
// pinned points, integration) and SubstepConstrain (the shape pull, the first collision, the solves).
inline void SubstepIntegrate(Strand& strand, const RodSettings& s, Float3 air)
{
    const int n = static_cast<int>(strand.x.size());
    const float h = s.substepSeconds;
    strand.materialLength = 0.0f;
    strand.materialLength = MaterialLength(strand);
    strand.reaction.assign(static_cast<std::size_t>(n), 0.0f);
    for (int j = 0; j < n; ++j) {
        if (j >= 2 && !Pinned(strand, j)) continue;
        strand.previous[j] = strand.x[j];
        strand.x[j] = strand.rigid[j];
    }
    if (!strand.pinned.empty()) strand.pinReaction.assign(static_cast<std::size_t>(n), Float3{});
    const float across = 1.0f - std::exp(-s.damping * h), along = 1.0f - std::exp(-0.5f * s.damping * h);
    if (g_substepHook) g_substepHook(0, strand, h);
    const float stepScale = strand.lastSubstepSeconds > 0.0f ? h / strand.lastSubstepSeconds : 1.0f;
    if (strand.lastSubstepSeconds > 0.0f) strand.lastSubstepSeconds = h;
    // The strand's direction at each point is taken where the substep starts: the parent as it was before it moved (stage 4
    // M0: before, point 2 took the kinematic point 1 where this substep puts it and the others their parent as just
    // integrated, which tilted the drag's axes by the substep's travel over a segment).
    Float3 parentBefore = strand.previous[1];
    // Stage 4 M1: with the drag in the solve's mass, each point's inverse mass this substep.
    const bool dragWeights = s.physicalDrag && s.dragInSolve;
    if (s.pullInSolve || dragWeights) strand.weight.assign(static_cast<std::size_t>(n), 1.0f);
    else strand.weight.clear();
    for (int j = 2; j < n; ++j) {
        const Float3 before = Pinned(strand, j) ? strand.previous[j] : strand.x[j]; // a pinned point has moved already
        const Float3 tangent = HairSfNormalize(before - parentBefore, strand.normal);
        parentBefore = before;
        if (Pinned(strand, j)) continue;
        Float3 step = (strand.x[j] - strand.previous[j]) * stepScale;
        const Float3 load = (j == n - 1 ? s.tipLoad : Float3{}) + (static_cast<std::size_t>(j) < strand.load.size() ? strand.load[j] : Float3{});
        if (s.physicalDrag) {
            // Stage 4 M0: the velocity relative to the air relaxes exactly under the buoyant weight (HairDragRelaxedStep).
            float rateAcross = 0.0f;
            step = HairDragRelaxedStep(step, air, tangent, s.gravity * (1.0f - s.drag.buoyancy) + load, s.drag, h, &rateAcross);
            if (dragWeights) strand.weight[j] = HairDragSolveWeight(rateAcross, s.drag.addedMass, h);
            strand.previous[j] = strand.x[j];
            strand.x[j] = strand.x[j] + step;
            continue;
        }
        const Float3 relative = air * h - step;
        const Float3 relativeAlong = tangent * Dot(relative, tangent);
        step = step + (relative - relativeAlong) * across + relativeAlong * along;
        strand.previous[j] = strand.x[j];
        strand.x[j] = strand.x[j] + step + (s.gravity + load) * (h * h);
    }
    if (g_substepHook) g_substepHook(1, strand, h);
}

inline void SubstepConstrain(Strand& strand, const RodSettings& s, SubstepStats& stats, SolveTrace* trace = nullptr)
{
    const int n = static_cast<int>(strand.x.size());
    const float h = s.substepSeconds;
    const bool dragWeights = s.physicalDrag && s.dragInSolve;
    for (int j = 2; j < n && s.shapeCompliance > 0.0f; ++j) {
        if (Pinned(strand, j)) continue;
        const float u = static_cast<float>(j) / static_cast<float>(n - 1);
        const float c = s.shapeCompliance * u * u / (h * h) / (dragWeights ? strand.weight[j] : 1.0f); // stage 4 M1: against the drag's mass
        const Float3 goal = s.pullGoalOutside ? GoalOutside(strand, s, strand.rigid[j]) : strand.rigid[j];
        strand.x[j] = strand.x[j] + (goal - strand.x[j]) * (1.0f / (1.0f + c));
        if (s.pullInSolve) strand.weight[j] *= c / (1.0f + c); // the spring's stiffness as mass (step S4e)
    }
    if (g_substepHook) g_substepHook(2, strand, h);
    if (s.contactSolve) Collide(strand, s, 0, &stats.tunnels);
    if (s.contactSolve) HoldOnSurfaces(strand, s);
    if (g_substepHook) g_substepHook(3, strand, h);
    if (s.carryFrames) CarryFrames(strand);
    ContactSolve(strand, s, stats, trace);
    if (g_substepHook) g_substepHook(4, strand, h);
}

inline void SubstepSolve(Strand& strand, const RodSettings& s, Float3 air, SubstepStats& stats, SolveTrace* trace = nullptr)
{
    SubstepIntegrate(strand, s, air);
    SubstepConstrain(strand, s, stats, trace);
}

// Step S10a, the guard's forecast: whether a point from 2 on moved, since the part's start (`start`), further from its
// parent's move than HAIR_ROD_GUARD_FORECAST of their rest edge (point 2's parent is the kinematic point 1). As the shader's
// HairRodGuardForecastSplits.
inline bool GuardForecastSplits(const Strand& strand, const Strand& start)
{
    Float3 parentMove = strand.x[1] - start.x[1];
    for (std::size_t j = 2; j < strand.x.size(); ++j) {
        const Float3 move = strand.x[j] - start.x[j];
        if (HairRodGuardSplits(move, parentMove, Length(strand.rest[j] - strand.rest[j - 1]))) return true;
        parentMove = move;
    }
    return false;
}

inline void SubstepStretchPass(Strand& strand, const RodSettings& s, int pass, SubstepStats& stats)
{
    const int n = static_cast<int>(strand.x.size());
    const float h = s.substepSeconds;
    // Friction through the stretch passes (step S4e): held points are anchors; a pass that takes one's holding impulse out of
    // its cone lets it slide (inverse mass back) from the next pass. Step S7: pinned points are anchors too.
    const bool anchors = s.frictionSolve && (s.frictionParts & 2) && s.stickInSolve;
    const bool weighted = anchors || !strand.weight.empty() || !strand.pinned.empty() || !strand.stretchAnchors.empty();
    std::vector<float> weights;
    std::vector<Float3> reactions, anchorReactions;
    {
        Collide(strand, s, pass == 0 && !s.frictionLast ? 1 : 0);
        if (g_substepHook) g_substepHook(5 + 2 * pass, strand, h);
        if (weighted) {
            weights.assign(static_cast<std::size_t>(n), 1.0f);
            for (int j = 2; j < n; ++j) {
                const bool anchored = (anchors && static_cast<std::size_t>(j) < strand.stuck.size() && strand.stuck[j] == 1) || Pinned(strand, j) ||
                    (static_cast<std::size_t>(j) < strand.stretchAnchors.size() && strand.stretchAnchors[j] != 0);
                weights[j] = anchored ? 0.0f : SolveWeight(strand, j);
            }
            const bool wantReactions = anchors || !strand.pinned.empty();
            StretchSolveWeighted(strand, weights, s.stretchBound, &stats, wantReactions ? &reactions : nullptr, wantReactions ? &anchorReactions : nullptr);
            for (int j = 1; j < n && !strand.pinned.empty(); ++j) {
                if (Pinned(strand, j) || j == 1) strand.pinReaction[j] = strand.pinReaction[j] + reactions[j];
            }
            for (int j = 2; j < n && anchors; ++j) {
                if (strand.stuck[j] != 1) continue;
                Float3 a, b;
                ContactNormals(strand, j, s, a, b);
                const HairRodContact span = HairRodContactSpan(a, b, true, true);
                // The rows that moved a neighbour add their push to the holding impulse; a row between anchors is the same
                // demand every pass, so it is tested, not added.
                strand.friction[j] = strand.friction[j] + ContactTangential(reactions[j], span);
                if (std::getenv("HAIR_ROD_FRICTION_DEBUG")) {
                    std::printf("    stretch pass %d point %d: holding %.3e + rows %.3e + anchors %.3e against %.3e\n", pass, j, Length(strand.friction[j] - ContactTangential(reactions[j], span)),
                        Length(ContactTangential(reactions[j], span)), Length(ContactTangential(anchorReactions[j], span)), s.staticFriction * strand.frictionNormal[j]);
                }
                if (Length(strand.friction[j] + ContactTangential(anchorReactions[j], span)) > s.staticFriction * strand.frictionNormal[j]) {
                    strand.stuck[j] = 3;
                    strand.friction[j] = Float3{};
                    ++stats.stretchReleases;
                }
            }
        } else {
            StretchSolve(strand, s.stickInSolve && g_holdInStretch, s.stretchBound, &stats);
        }
        if (g_substepHook) g_substepHook(6 + 2 * pass, strand, h);
    }
}

inline void SubstepFinish(Strand& strand, const RodSettings& s, SubstepStats& stats)
{
    const float h = s.substepSeconds;
    if (s.frictionLast) Collide(strand, s, 1);
    Collide(strand, s, 2);
    stats.peakStrain = MaxStrain(strand);
    if (g_substepHook) g_substepHook(11, strand, h);
    // Newton steps on the exact curvature, line-searched (step S10c; before it Gauss-Newton steps while the turns were large).
    stats.residual = 1.0f;
    for (int iteration = 0; iteration < s.twistIterations; ++iteration) {
        stats.residual = UpdateFrames(strand, s);
        ++stats.iterations;
        if (stats.residual <= s.twistTolerance) break;
    }
}

inline SubstepStats Substep(Strand& strand, const RodSettings& s, Float3 air, SolveTrace* trace = nullptr)
{
    SubstepStats stats;
    SubstepSolve(strand, s, air, stats, trace);
    for (int pass = 0; pass < 3; ++pass) SubstepStretchPass(strand, s, pass, stats); // HAIR_STRETCH_PASSES
    SubstepFinish(strand, s, stats);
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
    int iterations = 0;   // the frames' Newton steps, over the substeps
    int resolves = 0;     // solves taken again, over the substeps
    bool nonfiniteReset = false; // the strand's state stopped being finite and it was put back on its rest pose (the shader's guard)
    int tunnels = 0; // point substeps in which a collider passed through the point (Collide's count), over every collider
    // Step S4d: the largest |strain| at any substep's end and at the frame's end; the bounded passes.
    float peakStrain = 0.0f;
    float endStrain = 0.0f;
    int raisedPasses = 0;
    int shortenedPasses = 0;
    int discardedPasses = 0;
    int slips = 0; // held points that slid (stickInSolve), over the frame's substeps
    // Step S10a (RodSettings::guarded): forecast halvings, parts taken back, extra stretch passes, parts accepted at one tick
    // still above the tolerance.
    int guardSplits = 0;
    int guardRetries = 0;
    int guardExtraPasses = 0;
    int guardCapped = 0;
    // Step S10f: a part of the frame ended above the tolerance having started with point 1 inside a collider, so the frame
    // stopped halving (GuardStartedInside; Strand::frustrated is set from it for the next frame).
    bool guardFutile = false;
    // Step S11a: of those, a part that started with a free point squeezed between two colliders (GuardStartedSqueezed).
    bool guardSqueezed = false;
};

// Step S10f (step S10e's limit, hairSimulate.hlsl's HairRodGuardStartedInside): whether point 1 at a part's start (`start`)
// lies more than `depth` inside any collider's surface, the colliders where the strand's poses now (the part's end) put them.
inline bool GuardStartedInside(const Strand& strand, Float3 start, const std::vector<Capsule>& colliders, float depth)
{
    for (const Capsule& c : colliders) {
        Float3 nearest;
        if (CapsuleGap(strand, c, start, 0.0f, nearest) < -depth) return true;
    }
    return false;
}

// Step S11a (HAIR_ROD_GUARD_SQUEEZE_* in HairRodShared.h; hairSimulate.hlsl's HairRodGuardStartedSqueezed): whether any free point
// (from 2 on, not pinned) at a part's start (`start`) lies within `band` of the surfaces (plus the margin) of two colliders whose
// normals there oppose, the colliders where the strand's poses now (the part's end) put them.
inline bool GuardStartedSqueezed(const Strand& strand, const Strand& start, const std::vector<Capsule>& colliders, float margin, float band)
{
    for (std::size_t j = 2; j < start.x.size() && colliders.size() >= 2u; ++j) {
        if (Pinned(strand, static_cast<int>(j))) continue;
        Float3 first{};
        bool found = false;
        for (const Capsule& c : colliders) {
            Float3 nearest;
            if (CapsuleGap(strand, c, start.x[j], margin, nearest) > band) continue;
            const Float3 normal = HairSfNormalize(start.x[j] - nearest, Float3{ 0.0f, 1.0f, 0.0f });
            if (found && HairRodGuardOpposed(first, normal)) return true;
            if (!found) first = normal;
            found = true;
        }
    }
    return false;
}

// Step S11b, the collider broad phase as hairSimulate.hlsl takes it: the colliders (a bit each) whose swept box comes within the
// strand's box (its points now and its rigid pose at the frame's end, grown by twice its fastest point's travel and the change of
// velocity the air and gravity can give, the root's turn off the chord, the margin and HAIR_SIM_BROAD_SLACK; then again by the kept
// colliders' travel), and the furthest a kept collider travels (`travel`, from the ends `a0`, `b0` where the colliders were).
inline unsigned int BroadMask(const Strand& strand, const Strand& end, const RodSettings& s, const std::vector<Capsule>& colliders,
    const std::vector<Float3>& a0, const std::vector<Float3>& b0, float seconds, float fastest, Float3 air, float& travel)
{
    Float3 low = strand.x[0];
    Float3 high = low;
    for (std::size_t j = 0; j < strand.x.size(); ++j) {
        const Float3 rigidEnd = HairQuatRotate(end.root, strand.rest[j]) + end.offset;
        low = Min(low, Min(strand.x[j], rigidEnd));
        high = Max(high, Max(strand.x[j], rigidEnd));
    }
    const float relax = s.physicalDrag ? 1.0f : std::clamp(s.damping * seconds, 0.0f, 1.0f);
    const float velocityChange = (Length(air) + fastest) * relax + Length(s.gravity) * seconds;
    const Float3 far = Max(Float3{ std::abs(low.x - end.offset.x), std::abs(low.y - end.offset.y), std::abs(low.z - end.offset.z) },
        Float3{ std::abs(high.x - end.offset.x), std::abs(high.y - end.offset.y), std::abs(high.z - end.offset.z) });
    float grow = 2.0f * (fastest + velocityChange) * seconds + HairBroadBulge(strand.root, end.root, Length(far)) + s.margin + HAIR_SIM_BROAD_SLACK;
    std::vector<Float3> sweptLow, sweptHigh;
    std::vector<float> travels;
    for (std::size_t c = 0; c < colliders.size(); ++c) {
        const Float3 a1 = CapsulePoint(end, colliders[c], colliders[c].a);
        const Float3 b1 = CapsulePoint(end, colliders[c], colliders[c].b);
        const bool body = FollowsBody(strand, colliders[c]);
        const Float3 from = body ? strand.bodyOffset : strand.offset;
        const Float3 to = body ? end.bodyOffset : end.offset;
        const float reach = std::max(std::max(Length(a0[c] - from), Length(b0[c] - from)), std::max(Length(a1 - to), Length(b1 - to)));
        const float g = colliders[c].radius + HairBroadBulge(body ? strand.body : strand.root, body ? end.body : end.root, reach);
        sweptLow.push_back(Min(Min(a0[c], b0[c]), Min(a1, b1)) - Float3{ g, g, g });
        sweptHigh.push_back(Max(Max(a0[c], b0[c]), Max(a1, b1)) + Float3{ g, g, g });
        travels.push_back(std::max(Length(a1 - a0[c]), Length(b1 - b0[c])));
    }
    unsigned int mask = 0u;
    for (int pass = 0; pass < 2; ++pass) {
        mask = 0u;
        travel = 0.0f;
        for (std::size_t c = 0; c < colliders.size(); ++c) {
            if (!HairBroadOverlap(low, high, grow, sweptLow[c], sweptHigh[c])) continue;
            mask |= 1u << c;
            travel = std::max(travel, travels[c]);
        }
        grow += travel;
    }
    return mask;
}

// One frame of `seconds`, as the shader takes it: the root goes from its pose now to (root, offset) and the body (with
// Strand::hasBody) to (body, bodyOffset), each interpolated over the substeps; `substeps` 0 takes the shader's count
// (FrameSubsteps, at least `asked`; `colliderTravel` false leaves the colliders' travel out of it, as before step S3).
inline FrameResult Frame(Strand& strand, RodSettings s, float seconds, HairQuat root, Float3 offset, HairQuat body, Float3 bodyOffset,
    int substeps = 0, int asked = 4, bool colliderTravel = true, Float3 air = Float3{})
{
    // Step S6: the guide's own friction (the shader scales the instance's by its first row's factor).
    s.staticFriction *= strand.frictionFactor;
    s.kineticFriction *= strand.frictionFactor;
    for (std::size_t j = 2; j < strand.shift.size() && j < strand.x.size(); ++j) {
        if (Pinned(strand, static_cast<int>(j))) continue;
        strand.x[j] = strand.x[j] + strand.shift[j];
        strand.previous[j] = strand.previous[j] + strand.shift[j];
    }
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
    // Step S10f: a guarded strand whose last frame was frustrated leaves its fastest point out (as the shader).
    const bool frustrated = s.guarded && strand.frustrated;
    for (std::size_t j = 2; j < strand.x.size() && !frustrated; ++j) travel = std::max(travel, Length(strand.x[j] - strand.previous[j]) / last * seconds);

    // The furthest either end of a collider goes over the frame (the guard's futility depth takes its share of a part). Step S11b:
    // only the colliders the strand's broad phase keeps (BroadMask); the others cannot touch it this frame.
    float fastest = 0.0f;
    for (std::size_t j = 2; j < strand.x.size(); ++j) fastest = std::max(fastest, Length(strand.x[j] - strand.previous[j]) / last);
    float colliderTravelMax = 0.0f;
    BroadMask(strand, end, s, colliders, a0, b0, seconds, fastest, air, colliderTravelMax);
    if (colliderTravel) travel = std::max(travel, colliderTravelMax);
    FrameResult result;
    result.substeps = substeps > 0 ? substeps : FrameSubsteps(travel, asked);
    s.substepSeconds = seconds / static_cast<float>(result.substeps);
    if (strand.lastSubstepSeconds <= 0.0f) strand.lastSubstepSeconds = last;
    int count = result.substeps;
    int taken = 0;
    // Step S10a: the guarded substep (HAIR_ROD_GUARD_* in HairRodShared.h), as hairSimulate.hlsl takes it: the frame is
    // count base substeps of HAIR_ROD_GUARD_TICKS ticks; each part is kept whole before it starts and restored when taken back.
    const unsigned int tickTotal = static_cast<unsigned int>(count) * HAIR_ROD_GUARD_TICKS;
    unsigned int tick = 0u;
    unsigned int ticks = HAIR_ROD_GUARD_TICKS;
    while (s.guarded && tick < tickTotal) {
        const unsigned int tickEnd = tick + ticks;
        const float share = static_cast<float>(tickEnd) / static_cast<float>(tickTotal);
        const Strand saved = strand;
        s.substepSeconds = seconds * (static_cast<float>(ticks) / static_cast<float>(tickTotal));
        Turn(strand, HairQuatNlerp(root0, root, share), offset0 + (offset - offset0) * share);
        if (strand.hasBody) MoveBody(strand, HairQuatNlerp(body0, body, share), bodyOffset0 + (bodyOffset - bodyOffset0) * share);
        SubstepStats stats;
        SubstepIntegrate(strand, s, air);
        const unsigned int halvings = static_cast<unsigned int>(result.guardSplits + result.guardRetries);
        if (ticks > HAIR_ROD_GUARD_FORECAST_TICKS && HairRodGuardMayHalve(halvings, result.guardFutile, static_cast<unsigned int>(asked)) &&
            GuardForecastSplits(strand, saved)) {
            strand = saved;
            ticks /= 2u;
            ++result.guardSplits;
            continue;
        }
        SubstepConstrain(strand, s, stats);
        int pass = 0;
        for (; pass < 3; ++pass) SubstepStretchPass(strand, s, pass, stats); // HAIR_STRETCH_PASSES
        float worst = MaxStrain(strand);
        // (Step S11a: none once the frame is futile, as the shader.)
        for (; pass < 3 + static_cast<int>(HAIR_ROD_GUARD_EXTRA_PASSES) && worst > HAIR_ROD_GUARD_TOLERANCE && !result.guardFutile; ++pass) {
            SubstepStretchPass(strand, s, pass, stats);
            ++result.guardExtraPasses;
            const float next = MaxStrain(strand);
            if (!(next < worst * HAIR_ROD_GUARD_PROGRESS)) break;
            worst = next;
        }
        SubstepFinish(strand, s, stats);
        if (stats.peakStrain > HAIR_ROD_GUARD_TOLERANCE) {
            // Step S10e's limits (step S10f: on the CPU too): no halving once a part is seen to have started with point 1 inside
            // a collider (past the colliders' travel over the part), and at most the budget's.
            // Step S11a: or with a free point squeezed between two colliders.
            if (!result.guardFutile) {
                const float partTravel = colliderTravelMax * (static_cast<float>(ticks) / static_cast<float>(tickTotal));
                result.guardFutile = GuardStartedInside(strand, saved.x[1], colliders, HAIR_ROD_GUARD_INSIDE + partTravel);
                if (!result.guardFutile && GuardStartedSqueezed(strand, saved, colliders, s.margin, HAIR_ROD_GUARD_SQUEEZE_BAND + partTravel)) {
                    result.guardFutile = true;
                    result.guardSqueezed = true;
                }
            }
            if (ticks > 1u && HairRodGuardMayHalve(halvings, result.guardFutile, static_cast<unsigned int>(asked))) {
                strand = saved;
                ticks /= 2u;
                ++result.guardRetries;
                continue;
            }
            ++result.guardCapped;
        }
        ++taken;
        result.tunnels += stats.tunnels;
        result.peakStrain = std::max(result.peakStrain, stats.peakStrain);
        result.raisedPasses += stats.raisedPasses;
        result.shortenedPasses += stats.shortenedPasses;
        result.discardedPasses += stats.discardedPasses;
        result.slips += stats.slips + stats.stretchReleases;
        result.iterations += stats.iterations;
        result.resolves += stats.resolves;
        tick = tickEnd;
        ticks = HairRodGuardNextTicks(tick);
    }
    if (s.guarded) {
        count = 0;
        strand.frustrated = result.guardFutile; // the shader's HAIR_GUIDE_STATE_FRUSTRATED for the next frame
    }
    for (int k = 1; k <= count; ++k) {
        const float share = static_cast<float>(k) / static_cast<float>(count);
        Turn(strand, HairQuatNlerp(root0, root, share), offset0 + (offset - offset0) * share);
        if (strand.hasBody) MoveBody(strand, HairQuatNlerp(body0, body, share), bodyOffset0 + (bodyOffset - bodyOffset0) * share);
        const SubstepStats stats = Substep(strand, s, air);
        ++taken;
        result.tunnels += stats.tunnels;
        result.peakStrain = std::max(result.peakStrain, stats.peakStrain);
        result.raisedPasses += stats.raisedPasses;
        result.shortenedPasses += stats.shortenedPasses;
        result.discardedPasses += stats.discardedPasses;
        result.slips += stats.slips + stats.stretchReleases;
        result.iterations += stats.iterations;
        result.resolves += stats.resolves;
    }
    result.substeps = taken;
    // Step S4f: a strand whose state is no longer finite starts again from its rest pose, at rest (hairSimulate.hlsl's guard).
    bool finite = true;
    for (const Float3& p : strand.x) finite = finite && std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z) && std::abs(p.x) < 1.0e30f &&
        std::abs(p.y) < 1.0e30f && std::abs(p.z) < 1.0e30f;
    if (!finite) {
        strand.x = strand.previous = strand.rigid;
        ResetFrames(strand);
        result.nonfiniteReset = true;
    }
    result.endStrain = MaxStrain(strand);
    return result;
}

} // namespace br::hair::rodcpu
