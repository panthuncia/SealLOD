#pragma once

// The GGX and Fresnel pieces SlabKinds.cpp and SlabSurface.cpp share, as slabClosureEval.hlsli and slabTables.hlsli write them.

#include <algorithm>
#include <cmath>

#include "SlabCore/SlabMath.h"
#include "SlabCore/SlabReference.h"
#include "SlabCore/SlabTables.h"

namespace slab::detail {

	inline double Luminance(Vec3 c) { return 0.2126 * c.x + 0.7152 * c.y + 0.0722 * c.z; }

	inline double Alpha(const SlabTables& t, double roughness) {
		const double r = std::clamp(roughness, t.minRoughness, 1.0);
		return r * r;
	}

	// slabClosureEval.hlsli SlabGgxD: the h.xy form, exact near the mirror direction.
	inline double GgxDLocal(double alpha, Vec3 h) {
		if (h.z <= 0.0) return 0.0;
		const double a2 = alpha * alpha;
		const double d = h.x * h.x + h.y * h.y + h.z * h.z * a2;
		return a2 / (kPi * d * d);
	}

	inline double Lambda(double alpha, double cosTheta) {
		const double c2 = (std::max)(cosTheta * cosTheta, 1.0e-12);
		const double tan2 = (std::max)(1.0 - c2, 0.0) / c2;
		return 0.5 * (-1.0 + std::sqrt(1.0 + alpha * alpha * tan2));
	}

	inline Vec3 Schlick(Vec3 f0, Vec3 f90, double cosTheta) {
		const double m = 1.0 - std::clamp(cosTheta, 0.0, 1.0);
		const double m5 = m * m * m * m * m;
		return f0 + (f90 - f0) * m5;
	}

	inline Vec3 Compensation(Vec3 f0, const GgxAlbedoTerms& terms) {
		const double ess = (std::max)(terms.a + terms.b, 1.0e-6);
		return Splat(1.0) + f0 * ((1.0 - ess) / ess);
	}

	inline Vec3 SpecularAlbedo(Vec3 f0, Vec3 f90, const GgxAlbedoTerms& terms) {
		return Compensation(f0, terms) * (f0 * terms.a + f90 * terms.b);
	}

	inline double FonAverage(double sigma) {
		const double a = 1.0 / (1.0 + (0.5 - 2.0 / (3.0 * kPi)) * sigma);
		const double b = 2.0 / 3.0 - 28.0 / (15.0 * kPi);
		return a * (1.0 + b * sigma);
	}

	// slabSurface.hlsli SlabF0ToIorCapped.
	inline double IorCapped(double f0) {
		const double s = std::sqrt(std::clamp(f0, 0.0, 0.998));
		return (1.0 + s) / (1.0 - s);
	}

	inline Vec3 PowVec(Vec3 a, double e) { return { std::pow(a.x, e), std::pow(a.y, e), std::pow(a.z, e) }; }

} // namespace slab::detail
