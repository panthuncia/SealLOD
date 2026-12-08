#pragma once

// Double-precision vector helpers for the slab CPU reference. Directions are in a local shading frame with the shading
// normal on +z unless a function says otherwise.

#include <algorithm>
#include <cmath>

namespace slab {

	inline constexpr double kPi = 3.14159265358979323846;
	inline constexpr double kInvPi = 1.0 / kPi;

	struct Vec3 {
		double x = 0.0;
		double y = 0.0;
		double z = 0.0;
		double operator[](int i) const { return i == 0 ? x : (i == 1 ? y : z); }
		double& operator[](int i) { return i == 0 ? x : (i == 1 ? y : z); }
	};

	inline Vec3 operator+(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
	inline Vec3 operator-(Vec3 a, Vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
	inline Vec3 operator-(Vec3 a) { return { -a.x, -a.y, -a.z }; }
	inline Vec3 operator*(Vec3 a, Vec3 b) { return { a.x * b.x, a.y * b.y, a.z * b.z }; }
	inline Vec3 operator/(Vec3 a, Vec3 b) { return { a.x / b.x, a.y / b.y, a.z / b.z }; }
	inline Vec3 operator*(Vec3 a, double s) { return { a.x * s, a.y * s, a.z * s }; }
	inline Vec3 operator*(double s, Vec3 a) { return a * s; }
	inline Vec3& operator+=(Vec3& a, Vec3 b) { a = a + b; return a; }
	inline Vec3 Splat(double v) { return { v, v, v }; }
	inline double Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
	inline Vec3 Cross(Vec3 a, Vec3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
	inline double Length(Vec3 a) { return std::sqrt(Dot(a, a)); }
	inline Vec3 Normalize(Vec3 a) { return a * (1.0 / Length(a)); }
	inline double MaxComponent(Vec3 a) { return (std::max)({ a.x, a.y, a.z }); }
	inline double MinComponent(Vec3 a) { return (std::min)({ a.x, a.y, a.z }); }
	inline Vec3 Clamp01(Vec3 a) { return { std::clamp(a.x, 0.0, 1.0), std::clamp(a.y, 0.0, 1.0), std::clamp(a.z, 0.0, 1.0) }; }
	inline Vec3 Lerp(Vec3 a, Vec3 b, double t) { return a + (b - a) * t; }

	// A unit direction from spherical angles in the local frame (theta from +z).
	inline Vec3 DirectionFromAngles(double theta, double phi) {
		const double s = std::sin(theta);
		return { s * std::cos(phi), s * std::sin(phi), std::cos(theta) };
	}

	// A unit direction with z = mu in the xz-plane.
	inline Vec3 DirectionFromCosine(double mu) {
		const double m = std::clamp(mu, -1.0, 1.0);
		return { std::sqrt((std::max)(0.0, 1.0 - m * m)), 0.0, m };
	}

} // namespace slab
