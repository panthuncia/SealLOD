#pragma once

// A CPU version of the `cosserat` solver's substep (hairCosserat.hlsli, hairSimulate.hlsl's HAIR_SOLVER_COSSERAT), on the
// rod CPU reference's strands, colliders and helpers (HairRodCpu.h): the same steps in the same order as the shader, with
// HairCosseratShared.h's arithmetic, the text the shader compiles. `strand.frames` are the Cosserat frames (groom rest
// space -> world, as the rod's), `strand.rod` is not used.

#include "Hair/HairCosseratShared.h"
#include "HairRodCpu.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace br::hair::rodcpu {

// The cosserat solver's own controls (HairSimSettings' cosserat fields); the rest (step, material, pull, gravity, drag,
// friction, colliders, test loads, restForces for the sag-free rest state) are RodSettings'.
struct CosseratSettings {
    int iterations = 4;        // position and orientation sweeps a substep (cosserat_iterations)
    float stretchRatio = 0.25f; // k~_ss over 4 k~_bt / l^2 (cosserat_stretch_ratio)
    int stretchPasses = 1;      // exact stretch solves after the sweeps, each after a collision (cosserat_stretch_passes)
    int exactSteps = 0;        // the paper's fixed-point refinements of lambda (0: its approximation)
    bool alternate = true;     // the position sweep runs root to tip, then the next tip to root
    bool adaptiveStart = true; // the sweeps start from the adaptive guess (false: from y)
    bool fused = false;        // one sweep an iteration: each point's step, then the segment it closes (false: the paper's two)
};

// The sag-free rest state of a strand as the shader works it out each frame (HairCosseratPrepareRest): each segment's
// director prestress and each joint's rest quaternion.
struct CosseratRest {
    std::vector<Float3> sigma; // by segment (groom space)
    std::vector<HairQuat> joint; // by joint k (segments k and k+1)
};

inline float CosseratBendStiffness(const RodSettings& s) { return 1.0e-8f / std::max(s.bendCompliance, 1.0e-20f); }

inline float CosseratStretch(const Strand& strand, int k, const RodSettings& s, const CosseratSettings& c)
{
    return HairCosseratStretchStiffness(CosseratBendStiffness(s), c.stretchRatio, SegmentLength(strand, k));
}

inline float CosseratJoint(const Strand& strand, int k, const RodSettings& s)
{
    return HairCosseratJointStiffness(CosseratBendStiffness(s), SegmentLength(strand, k), SegmentLength(strand, k + 1));
}

// A point's lumped mass (per unit linear density: a length).
inline float CosseratMass(const Strand& strand, int i)
{
    const int n = static_cast<int>(strand.rest.size());
    return 0.5f * ((i > 0 ? SegmentLength(strand, i - 1) : 0.0f) + (i + 1 < n ? SegmentLength(strand, i) : 0.0f));
}

inline CosseratRest CosseratRestOf(const Strand& strand, const RodSettings& s, const CosseratSettings& c)
{
    const int n = static_cast<int>(strand.rest.size());
    CosseratRest rest;
    rest.sigma.assign(static_cast<std::size_t>(n - 1), Float3{});
    rest.joint.assign(static_cast<std::size_t>(std::max(n - 2, 0)), HairQuatIdentity());
    const Float3 gravity{ 0.0f, -kRodBuildGravity * ForceScale(s), 0.0f };
    float held = 0.0f;
    Float3 moment{};
    for (int k = n - 2; k >= 1; --k) {
        held += CosseratMass(strand, k + 1);
        const float stretch = CosseratStretch(strand, k, s, c);
        rest.sigma[k] = HairCosseratRestSigma(gravity, held, stretch);
        moment = HairCosseratRestMoment(moment, RestDirection(strand, k), rest.sigma[k], stretch, SegmentLength(strand, k));
        rest.joint[k - 1] = HairCosseratRestJoint(moment, CosseratJoint(strand, k - 1, s));
        // The capped joint passes on what it holds, so the moment stays the one the joint behind must take.
        const HairQuat j = rest.joint[k - 1];
        moment = j.v * CosseratJoint(strand, k - 1, s);
    }
    return rest;
}

inline Float3 CosseratDirector(const Strand& strand, const CosseratRest& rest, int k)
{
    return HairQuatRotate(strand.frames[k], RestDirection(strand, k) - rest.sigma[k]);
}

// The strand's elastic energy per unit linear density (m^3/s^2): stretch and shear of every free segment, bend and twist
// of every joint, as the solver measures them (with its rest state).
inline double CosseratElasticEnergy(const Strand& strand, const RodSettings& s, const CosseratSettings& c)
{
    const int n = static_cast<int>(strand.x.size());
    const CosseratRest rest = CosseratRestOf(strand, s, c);
    double energy = 0.0;
    for (int k = 1; k + 1 < n; ++k) {
        const Float3 C = (strand.x[k + 1] - strand.x[k]) * (1.0f / SegmentLength(strand, k)) - CosseratDirector(strand, rest, k);
        energy += 0.5 * CosseratStretch(strand, k, s, c) * SegmentLength(strand, k) * Dot(C, C);
    }
    for (int k = 0; k + 2 < n; ++k) {
        const HairQuat r = HairQuatMul(HairQuatConjugate(strand.frames[k]), strand.frames[k + 1]);
        const HairQuat q0 = rest.joint[k];
        const float sign = HairCosseratQuatDot(r, q0) < 0.0f ? -1.0f : 1.0f;
        const Float3 dv = r.v - q0.v * sign;
        const float dw = r.w - q0.w * sign;
        energy += 0.5 * CosseratJoint(strand, k, s) * (Dot(dv, dv) + dw * dw);
    }
    return energy;
}

// One substep: kinematic root, integrate (as the rod's), the optional shape pull, then `iterations` sweeps of the
// position step (every free point's local Newton step on its inertia and its two segments' stretch and shear, then out
// of the colliders with Coulomb friction against the collider's material point) and the orientation step (every free
// segment's closed form), then `stretchPasses` collide-and-stretch passes and a last collision.
inline SubstepStats CosseratSubstep(Strand& strand, const RodSettings& s, const CosseratSettings& c, Float3 air)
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
    strand.lastVelocity.resize(static_cast<std::size_t>(n), Float3{});
    std::vector<Float3> guess(static_cast<std::size_t>(n));
    for (int j = 2; j < n; ++j) {
        Float3 step = strand.x[j] - strand.previous[j];
        const Float3 tangent = HairSfNormalize(strand.x[j] - strand.x[j - 1], strand.normal);
        const Float3 relative = air * h - step;
        const Float3 relativeAlong = tangent * Dot(relative, tangent);
        step = step + (relative - relativeAlong) * across + relativeAlong * along;
        // The sweeps start from where the point would go with its velocity and the share of gravity its own acceleration
        // along gravity showed over the last substep (Chen et al. 2024's adaptive start, the reference's startIterate): a
        // point at rest on its supports starts at rest.
        const Float3 velocity = step * (1.0f / h);
        const float gravitySquared = Dot(s.gravity, s.gravity);
        const float share = gravitySquared > 0.0f && c.adaptiveStart
            ? std::clamp(Dot(velocity - strand.lastVelocity[j], s.gravity) / (h * gravitySquared), 0.0f, 1.0f) : 1.0f;
        strand.lastVelocity[j] = velocity;
        strand.previous[j] = strand.x[j];
        // The tip load is a force (per unit linear density, rod-equivalent: its acceleration on a point of mass l).
        const Float3 tip = j == n - 1 ? s.tipLoad * (SegmentLength(strand, n - 2) / CosseratMass(strand, n - 1)) : Float3{};
        guess[j] = strand.x[j] + step + (s.gravity * share + tip) * (h * h);
        strand.x[j] = strand.x[j] + step + (s.gravity + tip) * (h * h);
    }
    for (int j = 2; j < n && s.shapeCompliance > 0.0f; ++j) {
        const float u = static_cast<float>(j) / static_cast<float>(n - 1);
        const float compliance = s.shapeCompliance * u * u / (h * h);
        const Float3 pull = (strand.rigid[j] - strand.x[j]) * (1.0f / (1.0f + compliance));
        strand.x[j] = strand.x[j] + pull;
        guess[j] = guess[j] + pull;
    }
    const std::vector<Float3> target = strand.x; // y: where inertia, gravity and the pull would take each point
    for (int j = 2; j < n; ++j) strand.x[j] = guess[j];
    const CosseratRest rest = CosseratRestOf(strand, s, c);
    strand.frames[0] = HairRodRootFrame(strand.root, RestDirection(strand, 0), HairSfNormalize(strand.x[1] - strand.x[0], strand.normal));
    const std::vector<Capsule> colliders = Colliders(s);
    const float inertia = 1.0f / (h * h);
    // A free point's step: its local Newton step on its inertia and its two segments' stretch and shear, then out of the
    // colliders. The local problem's Hessian is a multiple of the identity, so its minimizer outside a collider is the
    // projection of the free minimizer onto the surface; how far it moved is the normal force over the stiffness.
    const auto pointStep = [&](int i) {
        const float mass = CosseratMass(strand, i);
        Float3 force = (target[i] - strand.x[i]) * (mass * inertia);
        float stiffness = mass * inertia;
        {
            const int k = i - 1;
            const float k_ss = CosseratStretch(strand, k, s, c);
            force = force + HairCosseratStretchForce(strand.x[k], strand.x[i], CosseratDirector(strand, rest, k), SegmentLength(strand, k), k_ss, -1.0f);
            stiffness += k_ss / SegmentLength(strand, k);
        }
        if (i + 1 < n) {
            const int k = i;
            const float k_ss = CosseratStretch(strand, k, s, c);
            force = force + HairCosseratStretchForce(strand.x[i], strand.x[i + 1], CosseratDirector(strand, rest, k), SegmentLength(strand, k), k_ss, 1.0f);
            stiffness += k_ss / SegmentLength(strand, k);
        }
        Float3 x = strand.x[i] + force * (1.0f / stiffness);
        float reaction = 0.0f;
        Float3 contactNormal{};
        for (const Capsule& capsule : colliders) {
            Float3 nearest;
            const float gap = CapsuleGap(strand, capsule, x, s.margin, nearest);
            if (gap >= 0.0f) continue;
            const Float3 normal = HairSfNormalize(x - nearest, Float3{ 0.0f, 1.0f, 0.0f });
            x = x - normal * gap;
            reaction -= gap;
            if (Dot(contactNormal, contactNormal) == 0.0f) contactNormal = normal;
        }
        if (reaction > 0.0f) {
            const Float3 relative = x - strand.previous[i] - SurfaceStep(strand, x);
            x = x + HairRodFrictionMove(relative, contactNormal, reaction, s.staticFriction, s.kineticFriction);
            strand.reaction[i] = reaction;
        }
        strand.x[i] = x;
    };
    // A free segment's orientation, in closed form.
    const auto frameStep = [&](int k) {
        const float k_ss = CosseratStretch(strand, k, s, c);
        const Float3 v = (strand.x[k + 1] - strand.x[k]) * (-2.0f * k_ss);
        HairQuat b = HairCosseratBendPull(strand.frames[k - 1], rest.joint[k - 1], false, strand.frames[k], CosseratJoint(strand, k - 1, s));
        if (k + 2 < n) {
            const HairQuat ahead = HairCosseratBendPull(strand.frames[k + 1], rest.joint[k], true, strand.frames[k], CosseratJoint(strand, k, s));
            b = HairQuatMake(b.v + ahead.v, b.w + ahead.w);
        } else if (s.tipTorque != 0.0f) {
            // A test torque on the last frame about its director: the generalized force 2 (tau q) on the quaternion,
            // tau per unit linear density (rod-equivalent: its value on a point of mass l, times l).
            const Float3 axis = HairSfNormalize(strand.x[k + 1] - strand.x[k], strand.normal) * (s.tipTorque * SegmentLength(strand, k) * 2.0f);
            const HairQuat t = HairQuatMul(HairQuatMake(axis, 0.0f), strand.frames[k]);
            b = HairQuatMake(b.v + t.v, b.w + t.w);
        }
        strand.frames[k] = HairCosseratFrame(v, RestDirection(strand, k) - rest.sigma[k], b, strand.frames[k], c.exactSteps);
    };
    for (int iteration = 0; iteration < c.iterations; ++iteration) {
        const bool down = c.alternate && (iteration & 1) != 0;
        if (c.fused) {
            // One sweep: each point's step, then the orientation of the segment it closes (Gauss-Seidel over both).
            if (!down) {
                for (int i = 2; i < n; ++i) {
                    pointStep(i);
                    frameStep(i - 1);
                }
            } else {
                for (int i = n - 1; i >= 2; --i) {
                    pointStep(i);
                    if (i + 1 < n) frameStep(i);
                }
                frameStep(1);
            }
            continue;
        }
        for (int step = 2; step < n; ++step) pointStep(down ? n + 1 - step : step);
        for (int k = 1; k + 1 < n; ++k) frameStep(k);
    }    for (int pass = 0; pass < c.stretchPasses; ++pass) {
        Collide(strand, s, 0);
        StretchSolve(strand);
    }
    Collide(strand, s, 2);
    return stats;
}

} // namespace br::hair::rodcpu
