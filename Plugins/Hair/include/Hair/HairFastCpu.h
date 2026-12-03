#pragma once

// Step S17d: a CPU version of the fast solver's substep (hairSimulate.hlsl, HAIR_SOLVER_FAST; docs/hair.md, "The fast solver"),
// for the CPU tests: the same steps in the same order, with the bend arithmetic of HairRodShared.h (HairFastBend, the text the
// shader compiles). It shares the rod reference's strand, settings and capsule colliders (HairRodCpu.h): the head's sphere, neck
// and body capsules and RodSettings::extra. Points 0 and 1 and pinned points are kinematic on the rigid pose (the shader moves
// them on the substep's pose path; a test turning the root per substep sees the same).
//
// A substep: kinematic and pinned points; integrate (the rod's since S17f: rate drag toward the air at RodSettings::damping, along the
// strand at half, or the physical drag; gravity and the test loads); the shape pull; the bend sweep root to tip and back (symmetric Gauss-Seidel) at HAIR_FAST_BEND_FACTOR times the groom's
// compliance; HAIR_FAST_STRETCH_PASSES times collide and the exact stretch solve (pins as anchors); the follow-the-leader length pass
// with its velocity correction; collide once more, with Coulomb friction bounded by the substep's push-out; the length clamp (the
// same pass on segments off their rest length by more than HAIR_FAST_LENGTH_TOLERANCE). FastSettings' study fields reproduce S17c's substep and the variants docs/hair.md's "S17d results" compares.
// Step S17g: in three parts (SubstepStart, SubstepPass, SubstepEnd) so ties can act between strands; pinned points' reactions (what the bend
// solve and the stretch passes would move them by) go in Strand::pinReaction, so rodcpu::ClampReaction is a tie's load as on the GPU;
// Strand::pinShift moves pinned points off their rigid pose (a sliding tie's slide).

#include "Hair/HairRodCpu.h"
#include "Hair/HairRodShared.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace br::hair::fastcpu {

using rodcpu::Capsule;
using rodcpu::RodSettings;
using rodcpu::Strand;

// The fast solver's own choices, as the shader has them (HairRodShared.h's HAIR_FAST_*). The other fields are for studies.
struct FastSettings {
    float bendFactor = HAIR_FAST_BEND_FACTOR;     // on the groom's bend compliance (the direct solve)
    float sweepFactor = HAIR_FAST_SWEEP_FACTOR;   // ... the sweep's (direct false)
    bool symmetric = true;                         // false: one sweep root to tip (before S17d)
    int stretchPasses = HAIR_FAST_STRETCH_PASSES;  // collide + exact stretch passes before the last collision
    bool leader = true;                            // the follow-the-leader length pass
    float leaderDamping = HAIR_FAST_LEADER_DAMPING; // its velocity correction (Mueller et al. 2012's s_damping)
    bool coulomb = true;                           // false: S17c's friction (the kinetic share of the slide lost at the last pass, inside only)
    bool leaderLast = false;                       // study: the length pass after the last collision (not before it)
    float stretchCompliance = 0.0f;                // s^2, hair.sim stretch_compliance
    int sweeps = 1;                                // study: symmetric sweeps a substep
    bool accumulate = false;                       // study: the multipliers kept over the substep's sweeps (XPBD's lambda)
    bool leaderKeepsVelocity = false;              // study: the length pass's moves leave every velocity as it was (no DFTL correction)
    bool lengthClamp = true;                       // study: false leaves out the clamp after the last collision
    bool frictionFirst = false;                    // study: friction in the first collision (not the last)
    bool direct = true;                            // step S17d2: the direct bend solve (HairFastFactor in HairRodShared.h); false: S17d's sweep
    float chebyshevRho = 0.0f;                     // study (S17d2): Chebyshev acceleration of the sweeps (Wang 2015) at this spectral radius
    int longRange = 0;                             // study (S17d2): extra bend constraints from each point to its ancestor 2, 4 .. 2^longRange up
    float longRangeFactor = 1.0f;                  // study (S17d2): their compliance (the chord's) times this
    int newton = 1;                                // study (S17d2): direct solves a substep (relinearised)
    float restCap = HAIR_FAST_MAX_REST_SHIFT;      // step S17e: the sag-free rest offset's move over its segment, at most
};

struct FastStats {
    float strainBeforeLeader = 0.0f; // the largest |strain| after the stretch passes
    float strain = 0.0f;             // ... at the substep's end
    float leaderMove = 0.0f;         // the length pass's largest move
    float penetration = 0.0f;        // the deepest a free point ends inside a collider (0: none)
};

inline bool FastPinned(const Strand& strand, int j) { return j < 2 || rodcpu::Pinned(strand, j); }

// The bend compliance of point i's constraint over h^2 (the shader's: HairRodBendComplianceOf of the rest chord and the
// material length, over the point's stiffness row, times the calibration factor).
inline float FastBendCompliance(const Strand& strand, int i, const RodSettings& s, const FastSettings& f)
{
    const float stiffness = static_cast<std::size_t>(i) < strand.stiffness.size() && strand.stiffness[i] > 0.0f ? strand.stiffness[i] : 1.0f;
    const float chord = Length(strand.rigid[i] - strand.rigid[i - 1]);
    return (f.direct ? f.bendFactor : f.sweepFactor) * HairRodBendComplianceOf(s.bendCompliance, chord, rodcpu::MaterialLength(strand)) / stiffness /
        (s.substepSeconds * s.substepSeconds);
}

// Step S17e: point i's rest offset, the groomed one moved by its sag-free rest multipliers (Strand::fastRest, SolveFastRest) times the
// bend compliance (the row's, as the solve takes it, without h^2) and gravity over the build gravity, turned with the root as the rigid
// pose is (hairSimulate.hlsl's HairFastRestOffset).
inline Float3 FastRestOffset(const Strand& strand, int i, const RodSettings& s, const FastSettings& f)
{
    const Float3 offset = strand.rigid[i] - strand.rigid[i - 1];
    if (static_cast<std::size_t>(i) >= strand.fastRest.size()) return offset;
    const float compliance = FastBendCompliance(strand, i, s, f) * (s.substepSeconds * s.substepSeconds);
    return offset + HairQuatRotate(strand.root, HairFastRestShift(strand.fastRest[i], compliance, rodcpu::ForceScale(s), Length(offset), f.restCap));
}

inline void FastBendStep(Strand& strand, int i, const RodSettings& s, const FastSettings& f, std::vector<Float3>& lambda)
{
    const float selfWeight = FastPinned(strand, i) ? 0.0f : 1.0f;
    const float parentWeight = FastPinned(strand, i - 1) ? 0.0f : 1.0f;
    const float grandWeight = FastPinned(strand, i - 2) ? 0.0f : 1.0f;
    const Float3 restDirection = HairSfNormalize(strand.rigid[i - 1] - strand.rigid[i - 2], strand.normal);
    const HairFastBendStep step = HairFastBend(strand.x[i], strand.x[i - 1], strand.x[i - 2], restDirection, FastRestOffset(strand, i, s, f),
        selfWeight, parentWeight, grandWeight, FastBendCompliance(strand, i, s, f), f.accumulate ? lambda[i] : Float3{});
    lambda[i] = lambda[i] + step.multiplier;
    strand.x[i] = strand.x[i] + step.multiplier * selfWeight;
    strand.x[i - 1] = strand.x[i - 1] - (step.multiplier + step.turned) * parentWeight;
    strand.x[i - 2] = strand.x[i - 2] + step.turned * grandWeight;
}

// Step S17d2: the bend constraints solved exactly once (HairRodShared.h's HairFastFactor: block Cholesky over the chain, root to tip with
// the forward substitution, then back substitution tip to root; step S17h: both substitutions in the Cholesky form), multipliers from
// zero; the points move by W J^T lambda.
inline void FastBendDirect(Strand& strand, const RodSettings& s, const FastSettings& f, std::vector<Float3>& total)
{
    // `total`: the multipliers so far this substep (more than one solve relinearises: rhs -(C + compliance lambda)).
    const int n = static_cast<int>(strand.x.size());
    const auto weight = [&](int j) { return j >= 0 && !FastPinned(strand, j) ? 1.0f : 0.0f; };
    const std::size_t rowsCount = static_cast<std::size_t>(n) + 2u;
    std::vector<HairFastMat3> c1s(rowsCount, HairFastMatScaled(0.0f)), qs(rowsCount, HairFastMatScaled(0.0f));
    std::vector<HairFastBendRowState> rows(rowsCount);
    std::vector<Float3> z(rowsCount), lambda(rowsCount);
    HairFastMat3 q1 = HairFastMatScaled(1.0f), q2 = HairFastMatScaled(1.0f), c1Before = HairFastMatScaled(0.0f), turnBefore = HairFastMatScaled(0.0f);
    Float3 y1{}, y2{};
    for (int i = 2; i < n; ++i) {
        const std::size_t r = static_cast<std::size_t>(i);
        const float w = weight(i), wp = weight(i - 1), wg = weight(i - 2);
        const Float3 restDirection = HairSfNormalize(strand.rigid[i - 1] - strand.rigid[i - 2], strand.normal);
        const HairFastBendRowState row = HairFastBendRow(strand.x[i], strand.x[i - 1], strand.x[i - 2], restDirection, FastRestOffset(strand, i, s, f));
        rows[r] = row;
        const bool free = w + wp + wg > 0.0f;
        const float compliance = FastBendCompliance(strand, i, s, f);
        const HairFastMat3 turn = HairFastTurnMatrix(row.d, row.o, row.sOverL, row.invL);
        const HairFastFactorRow factor = HairFastFactor(turn, turnBefore, w, wp, wg, compliance, q1, q2, c1Before);
        const Float3 y = HairFastLowerVec(factor.q, (free ? Float3{} - row.c - total[r] * compliance : Float3{}) - HairFastMatVec(factor.c1, y1) -
            HairFastMatVec(factor.c2, y2));
        z[r] = y;
        c1s[r] = factor.c1;
        qs[r] = factor.q;
        q2 = q1;
        q1 = factor.q;
        c1Before = factor.c1;
        turnBefore = turn;
        y2 = y1;
        y1 = y;
    }
    for (int i = n - 1; i >= 2; --i) {
        const std::size_t r = static_cast<std::size_t>(i);
        // C2_{i+2} = w_i M_{i+2} Q_i^T (not stored: hairSimulate.hlsl recomputes M), so C2_{i+2}^T lambda = w_i Q_i M_{i+2}^T lambda.
        const HairFastBendRowState& far = rows[r + 2u];
        const Float3 farTurned = i + 2 < n ? HairFastTurnTVec(far.d, far.o, far.sOverL, far.invL, lambda[r + 2u]) : Float3{};
        lambda[r] = HairFastLowerTVec(qs[r], z[r] - HairFastMatTVec(c1s[r + 1u], lambda[r + 1u]) - HairFastLowerVec(qs[r], farTurned) * weight(i));
    }
    for (int i = 2; i < n; ++i) total[static_cast<std::size_t>(i)] = total[static_cast<std::size_t>(i)] + lambda[static_cast<std::size_t>(i)];
    // (Step S17g: a fixed point's move, had it been free, is its reaction: Strand::pinReaction, the clamp's load as the shader's clampReaction.)
    const bool reactions = !strand.pinned.empty() && strand.pinReaction.size() == static_cast<std::size_t>(n);
    for (int j = reactions ? 0 : 2; j < n; ++j) {
        if (weight(j) == 0.0f && !(reactions && FastPinned(strand, j))) continue;
        const std::size_t r = static_cast<std::size_t>(j);
        Float3 move = lambda[r];
        if (j + 1 < n) move = move - lambda[r + 1u] - HairFastTurnTVec(rows[r + 1u].d, rows[r + 1u].o, rows[r + 1u].sOverL, rows[r + 1u].invL, lambda[r + 1u]);
        if (j + 2 < n) move = move + HairFastTurnTVec(rows[r + 2u].d, rows[r + 2u].o, rows[r + 2u].sOverL, rows[r + 2u].invL, lambda[r + 2u]);
        if (weight(j) == 0.0f) strand.pinReaction[r] = strand.pinReaction[r] + move;
        else strand.x[j] = strand.x[j] + move;
    }
}

// Study (S17d2): long-range bend constraints, each point to its ancestor `span` up, the rest offset turned with that ancestor's
// parent segment, at the chord's compliance times longRangeFactor; one Gauss-Seidel pass root to tip and back.
inline void FastLongRange(Strand& strand, const RodSettings& s, const FastSettings& f, int span)
{
    const int n = static_cast<int>(strand.x.size());
    auto step = [&](int i) {
        const int a = i - span, g = a - 1;
        const float selfWeight = FastPinned(strand, i) ? 0.0f : 1.0f, parentWeight = FastPinned(strand, a) ? 0.0f : 1.0f, grandWeight = FastPinned(strand, g) ? 0.0f : 1.0f;
        const float chord = Length(strand.rigid[i] - strand.rigid[a]);
        const float compliance = f.longRangeFactor * f.sweepFactor * HairRodBendComplianceOf(s.bendCompliance, chord, rodcpu::MaterialLength(strand)) /
            (s.substepSeconds * s.substepSeconds);
        const HairFastBendStep st = HairFastBend(strand.x[i], strand.x[a], strand.x[g], HairSfNormalize(strand.rigid[a] - strand.rigid[g], strand.normal),
            strand.rigid[i] - strand.rigid[a], selfWeight, parentWeight, grandWeight, compliance, Float3{});
        strand.x[i] = strand.x[i] + st.multiplier * selfWeight;
        strand.x[a] = strand.x[a] - (st.multiplier + st.turned) * parentWeight;
        strand.x[g] = strand.x[g] + st.turned * grandWeight;
    };
    for (int i = span + 1; i < n; ++i) step(i);
    for (int i = n - 1; i >= span + 1; --i) step(i);
}

// The exact stretch solve over the chain (Thomas algorithm), points 0 and 1 and pins as anchors: hairSimulate.hlsl's fast pass.
inline void FastStretchPass(Strand& strand, const RodSettings& s, const FastSettings& f)
{
    const int n = static_cast<int>(strand.x.size());
    std::vector<float> pivot(static_cast<std::size_t>(n)), solved(static_cast<std::size_t>(n));
    const float compliance = f.stretchCompliance / (s.substepSeconds * s.substepSeconds);
    Float3 normalBefore{};
    float pivotBefore = 1.0f, solvedBefore = 0.0f;
    for (int c = 1; c + 1 < n; ++c) {
        const Float3 restDelta = strand.rigid[c + 1] - strand.rigid[c];
        const Float3 delta = strand.x[c + 1] - strand.x[c];
        const Float3 normal = HairSfNormalize(delta, HairSfNormalize(restDelta, strand.normal));
        const float lowerWeight = FastPinned(strand, c) ? 0.0f : 1.0f;
        const float upperWeight = FastPinned(strand, c + 1) ? 0.0f : 1.0f;
        const float offDiagonal = -lowerWeight * Dot(normalBefore, normal);
        float pv = lowerWeight + upperWeight + compliance - offDiagonal * offDiagonal / pivotBefore;
        if (lowerWeight == 0.0f && upperWeight == 0.0f) pv = c == 1 ? 1.0f : 2.0f;
        const float sv = (Length(restDelta) - Length(delta) - offDiagonal * solvedBefore) / pv;
        pivot[c + 1] = pv;
        solved[c + 1] = sv;
        normalBefore = normal;
        pivotBefore = pv;
        solvedBefore = sv;
    }
    Float3 normalAfter{};
    float multiplierAfter = 0.0f;
    const bool reactions = !strand.pinned.empty() && strand.pinReaction.size() == static_cast<std::size_t>(n); // (step S17g, as FastBendDirect)
    for (int c = n - 2; c >= 1; --c) {
        const Float3 normal = HairSfNormalize(strand.x[c + 1] - strand.x[c], HairSfNormalize(strand.rigid[c + 1] - strand.rigid[c], strand.normal));
        const float upperWeight = FastPinned(strand, c + 1) ? 0.0f : 1.0f;
        const float multiplier = solved[c + 1] + upperWeight * Dot(normal, normalAfter) * multiplierAfter / pivot[c + 1];
        if (reactions && upperWeight == 0.0f) strand.pinReaction[c + 1] = strand.pinReaction[c + 1] + normal * multiplier - normalAfter * multiplierAfter;
        if (reactions && c == 1) strand.pinReaction[1] = strand.pinReaction[1] - normal * multiplier;
        strand.x[c + 1] = strand.x[c + 1] + (normal * multiplier - normalAfter * multiplierAfter) * upperWeight;
        normalAfter = normal;
        multiplierAfter = multiplier;
    }
}

// The colliders projected (each push out adds to the point's normal reaction this substep); a point in contact (within the band
// of a surface) takes, with `friction`, Coulomb friction bounded by that reaction so far against the collider's material point and,
// with `last`, keeps no velocity into the surface.
inline void FastCollide(Strand& strand, const RodSettings& s, const FastSettings& f, bool friction, bool last)
{
    const std::vector<Capsule> colliders = rodcpu::Colliders(s);
    const float staticFriction = s.staticFriction * strand.frictionFactor, kineticFriction = s.kineticFriction * strand.frictionFactor;
    for (std::size_t j = 2; j < strand.x.size(); ++j) {
        if (FastPinned(strand, static_cast<int>(j))) continue;
        Float3 contactNormal{};
        const Capsule* contact = nullptr;
        for (const Capsule& c : colliders) {
            Float3 nearest;
            const float gap = rodcpu::CapsuleGap(strand, c, strand.x[j], s.margin, nearest);
            const Float3 normal = HairSfNormalize(strand.x[j] - nearest, Float3{ 0.0f, 1.0f, 0.0f });
            if (gap <= rodcpu::kContactBand && Dot(contactNormal, contactNormal) == 0.0f) {
                contactNormal = normal;
                contact = &c;
            }
            if (gap >= 0.0f) continue;
            strand.x[j] = strand.x[j] - normal * gap;
            strand.reaction[j] -= gap;
            if (last && !f.coulomb) {
                // S17c: the kinetic share of the slide lost, the inward velocity too (inside only).
                const Float3 relative = strand.x[j] - strand.previous[j] - rodcpu::SurfaceStep(strand, strand.x[j], &c);
                const float outward = Dot(relative, normal);
                const Float3 kept = (relative - normal * outward) * (1.0f - std::clamp(kineticFriction, 0.0f, 1.0f)) + normal * std::max(outward, 0.0f);
                strand.previous[j] = strand.x[j] - kept - rodcpu::SurfaceStep(strand, strand.x[j], &c);
            }
        }
        if (!f.coulomb || contact == nullptr) continue;
        const Float3 relative = strand.x[j] - strand.previous[j] - rodcpu::SurfaceStep(strand, strand.x[j], contact);
        if (friction && strand.reaction[j] > 0.0f) strand.x[j] = strand.x[j] + HairRodFrictionMove(relative, contactNormal, strand.reaction[j], staticFriction, kineticFriction);
        if (last) strand.previous[j] = strand.previous[j] + contactNormal * std::min(Dot(relative, contactNormal), 0.0f);
    }
}

// Follow the leader (Mueller et al. 2012): each free point put back at its rest length from its parent along their segment, root
// to tip; its parent's velocity takes leaderDamping of the move back (the velocity correction). Returns the largest move.
inline float FastLeaderPass(Strand& strand, const FastSettings& f, float tolerance = 0.0f)
{
    float largest = 0.0f;
    for (int i = 2; i < static_cast<int>(strand.x.size()); ++i) {
        if (FastPinned(strand, i)) continue;
        const Float3 move = HairFastLeaderMove(strand.x[i], strand.x[i - 1], strand.rigid[i] - strand.rigid[i - 1], strand.normal, tolerance);
        strand.x[i] = strand.x[i] + move;
        if (f.leaderKeepsVelocity) strand.previous[i] = strand.previous[i] + move;
        else if (!FastPinned(strand, i - 1)) strand.previous[i - 1] = strand.previous[i - 1] + move * f.leaderDamping;
        largest = std::max(largest, Length(move));
    }
    return largest;
}

inline float FastMaxStrain(const Strand& strand)
{
    float worst = 0.0f;
    for (std::size_t c = 1; c + 1 < strand.x.size(); ++c) {
        if (FastPinned(strand, static_cast<int>(c)) && FastPinned(strand, static_cast<int>(c + 1))) continue;
        worst = std::max(worst, HairRodSegmentStrain(strand.x[c], strand.x[c + 1], Length(strand.rigid[c + 1] - strand.rigid[c])));
    }
    return worst;
}

// One substep in three parts (step S17g: a test of ties acts between the strands' parts as the simulate pass does, the free ties'
// projection before each stretch pass): SubstepStart (integrate, pull, bend), SubstepPass (collide and stretch, `pass` of
// FastSettings::stretchPasses), SubstepEnd (the length pass, the last collision, the clamp). `air` is the air's velocity (m/s).
inline void SubstepStart(Strand& strand, const RodSettings& s, const FastSettings& f = FastSettings{}, Float3 air = Float3{})
{
    const int n = static_cast<int>(strand.x.size());
    const float h = s.substepSeconds;
    // Integrate (step S17f: the rod's, rodcpu::SubstepIntegrate: kinematic and pinned points on their rigid pose, a velocity the last
    // move over the substep it took, drag toward the air across and along the strand (the rate's along at half), or the physical drag
    // (RodSettings::physicalDrag), gravity and the test loads).
    rodcpu::SubstepIntegrate(strand, s, air);
    for (std::size_t j = 2; j < strand.pinShift.size() && j < strand.x.size(); ++j) {
        if (rodcpu::Pinned(strand, static_cast<int>(j))) strand.x[j] = strand.x[j] + strand.pinShift[j]; // (step S17g: a sliding tie's slide)
    }
    // The shape pull toward the rigid pose, its compliance growing from root to tip.
    for (int j = 2; j < n && s.shapeCompliance > 0.0f; ++j) {
        if (FastPinned(strand, j)) continue;
        const float u = static_cast<float>(j) / static_cast<float>(n - 1);
        const float c = s.shapeCompliance * u * u / (h * h);
        strand.x[j] = strand.x[j] + (strand.rigid[j] - strand.x[j]) * (1.0f / (1.0f + c));
    }
    // Bend: Gauss-Seidel root to tip, then tip to root.
    std::vector<Float3> lambda(static_cast<std::size_t>(n));
    std::vector<Float3> older, before;
    float omega = 1.0f;
    for (int sweep = 0; sweep < f.sweeps && !f.direct; ++sweep) {
        before = strand.x;
        for (int i = 2; i < n; ++i) FastBendStep(strand, i, s, f, lambda);
        for (int i = n - 1; i >= 2 && f.symmetric; --i) FastBendStep(strand, i, s, f, lambda);
        for (int span = 2, level = 0; level < f.longRange; span *= 2, ++level) FastLongRange(strand, s, f, span);
        if (f.chebyshevRho > 0.0f) {
            // Wang 2015: x <- omega (x - x_older) + x_older, omega 1, 2 / (2 - rho^2), then 4 / (4 - rho^2 omega).
            const float rho2 = f.chebyshevRho * f.chebyshevRho;
            omega = sweep == 0 ? 1.0f : sweep == 1 ? 2.0f / (2.0f - rho2) : 4.0f / (4.0f - rho2 * omega);
            if (sweep > 0) {
                for (int j = 2; j < n; ++j)
                    if (!FastPinned(strand, j)) strand.x[j] = older[j] + (strand.x[j] - older[j]) * omega;
            }
            older = before;
        }
    }
    for (int k = 0; k < f.newton && f.direct; ++k) FastBendDirect(strand, s, f, lambda);
}

inline void SubstepPass(Strand& strand, const RodSettings& s, const FastSettings& f, int pass)
{
    FastCollide(strand, s, f, f.frictionFirst && pass == 0, false);
    FastStretchPass(strand, s, f);
}

inline FastStats SubstepEnd(Strand& strand, const RodSettings& s, const FastSettings& f = FastSettings{})
{
    FastStats stats;
    const int n = static_cast<int>(strand.x.size());
    stats.strainBeforeLeader = FastMaxStrain(strand);
    if (f.leader && !f.leaderLast) stats.leaderMove = FastLeaderPass(strand, f);
    FastCollide(strand, s, f, !f.frictionFirst, true);
    if (f.leader && f.leaderLast) stats.leaderMove = FastLeaderPass(strand, f);
    if (f.leader && !f.leaderLast && f.lengthClamp) stats.leaderMove = std::max(stats.leaderMove, FastLeaderPass(strand, f, HAIR_FAST_LENGTH_TOLERANCE));
    stats.strain = FastMaxStrain(strand);
    for (int j = 2; j < n; ++j) {
        if (FastPinned(strand, j)) continue;
        stats.penetration = std::max(stats.penetration, -rodcpu::NearestGap(strand, strand.x[j], s));
    }
    return stats;
}

inline FastStats Substep(Strand& strand, const RodSettings& s, const FastSettings& f = FastSettings{}, Float3 air = Float3{})
{
    SubstepStart(strand, s, f, air);
    for (int pass = 0; pass < f.stretchPasses; ++pass) SubstepPass(strand, s, f, pass);
    return SubstepEnd(strand, s, f);
}

} // namespace br::hair::fastcpu
