#ifndef BR_HAIR_AIR_SHARED_H
#define BR_HAIR_AIR_SHARED_H

// The arithmetic of the local air field (stage 4 M2; docs/hair.md, "Local airflow (M2)"), written once for C++ and HLSL like
// HairGridShared.h: the momentum exchange between a cell's air and the hair in it, and the staggered grid's geometry. The air
// passes (hairAir.hlsl) and the simulate pass's gather (hairAir.hlsli) use it; HairCoreTests checks the exchange.
//
// The field lives in the collective grid's cells (HairGridShared.h, channels HAIR_GRID_FLUID): a staggered (MAC) grid, each
// cell holding the velocity's x, y and z components on its lower x, y and z faces. The outermost layer of cells is the far
// field: its faces hold the free air (hair.sim's wind or the ProceduralWind field) and its pressure is 0, so air comes in and
// goes out freely across the grid's sides. The cells inside are solved.

#include "Hair/HairVolumeShared.h" // HAIR_SHARED_INLINE

#ifdef __cplusplus
namespace br::hair {
#endif

// The exchange with the hair in a cell over a step (the writeup's section 4.2), as the share of the air's velocity relative to
// the hair that the air loses: with the drag per unit hair mass `rate` (1/s, a fibre's across at the relative speed: the hair's
// drag k is its mass times this), the step `seconds` and the hair's mass over the air's `massRatio` (m_h / m_f),
//   J = dt k (u - v) / (1 + dt k (1/m_f + 1/m_h)),  u' = u - J / m_f,  v' = v + J / m_h,
// so u' = u - s (u - v) with s = r a / (1 + a (1 + r)), a = dt rate, r = m_h / m_f. Implicit (backward Euler in the relative
// velocity: J = dt k (u' - v')), so stable for any k, and momentum-conserving: m_f (u - u') = m_h (v' - v). With much hair in
// the cell (r a >> 1) both go to the mass-weighted mean, (m_f u + m_h v) / (m_f + m_h): the air moves with the hair.
HAIR_SHARED_INLINE float HairAirExchangeShare(float rateSeconds, float massRatio)
{
    return massRatio * rateSeconds / (1.0f + rateSeconds * (1.0f + massRatio));
}

// The hair's side of the same step: v' = v + h (u - v), h = a / (1 + a (1 + r)) (= s / r).
HAIR_SHARED_INLINE float HairAirExchangeHairShare(float rateSeconds, float massRatio)
{
    return rateSeconds / (1.0f + rateSeconds * (1.0f + massRatio));
}

// Stage 4 M3 (docs/hair.md, "Anisotropic porous coupling (M3)"): the anisotropic exchange. A symmetric 3x3 tensor (xx, yy, zz,
// xy, xz, yz), as the grid's orientation channels hold Q.
struct HairSym3
{
    float xx;
    float yy;
    float zz;
    float xy;
    float xz;
    float yz;
};

HAIR_SHARED_INLINE HairSym3 HairSym3Make(float xx, float yy, float zz, float xy, float xz, float yz)
{
    HairSym3 m;
    m.xx = xx;
    m.yy = yy;
    m.zz = zz;
    m.xy = xy;
    m.xz = xz;
    m.yz = yz;
    return m;
}

// Row `axis` of m times (x, y, z).
HAIR_SHARED_INLINE float HairSym3Row(HairSym3 m, unsigned int axis, float x, float y, float z)
{
    return axis == 0u ? m.xx * x + m.xy * y + m.xz * z : (axis == 1u ? m.xy * x + m.yy * y + m.yz * z : m.xz * x + m.yz * y + m.zz * z);
}

// The inverse of a symmetric positive definite m (its adjugate over its determinant).
HAIR_SHARED_INLINE HairSym3 HairSym3Inverse(HairSym3 m)
{
    const float cxx = m.yy * m.zz - m.yz * m.yz;
    const float cxy = m.xz * m.yz - m.xy * m.zz;
    const float cxz = m.xy * m.yz - m.xz * m.yy;
    const float det = m.xx * cxx + m.xy * cxy + m.xz * cxz;
    const float inv = det != 0.0f ? 1.0f / det : 0.0f;
    return HairSym3Make(cxx * inv, (m.xx * m.zz - m.xz * m.xz) * inv, (m.xx * m.yy - m.xy * m.xy) * inv, cxy * inv, cxz * inv,
        (m.xy * m.xz - m.xx * m.yz) * inv);
}

// a b for two symmetric tensors that commute (functions of the same tensor), so that the product is symmetric: its
// symmetric part.
HAIR_SHARED_INLINE HairSym3 HairSym3Product(HairSym3 a, HairSym3 b)
{
    return HairSym3Make(a.xx * b.xx + a.xy * b.xy + a.xz * b.xz, a.xy * b.xy + a.yy * b.yy + a.yz * b.yz, a.xz * b.xz + a.yz * b.yz + a.zz * b.zz,
        0.5f * ((a.xx * b.xy + a.xy * b.yy + a.xz * b.yz) + (a.xy * b.xx + a.yy * b.xy + a.yz * b.xz)),
        0.5f * ((a.xx * b.xz + a.xy * b.yz + a.xz * b.zz) + (a.xz * b.xx + a.yz * b.xy + a.zz * b.xz)),
        0.5f * ((a.xy * b.xz + a.yy * b.yz + a.yz * b.zz) + (a.xz * b.xy + a.yz * b.yy + a.zz * b.yz)));
}

// The orientation tensor Q from the grid's sums V t t^T: over its trace (sum V |t|^2 = sum V), so trace 1 whatever the sums'
// rounding; isotropic (I / 3) without any.
HAIR_SHARED_INLINE HairSym3 HairAirOrientation(float xx, float yy, float zz, float xy, float xz, float yz)
{
    const float trace = xx + yy + zz;
    if (!(trace > 0.0f)) return HairSym3Make(1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f, 0.0f, 0.0f, 0.0f);
    const float inv = 1.0f / trace;
    return HairSym3Make(xx * inv, yy * inv, zz * inv, xy * inv, xz * inv, yz * inv);
}

// The tensor V t t^T of fibres per unit volume about a guide point of direction t (unit) whose fibres' alignment with it is a
// (GuideFibreAlignments: <cos^2>): a t t^T + (1 - a) / 2 (I - t t^T), the fibres spread evenly round t. Trace 1.
HAIR_SHARED_INLINE HairSym3 HairAirFibreTensor(float tx, float ty, float tz, float alignment)
{
    const float p = 0.5f * (1.0f - alignment);
    const float s = alignment - p;
    return HairSym3Make(p + s * tx * tx, p + s * ty * ty, p + s * tz * tz, s * tx * ty, s * tx * tz, s * ty * tz);
}

// The writeup's resistance tensor per unit hair mass over a step: dt (k_across (I - Q) + k_along Q), k the drag rates (1/s).
// It is the volume mean of every fibre's own dt (k_across (I - t t^T) + k_along t t^T): what the fibres of the cell take, summed.
HAIR_SHARED_INLINE HairSym3 HairAirDragTensor(HairSym3 q, float rateAcrossSeconds, float rateAlongSeconds)
{
    const float d = rateAlongSeconds - rateAcrossSeconds;
    return HairSym3Make(rateAcrossSeconds + d * q.xx, rateAcrossSeconds + d * q.yy, rateAcrossSeconds + d * q.zz, d * q.xy, d * q.xz, d * q.yz);
}

// The anisotropic exchange over a step, HairAirExchangeShare's form with the tensor A = dt D in place of a = dt rate: the
// implicit step J = m_h A (w - J (1/m_f + 1/m_h)) (backward Euler in the relative velocity w = u - v) solves to
//   J / m_f = S w,  S = r A (I + (1 + r) A)^-1,   and the hair's v' = v + H w,  H = A (I + (1 + r) A)^-1 (= S / r).
// A and (I + (1 + r) A)^-1 are functions of the same tensor and commute, so S is symmetric; along each of Q's principal
// directions it is the scalar share with that direction's rate. Stable for any rates, and momentum-conserving.
HAIR_SHARED_INLINE HairSym3 HairAirExchangeHairTensor(HairSym3 a, float massRatio)
{
    const float c = 1.0f + massRatio;
    const HairSym3 m = HairSym3Make(1.0f + c * a.xx, 1.0f + c * a.yy, 1.0f + c * a.zz, c * a.xy, c * a.xz, c * a.yz);
    return HairSym3Product(a, HairSym3Inverse(m));
}
HAIR_SHARED_INLINE HairSym3 HairAirExchangeTensor(HairSym3 a, float massRatio)
{
    const HairSym3 h = HairAirExchangeHairTensor(a, massRatio);
    return HairSym3Make(massRatio * h.xx, massRatio * h.yy, massRatio * h.zz, massRatio * h.xy, massRatio * h.xz, massRatio * h.yz);
}

// Whether a cell (x, y, z) is in the far-field layer: on any side of the grid.
HAIR_SHARED_INLINE bool HairAirFarCell(int x, int y, int z, int resolution)
{
    return x <= 0 || y <= 0 || z <= 0 || x >= resolution - 1 || y >= resolution - 1 || z >= resolution - 1;
}

// Whether the lower face along `axis` of cell (x, y, z) holds the free air: on the grid's lower side (no cell below it), or
// between two far-field cells. Every other face is solved (advected, exchanged, projected).
HAIR_SHARED_INLINE bool HairAirFarFace(int x, int y, int z, uint axis, int resolution)
{
    const int below = axis == 0u ? x - 1 : (axis == 1u ? y - 1 : z - 1);
    if (below < 0) return true;
    const int bx = axis == 0u ? x - 1 : x;
    const int by = axis == 1u ? y - 1 : y;
    const int bz = axis == 2u ? z - 1 : z;
    return HairAirFarCell(x, y, z, resolution) && HairAirFarCell(bx, by, bz, resolution);
}

#ifdef __cplusplus
} // namespace br::hair
#endif

#endif // BR_HAIR_AIR_SHARED_H
