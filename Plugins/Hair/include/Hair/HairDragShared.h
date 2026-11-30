#ifndef BR_HAIR_DRAG_SHARED_H
#define BR_HAIR_DRAG_SHARED_H

// Physical aerodynamic drag on hair fibres (stage 4 M0; docs/hair.md, "Physical drag and media (M0)"), written once for
// C++ and HLSL like HairGridShared.h: the drag rate of a fibre moving through a fluid at a relative speed, across and
// along its axis, and the exact integration of a point's velocity relative to the fluid over a substep. The simulate pass
// (hairSimulate.hlsl, step 2r) and the CPU rod (HairRodCpu.h) both integrate with it; HairCoreTests checks it against
// the analytic values.
//
// A guide point stands for N fibres (GroomPhysicalMaterial::fibreCount) of radius r and density rho_h: its mass per length
// is N rho_h pi r^2 and, the fibres taken as independent cylinders in the flow (no shielding: that is stage 4 M1's), its
// drag per length is N times one fibre's. Drag per unit mass is therefore one fibre's, whatever N, the guide count or the
// simulation level: everything below is per unit mass of one fibre, with
//   viscousRate     = mu / lambda   (1/s), lambda = rho_h pi r^2 the fibre's mass per length,
//   reynoldsPerSpeed = rho_f d / mu (s/m), d = 2 r, so that Re = |w| * reynoldsPerSpeed.
//
// Across the fibre: force per length F = 1/2 rho_f d C_D(Re) |w| w = mu |w| (Re C_D / 2) w, from a cylinder's drag
// coefficient: Lamb's (1911) Oseen solution C_D = 8 pi / (Re (2.002 - ln Re)) up to Re = 0.5, White's (Viscous Fluid
// Flow) fit to the measured curve C_D = 1 + 10 Re^(-2/3) from Re = 2, and a blend in ln Re between them. In the form of
// the writeup's section 3.1, F = a w + b |w| w with a = mu * 4 pi / (2.002 - ln Re) (b = 0) in Lamb's range and
// a = 5 mu Re^(1/3), b = rho_f d / 2 in White's. Below Re = 1e-3 the rate is held at its value there (the 2-D Stokes
// paradox: the finite fibre's slender-body drag, 4 pi mu / (ln(2 L / d) + 0.5), is what it tends to, and for hair L / d of
// 10^3 to 10^4 gives the same 1.4 mu).
// Along the fibre: half the viscous (linear) part across at the along speed's Reynolds number, and no form drag: the
// slender-body ratio (Gray and Hancock 1955) and the cross-flow (independence) principle.

#ifdef __cplusplus
#include <algorithm>
#include <cmath>

#ifndef HAIR_SHARED_INLINE
#define HAIR_SHARED_INLINE inline
#endif
#define HAIR_DRAG_LOG(x) std::log(x)
#define HAIR_DRAG_EXP(x) std::exp(x)
#define HAIR_DRAG_SQRT(x) std::sqrt(x)
#define HAIR_DRAG_POW(x, y) std::pow(x, y)
#define HAIR_DRAG_MAX(x, y) (std::max)(x, y)
#define HAIR_DRAG_MIN(x, y) (std::min)(x, y)
#define HAIR_DRAG_SATURATE(x) std::clamp(x, 0.0f, 1.0f)

namespace br::hair {
#else
#ifndef HAIR_SHARED_INLINE
#define HAIR_SHARED_INLINE
#endif
#define HAIR_DRAG_LOG(x) log(x)
#define HAIR_DRAG_EXP(x) exp(x)
#define HAIR_DRAG_SQRT(x) sqrt(x)
#define HAIR_DRAG_POW(x, y) pow(x, y)
#define HAIR_DRAG_MAX(x, y) max(x, y)
#define HAIR_DRAG_MIN(x, y) min(x, y)
#define HAIR_DRAG_SATURATE(x) saturate(x)
#endif

#define HAIR_DRAG_REYNOLDS_FLOOR 1.0e-3f
#define HAIR_DRAG_LAMB_ABOVE 0.5f  // the blend from Lamb's to White's starts here
#define HAIR_DRAG_WHITE_BELOW 2.0f // and ends here

// Lamb's F / (mu w): 4 pi / (2.002 - ln Re).
HAIR_SHARED_INLINE float HairDragLamb(float reynolds)
{
    return 12.566371f / (2.002f - HAIR_DRAG_LOG(reynolds));
}

// The blend's weight on White's: 0 at HAIR_DRAG_LAMB_ABOVE and below, 1 at HAIR_DRAG_WHITE_BELOW and above, smooth in ln Re.
HAIR_SHARED_INLINE float HairDragWhiteShare(float reynolds)
{
    const float t = HAIR_DRAG_SATURATE((HAIR_DRAG_LOG(reynolds) - HAIR_DRAG_LOG(HAIR_DRAG_LAMB_ABOVE)) /
        (HAIR_DRAG_LOG(HAIR_DRAG_WHITE_BELOW) - HAIR_DRAG_LOG(HAIR_DRAG_LAMB_ABOVE)));
    return t * t * (3.0f - 2.0f * t);
}

// The viscous (linear) part of F / (mu w) across: Lamb's, or 5 Re^(1/3) in White's range.
HAIR_SHARED_INLINE float HairDragLinearFactor(float reynolds)
{
    const float re = HAIR_DRAG_MAX(reynolds, HAIR_DRAG_REYNOLDS_FLOOR);
    const float share = HairDragWhiteShare(re);
    // (Lamb's is taken at most at HAIR_DRAG_WHITE_BELOW, where its share is 0: past Re 7.4 it is not finite.)
    const float lamb = HairDragLamb(HAIR_DRAG_MIN(re, HAIR_DRAG_WHITE_BELOW));
    return lamb * (1.0f - share) + 5.0f * HAIR_DRAG_POW(re, 1.0f / 3.0f) * share;
}

// The whole of F / (mu w) across, Re C_D / 2: the linear part and, in White's range, the quadratic Re / 2.
HAIR_SHARED_INLINE float HairDragCrossFactor(float reynolds)
{
    const float re = HAIR_DRAG_MAX(reynolds, HAIR_DRAG_REYNOLDS_FLOOR);
    return HairDragLinearFactor(re) + 0.5f * re * HairDragWhiteShare(re);
}

// Stage 4 M3 (docs/hair.md, "Anisotropic porous coupling (M3)"): fibres among other fibres. In an array of fibres at volume
// fraction phi, each fibre's disturbance is screened by its neighbours within about their spacing, so a fibre's viscous drag is
// larger than an isolated one's (Lamb's screens at the Oseen length instead). Stylianopoulos et al. (2008, "Permeability
// calculations in three-dimensional isotropic and oriented fiber networks", Phys. Fluids 20, 123601; their eqs. 8-10 and 12)
// found that the network's drag tensor D = (1/V) sum R^T C R, with C the periodic square array's drag coefficients per length
// (Drummond and Tahir 1984; Sangani and Acrivos 1982), predicts their computed permeability of isotropic and oriented fibre
// networks over 0.3 to 15% (an isolated fibre's drag overpredicts it 2 to 8 times):
//   along:  F / (mu U) = 4 pi / (-ln phi - 1.476 + 2 phi - 0.5 phi^2),
//   across: F / (mu U) = 8 pi / (-ln phi - 1.476 + 2 phi - 1.774 phi^2 + 4.078 phi^3).
// These are Stokes-flow (Darcy) values. The linear part of a fibre's drag is the larger of them and M0's linear part at the
// Reynolds number (the screening length is the shorter of the spacing and the Oseen length), and the form drag of White's
// range (Forchheimer's quadratic term) is added across as in M0. At phi -> 0 this is M0's law exactly.
#define HAIR_DRAG_ARRAY_FRACTION_MIN 1.0e-6f
#define HAIR_DRAG_ARRAY_FRACTION_MAX 0.3f // the square array's expansions hold to about a third (transverse)

HAIR_SHARED_INLINE float HairDragArrayAlong(float fraction)
{
    if (!(fraction > HAIR_DRAG_ARRAY_FRACTION_MIN)) return 0.0f;
    const float p = HAIR_DRAG_MIN(fraction, HAIR_DRAG_ARRAY_FRACTION_MAX);
    return 12.566371f / (-HAIR_DRAG_LOG(p) - 1.476f + p * (2.0f - 0.5f * p));
}
HAIR_SHARED_INLINE float HairDragArrayAcross(float fraction)
{
    if (!(fraction > HAIR_DRAG_ARRAY_FRACTION_MIN)) return 0.0f;
    const float p = HAIR_DRAG_MIN(fraction, HAIR_DRAG_ARRAY_FRACTION_MAX);
    return 25.132741f / (-HAIR_DRAG_LOG(p) - 1.476f + p * (2.0f + p * (-1.774f + 4.078f * p)));
}

// The drag rates (1/s, per unit mass) across and along a fibre at a relative speed among fibres whose array factors
// (HairDragArrayAcross / Along of the volume fraction) are `arrayAcross` and `arrayAlong`; with both 0, M0's rates.
HAIR_SHARED_INLINE float HairDragRateAcrossIn(float speed, float viscousRate, float reynoldsPerSpeed, float arrayAcross)
{
    const float re = HAIR_DRAG_MAX(speed * reynoldsPerSpeed, HAIR_DRAG_REYNOLDS_FLOOR);
    return viscousRate * (HAIR_DRAG_MAX(HairDragLinearFactor(re), arrayAcross) + 0.5f * re * HairDragWhiteShare(re));
}
HAIR_SHARED_INLINE float HairDragRateAlongIn(float speed, float viscousRate, float reynoldsPerSpeed, float arrayAlong)
{
    return viscousRate * HAIR_DRAG_MAX(0.5f * HairDragLinearFactor(speed * reynoldsPerSpeed), arrayAlong);
}

// The drag rates (1/s, per unit mass) at a relative speed across and along the fibre.
HAIR_SHARED_INLINE float HairDragRateAcross(float speed, float viscousRate, float reynoldsPerSpeed)
{
    return viscousRate * HairDragCrossFactor(speed * reynoldsPerSpeed);
}
HAIR_SHARED_INLINE float HairDragRateAlong(float speed, float viscousRate, float reynoldsPerSpeed)
{
    return 0.5f * viscousRate * HairDragLinearFactor(speed * reynoldsPerSpeed);
}

// (1 - e^-x) / x, exact to float precision near 0.
HAIR_SHARED_INLINE float HairDragShare(float x)
{
    return x < 1.0e-3f ? 1.0f - 0.5f * x + x * x * (1.0f / 6.0f) : (1.0f - HAIR_DRAG_EXP(-x)) / x;
}

// One component of the velocity relative to the fluid after `seconds` under a constant acceleration `acceleration` (the
// buoyant weight's) and the drag rate `rate` held over the substep: the exact solution of dw/dt = acceleration - rate w,
// w (e^-kh) + acceleration h (1 - e^-kh) / kh. It never overshoots the terminal velocity acceleration / rate whatever the
// substep, so drag of any strength is stable; with the rate taken at the substep's start speed, a point falling at its
// terminal velocity stays exactly there.
HAIR_SHARED_INLINE float HairDragRelaxFactor(float rate, float seconds)
{
    return HAIR_DRAG_EXP(-rate * seconds);
}
HAIR_SHARED_INLINE float HairDragDriveFactor(float rate, float seconds)
{
    return seconds * HairDragShare(rate * seconds);
}

// Stage 4 M1 (docs/hair.md, "Volumetric wind and shielding (M1)"): the drag in the solve's mass. Backward Euler with the
// drag C (per unit mass, the rate k) in the step: M (x - y) / h^2 = F(x) - C (v - u) is (M + h C) (x - y~) / h^2 = F(x), y~
// the drag-relaxed target (HairDragRelaxedStep), so every constraint correction sees the point's inverse mass as
// 1 / (1 + a + h k), a the added mass ratio: what this returns, from the rate across at the substep's start speed (one weight
// a point: the solve's rows act mostly across the strand, and the stretch rows are stiff, so their split goes by the
// weights' ratios). An overdamped strand then creeps toward its shape at the rate 1 / (c k), whatever the substep.
HAIR_SHARED_INLINE float HairDragSolveWeight(float rateAcross, float addedMass, float seconds)
{
    return 1.0f / (1.0f + addedMass + rateAcross * seconds);
}

// Stage 4 M1: the air's speed after it has gone `distance` metres through fibres, from `speed` (m/s, relative to the hair).
// A one-dimensional momentum balance of the air through the fibres, rho_f U dU/ds = -L mu F(Re) U with F the fibres' cross
// factor (HairDragCrossFactor: the same drag the fibres feel, so the air loses what the fibres take) and L the fibre length a
// cubic metre holds: dU/ds = -L nu F(Re(U)), nu = mu / rho_f. In optical-depth form, dU/ds = -sigma U with
// sigma = L (d / 2) C_D(Re): the fibres' frontal area a cubic metre (L d) times half their drag coefficient, which falls from
// Lamb's viscous range to White's form drag as the air speeds up. `sink` is L nu (1/s). The step is taken in two halves, each
// exactly for the loss linearized about the half's start speed, dU/ds = -(A + B U) (a secant for B): in the viscous range the
// loss is nearly constant and the air stops within a finite depth, in the form-drag range it goes with U; holding the rate
// sigma instead (an exponential) was 77% off within a 2 cm step (HairDragTests.cpp), this 6%.
HAIR_SHARED_INLINE float HairAirAttenuated(float speed, float sink, float reynoldsPerSpeed, float distance)
{
    if (!(sink > 0.0f)) return speed;
    float u = speed;
    for (int part = 0; part < 2 && u > 0.0f; ++part) {
        const float h = 0.5f * distance;
        const float e = 1.0e-3f * u + 1.0e-6f;
        const float f0 = sink * HairDragCrossFactor(u * reynoldsPerSpeed);
        const float b = (sink * HairDragCrossFactor((u + e) * reynoldsPerSpeed) - f0) / e;
        const float a = f0 - b * u;
        u = HAIR_DRAG_MAX(u * HAIR_DRAG_EXP(-b * h) - a * h * HairDragShare(b * h), 0.0f);
    }
    return HAIR_DRAG_MAX(u, 0.0f);
}

// Stage 4 M1: the one speed at which the fibres of a cell, all at it, would take from the air what it loses crossing them, from
// `entering` (m/s) over `distance` with the cell's `sink`: the fibres' drag over the path is the air's momentum flux lost,
// L d D(U_eff) = rho (U_in^2 - U_out^2) / 2, D the drag per length, so sink F(Re(U_eff)) U_eff = (U_in^2 - U_out^2) / (2 d). The
// path's mean speed would undercount it where the drag is quadratic (the mean of U^2 is not the square of the mean). Solved by
// fixed-point steps in the geometric mean, U = sqrt(U target / (sink F(U))), which converge where F grows slower than U^3.
HAIR_SHARED_INLINE float HairAirCellSpeed(float entering, float sink, float reynoldsPerSpeed, float distance)
{
    if (!(sink > 0.0f) || !(entering > 0.0f) || !(distance > 0.0f)) return entering;
    const float leaving = HairAirAttenuated(entering, sink, reynoldsPerSpeed, distance);
    const float target = (entering * entering - leaving * leaving) / (2.0f * distance * sink); // F(U_eff) U_eff
    float u = 0.5f * (entering + leaving);
    for (int k = 0; k < 8; ++k) {
        u = HAIR_DRAG_SQRT(u * target / HairDragCrossFactor(u * reynoldsPerSpeed));
    }
    return HAIR_DRAG_MIN(u, entering);
}

#ifdef __cplusplus
} // namespace br::hair
#endif

#endif
