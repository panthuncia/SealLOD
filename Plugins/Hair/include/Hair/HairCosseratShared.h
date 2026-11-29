#ifndef BR_HAIR_COSSERAT_SHARED_H
#define BR_HAIR_COSSERAT_SHARED_H

// The `cosserat` solver's arithmetic, written once for C++ and HLSL like HairRodShared.h (whose quaternions and
// spellings it uses): hairCosserat.hlsli and HairCoreTests' CPU version (tests/HairCosseratCpu.h) run this same text.
//
// Stable Cosserat Rods (Hsu, Wang, Wu and Yuksel, SIGGRAPH 2025). The closed-form orientation update
// (HairCosseratFrame) and the per-vertex position step (HairCosseratStretchTerm) are derived from the authors' CPU
// reference, https://github.com/jerry060599/StableCosseratRods (KittenEngine/Cosserat/sim/lambda.cpp, vbd.cpp), which
// is under the MIT licence:
//
//   Copyright 2025 Jerry Hsu
//   Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated
//   documentation files (the "Software"), to deal in the Software without restriction, including without limitation the
//   rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit
//   persons to whom the Software is furnished to do so, subject to the following conditions: The above copyright notice
//   and this permission notice shall be included in all copies or substantial portions of the Software.
//   THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE
//   WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
//   COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR
//   OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// The model (docs/hair.md, "The Cosserat solver"). Points x_i, and a unit quaternion q_k per segment k (points k and
// k+1), kept as the rod solver's frames are (Hair.GuideFrames): groom rest space -> world. Segment k's director is
// q_k e_k q_k^-1 with e_k its groom-space rest direction (the paper's d3; its e3 is our e_k), so at the groomed shape
// every q_k is the root's rotation and the rest Darboux quaternion conj(q_k) q_{k+1} of every joint is the identity: the
// groom's curvature is in the e_k. Every quantity is per unit linear density rho A of the guide (the guide's own, N
// fibres):
// - mass: 0.5 l of each segment at either end (lumped, the paper's);
// - stretch and shear: E_ss = k_ss / 2 |(x_{k+1} - x_k) / l_k - q_k e_k q_k^-1|^2, k_ss = k~_ss l_k;
// - bend and twist: E_bt = k_bt / 2 |conj(q_k) q_{k+1} - phi q0_k|^2 (all four components; phi the sign of the closer of
//   +-q0), k_bt = 4 k~_bt / l_joint, l_joint the mean of the joint's two segments. For a small turn theta this is
//   k~_bt theta^2 / (2 l_joint), Bergou's discrete bend energy, so k~_bt = EI / (rho A) for bend; twist takes the same
//   scalar (the paper's model has one), so GJ = EI here, not the material's 2 G / E times it.
// - k~_bt = 1e-8 / rod_bend_compliance (the rod's compliance at 1 cm is rho A (1 cm)^4 / EI); k~_ss is not the
//   material's EA (with it the bend could not move the points in a few iterations: the orientation step's reach is
//   about k_bt / (k_ss l^2)), but HairCosseratStretchStiffness's multiple of the bend's at the segment's own length.
//
// The sag-free rest state (HairCosseratRestTension, HairCosseratRestBend): the stretch energy's director is e_k -
// sigma_k, sigma_k = T_k / k~_ss with T_k the weight the segment holds up (build gravity along the groom's -Y), so that
// at the groomed shape each point's stretch forces carry its weight; and each joint's rest quaternion q0_k is turned so
// that each frame's torques balance (the shear of the prestressed directors against the bend). Both walk from the tip.

#include "Hair/HairRodShared.h"

#ifdef __cplusplus
namespace br::hair {
#endif

// Rest prestress caps (as the rod's HAIR_ROD_MAX_REST_SHIFT and HAIR_ROD_MAX_REST_TWIST): a director moved by more than
// this share of its length, or a joint's rest quaternion turned by more than this many radians, is held there.
#define HAIR_COSSERAT_MAX_REST_SIGMA 0.25f
#define HAIR_COSSERAT_MAX_REST_TURN 0.25f

// The stretch and shear stiffness k~_ss of a segment of length `segmentLength` (per unit linear density, m^2/s^2):
// `ratio` times 4 k~_bt / l^2, so the orientation step moves a frame by about ratio / (1 + ratio) of the way between
// what its segment and what its bend asks for, at any resolution.
HAIR_SHARED_INLINE float HairCosseratStretchStiffness(float bendStiffness, float ratio, float segmentLength)
{
    return ratio * 4.0f * bendStiffness / HAIR_SF_MAX(segmentLength * segmentLength, 1.0e-12f);
}

// A joint's k_bt from k~_bt and its two segments' lengths.
HAIR_SHARED_INLINE float HairCosseratJointStiffness(float bendStiffness, float lengthBefore, float lengthAfter)
{
    return 8.0f * bendStiffness / HAIR_SF_MAX(lengthBefore + lengthAfter, 1.0e-12f);
}

HAIR_SHARED_INLINE float HairCosseratQuatDot(HairQuat a, HairQuat b)
{
    return HAIR_SF_DOT(a.v, b.v) + a.w * b.w;
}

// One joint's pull on the frame being solved: k_bt phi (other q0) for the joint behind the frame (other = q_{k-1}, rest
// q0_{k-1}) and k_bt phi (other conj(q0)) for the one ahead of it (other = q_{k+1}, rest q0_k). `frame` is the frame's
// current value, which picks phi.
HAIR_SHARED_INLINE HairQuat HairCosseratBendPull(HairQuat other, HairQuat rest, bool ahead, HairQuat frame, float jointStiffness)
{
    const HairQuat target = HairQuatMul(other, HairQuatMake(rest.v * (ahead ? -1.0f : 1.0f), rest.w));
    const float phi = HairCosseratQuatDot(frame, target) < 0.0f ? -1.0f : 1.0f;
    return HairQuatMake(target.v * (jointStiffness * phi), target.w * (jointStiffness * phi));
}

// The closed-form quasistatic orientation of a segment (the paper's eq. 18 with lambda = |v| |e| + |b|, eq. 22; lambda.cpp):
// q = normalize(v b e + lambda b), v = -2 k_ss / l (x_{k+1} - x_k), e the director in groom space (e_k - sigma_k, not
// unit with a rest prestress: lambda's |v| is then |v| |e|), b the sum of the joints' pulls (HairCosseratBendPull).
// `exactSteps` > 0 refines lambda by the paper's fixed point (eq. 25, lambda = sqrt(|v b e + lambda b| + |v e|^2)) that
// many times, from the approximation: the traditional Cosserat rod instead of the paper's approximate material.
HAIR_SHARED_INLINE HairQuat HairCosseratFrame(float3 v, float3 e, HairQuat b, HairQuat fallback, int exactSteps)
{
    const float vSize = HAIR_SF_SQRT(HAIR_SF_DOT(v, v) * HAIR_SF_DOT(e, e));
    const float bSize = HAIR_SF_SQRT(HairCosseratQuatDot(b, b));
    if (bSize < 1.0e-20f) {
        return fallback;
    }
    const HairQuat vbe = HairQuatMul(HairQuatMul(HairQuatMake(v, 0.0f), b), HairQuatMake(e, 0.0f));
    float lambda = vSize + bSize;
    for (int step = 0; step < exactSteps; ++step) {
        const HairQuat q = HairQuatMake(vbe.v + b.v * lambda, vbe.w + b.w * lambda);
        lambda = HAIR_SF_SQRT(HAIR_SF_SQRT(HairCosseratQuatDot(q, q)) + vSize * vSize);
    }
    return HairQuatNormalize(HairQuatMake(vbe.v + b.v * lambda, vbe.w + b.w * lambda));
}

// A segment's stretch and shear term at one of its two points (vbd.cpp): C = (x_to - x_from) / l - d, d the director in
// the world (q e q^-1). The point's force is `sign` k~_ss C (sign +1 at `from`, -1 at `to`) and its stiffness k~_ss / l.
HAIR_SHARED_INLINE float3 HairCosseratStretchForce(float3 from, float3 to, float3 director, float segmentLength, float stretchStiffness,
    float sign)
{
    return ((to - from) * (1.0f / segmentLength) - director) * (stretchStiffness * sign);
}

// The sag-free rest state, from the tip. `heldMass` is the mass (per unit linear density, a length) of every point past
// the segment, `gravity` the build gravity in the groom's space (along its -Y, times gravity's magnitude over
// kRodBuildGravity): the tension T_k = gravity * heldMass the segment's stretch force must carry, and its director's
// prestress sigma_k = T_k / k~_ss, capped.
HAIR_SHARED_INLINE float3 HairCosseratRestSigma(float3 gravity, float heldMass, float stretchStiffness)
{
    const float3 sigma = gravity * (heldMass / HAIR_SF_MAX(stretchStiffness, 1.0e-20f));
    const float size = HAIR_SF_SQRT(HAIR_SF_DOT(sigma, sigma));
    return size > HAIR_COSSERAT_MAX_REST_SIGMA ? sigma * (HAIR_COSSERAT_MAX_REST_SIGMA / size) : sigma;
}

// The moment the frames' torque balance passes on from the tip: with every frame at the identity (groom space) a frame's
// torque is the vector part of v e + b (v e e's vector part is 2 k~_ss l (e x sigma) for the prestressed director), so
// k_bt,k-1 a_{k-1} = k_bt,k a_k - 2 k~_ss,k l_k (e_k x sigma_k), a_k the vector part of joint k's rest quaternion. This
// returns the right side's update: `moment` (k_bt,k a_k, 0 past the last joint) less the segment's shear torque.
HAIR_SHARED_INLINE float3 HairCosseratRestMoment(float3 moment, float3 restDirection, float3 sigma, float stretchStiffness, float segmentLength)
{
    return moment - HAIR_SF_CROSS(restDirection, sigma) * (2.0f * stretchStiffness * segmentLength);
}

// A joint's rest quaternion from its moment k_bt a: the vector part a, capped at HAIR_COSSERAT_MAX_REST_TURN.
HAIR_SHARED_INLINE HairQuat HairCosseratRestJoint(float3 moment, float jointStiffness)
{
    float3 a = moment * (1.0f / HAIR_SF_MAX(jointStiffness, 1.0e-20f));
    const float size = HAIR_SF_SQRT(HAIR_SF_DOT(a, a));
    const float limit = HAIR_ROD_SIN(0.5f * HAIR_COSSERAT_MAX_REST_TURN);
    if (size > limit) {
        a = a * (limit / size);
    }
    return HairQuatMake(a, HAIR_SF_SQRT(HAIR_SF_MAX(1.0f - HAIR_SF_DOT(a, a), 0.0f)));
}

#ifdef __cplusplus
} // namespace br::hair
#endif

#endif // BR_HAIR_COSSERAT_SHARED_H
