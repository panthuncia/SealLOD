#pragma once

// HLSL's vector and matrix types, the intrinsics the imported MaterialX functions use, and the MX_ macros, in C++: what
// shaders/include/mxStdlib.hlsli needs to compile as C++ (the float32 CPU twins, MaterialNodeImport.cpp). The pattern of
// Plugins/Hair's HairBsdfShared.h: one text, both languages.
//
// Semantics follow D3D where HLSL and C++ differ: min, max and clamp return the non-NaN operand, saturate maps NaN to 0, and
// float-to-int conversion (mx_int) maps NaN to 0 and clamps out-of-range values. lerp, smoothstep and normalize are written
// as DXC lowers them. Arithmetic is float32 throughout (no double literals, no contraction on the default x64 targets).
//
// Only one translation unit includes this (MaterialNodeImport.cpp): the names below (float3, dot, lerp, ...) live in
// slab::mg::mx and are not for general use.

#include <bit>
#include <cmath>
#include <cstdint>
#include <type_traits>

#define MX_OUT(T) T&
#define MX_INOUT(T) T&
#define MX_INLINE inline
#define MX_STATIC_CONST inline const

namespace slab::mg::mx {

	using uint = uint32_t;

	template <class T, int N>
	struct Vec;

	template <class T>
	struct Vec<T, 2> {
		T x{}, y{};
		Vec() = default;
		explicit Vec(T s) : x(s), y(s) {}
		Vec(T x_, T y_) : x(x_), y(y_) {}
		T& operator[](int i) { return i == 0 ? x : y; }
		T operator[](int i) const { return i == 0 ? x : y; }
	};

	template <class T>
	struct Vec<T, 3> {
		T x{}, y{}, z{};
		Vec() = default;
		explicit Vec(T s) : x(s), y(s), z(s) {}
		Vec(T x_, T y_, T z_) : x(x_), y(y_), z(z_) {}
		Vec(Vec<T, 2> xy, T z_) : x(xy.x), y(xy.y), z(z_) {}
		T& operator[](int i) { return i == 0 ? x : (i == 1 ? y : z); }
		T operator[](int i) const { return i == 0 ? x : (i == 1 ? y : z); }
	};

	template <class T>
	struct Vec<T, 4> {
		T x{}, y{}, z{}, w{};
		Vec() = default;
		explicit Vec(T s) : x(s), y(s), z(s), w(s) {}
		Vec(T x_, T y_, T z_, T w_) : x(x_), y(y_), z(z_), w(w_) {}
		Vec(Vec<T, 3> xyz, T w_) : x(xyz.x), y(xyz.y), z(xyz.z), w(w_) {}
		Vec(Vec<T, 2> xy, Vec<T, 2> zw) : x(xy.x), y(xy.y), z(zw.x), w(zw.y) {}
		T& operator[](int i) { return i == 0 ? x : (i == 1 ? y : (i == 2 ? z : w)); }
		T operator[](int i) const { return i == 0 ? x : (i == 1 ? y : (i == 2 ? z : w)); }
	};

	using float2 = Vec<float, 2>;
	using float3 = Vec<float, 3>;
	using float4 = Vec<float, 4>;
	using int2 = Vec<int, 2>;
	using int3 = Vec<int, 3>;
	using int4 = Vec<int, 4>;
	using uint2 = Vec<uint, 2>;
	using uint3 = Vec<uint, 3>;
	using uint4 = Vec<uint, 4>;
	using bool2 = Vec<bool, 2>;
	using bool3 = Vec<bool, 3>;
	using bool4 = Vec<bool, 4>;

	template <class T>
	using Scalar = std::type_identity_t<T>;

	template <class T, int N, class F>
	inline Vec<T, N> Map(const Vec<T, N>& a, F f) {
		Vec<T, N> r;
		for (int i = 0; i < N; ++i) {
			r[i] = f(a[i]);
		}
		return r;
	}
	template <class T, int N, class F>
	inline Vec<T, N> Map2(const Vec<T, N>& a, const Vec<T, N>& b, F f) {
		Vec<T, N> r;
		for (int i = 0; i < N; ++i) {
			r[i] = f(a[i], b[i]);
		}
		return r;
	}

	// Arithmetic, componentwise; a scalar operand is broadcast as HLSL does.
#define MX_VEC_OPERATOR(op)                                                                                                       \
	template <class T, int N>                                                                                                     \
	inline Vec<T, N> operator op(const Vec<T, N>& a, const Vec<T, N>& b) {                                                        \
		return Map2(a, b, [](T p, T q) { return T(p op q); });                                                                    \
	}                                                                                                                             \
	template <class T, int N>                                                                                                     \
	inline Vec<T, N> operator op(const Vec<T, N>& a, Scalar<T> s) {                                                               \
		return Map(a, [s](T p) { return T(p op s); });                                                                            \
	}                                                                                                                             \
	template <class T, int N>                                                                                                     \
	inline Vec<T, N> operator op(Scalar<T> s, const Vec<T, N>& a) {                                                               \
		return Map(a, [s](T p) { return T(s op p); });                                                                            \
	}                                                                                                                             \
	template <class T, int N>                                                                                                     \
	inline Vec<T, N>& operator op##=(Vec<T, N>& a, const Vec<T, N>& b) {                                                          \
		a = a op b;                                                                                                               \
		return a;                                                                                                                 \
	}                                                                                                                             \
	template <class T, int N>                                                                                                     \
	inline Vec<T, N>& operator op##=(Vec<T, N>& a, Scalar<T> s) {                                                                 \
		a = a op s;                                                                                                               \
		return a;                                                                                                                 \
	}
	MX_VEC_OPERATOR(+)
	MX_VEC_OPERATOR(-)
	MX_VEC_OPERATOR(*)
	MX_VEC_OPERATOR(/)
#undef MX_VEC_OPERATOR

	template <class T, int N>
	inline Vec<T, N> operator-(const Vec<T, N>& a) {
		return Map(a, [](T p) { return T(-p); });
	}

	// Matrices: N rows of N floats, filled row by row (HLSL's floatNxN constructors).
	template <int N>
	struct Mat {
		Vec<float, N> r[N];
		Mat() = default;
		template <class... A>
			requires(sizeof...(A) == N * N)
		explicit Mat(A... a) {
			const float v[] = { static_cast<float>(a)... };
			for (int i = 0; i < N; ++i) {
				for (int j = 0; j < N; ++j) {
					r[i][j] = v[i * N + j];
				}
			}
		}
		template <class... A>
			requires(sizeof...(A) == N && N > 1 && (std::is_same_v<A, Vec<float, N>> && ...))
		explicit Mat(A... rows) : r{ rows... } {}
		Vec<float, N>& operator[](int i) { return r[i]; }
		const Vec<float, N>& operator[](int i) const { return r[i]; }
	};
	using float2x2 = Mat<2>;
	using float3x3 = Mat<3>;
	using float4x4 = Mat<4>;

	// mul(v, M): v as a row vector. mul(M, v): v as a column vector. mul(A, B): the matrix product.
	template <int N>
	inline Vec<float, N> mul(const Vec<float, N>& v, const Mat<N>& m) {
		Vec<float, N> o;
		for (int j = 0; j < N; ++j) {
			float s = v[0] * m[0][j];
			for (int i = 1; i < N; ++i) {
				s += v[i] * m[i][j];
			}
			o[j] = s;
		}
		return o;
	}
	template <int N>
	inline Vec<float, N> mul(const Mat<N>& m, const Vec<float, N>& v) {
		Vec<float, N> o;
		for (int i = 0; i < N; ++i) {
			float s = m[i][0] * v[0];
			for (int j = 1; j < N; ++j) {
				s += m[i][j] * v[j];
			}
			o[i] = s;
		}
		return o;
	}
	template <int N>
	inline Mat<N> mul(const Mat<N>& a, const Mat<N>& b) {
		Mat<N> o;
		for (int i = 0; i < N; ++i) {
			for (int j = 0; j < N; ++j) {
				float s = a[i][0] * b[0][j];
				for (int k = 1; k < N; ++k) {
					s += a[i][k] * b[k][j];
				}
				o[i][j] = s;
			}
		}
		return o;
	}

	// Bit casts and conversions.
	inline int asint(float x) { return std::bit_cast<int>(x); }
	inline int asint(uint x) { return static_cast<int>(x); }
	inline uint asuint(float x) { return std::bit_cast<uint>(x); }
	inline uint asuint(int x) { return static_cast<uint>(x); }
	inline uint asuint(uint x) { return x; }
	inline float asfloat(uint x) { return std::bit_cast<float>(x); }
	inline float asfloat(int x) { return std::bit_cast<float>(x); }

	// D3D's float to int: NaN to 0, out of range clamped, otherwise truncated toward zero.
	inline int mx_int(float x) {
		if (std::isnan(x)) {
			return 0;
		}
		if (x >= 2147483648.0f) {
			return INT32_MAX;
		}
		if (x <= -2147483648.0f) {
			return INT32_MIN;
		}
		return static_cast<int>(x);
	}
	inline int mx_int(int x) { return x; }
	inline int mx_int(uint x) { return static_cast<int>(x); }

	// Scalar intrinsics.
	inline float abs(float x) { return std::fabs(x); }
	inline float floor(float x) { return std::floor(x); }
	inline float trunc(float x) { return std::trunc(x); }
	inline float frac(float x) { return x - std::floor(x); }
	inline float sqrt(float x) { return std::sqrt(x); }
	inline float rsqrt(float x) { return 1.0f / std::sqrt(x); }
	inline float sin(float x) { return std::sin(x); }
	inline float cos(float x) { return std::cos(x); }
	inline float tan(float x) { return std::tan(x); }
	inline float asin(float x) { return std::asin(x); }
	inline float acos(float x) { return std::acos(x); }
	inline float atan(float x) { return std::atan(x); }
	inline float atan2(float y, float x) { return std::atan2(y, x); }
	inline float exp(float x) { return std::exp(x); }
	inline float log(float x) { return std::log(x); }
	inline float pow(float x, float y) { return std::pow(x, y); }
	inline float min(float a, float b) { return std::fmin(a, b); }
	inline float max(float a, float b) { return std::fmax(a, b); }
	inline float clamp(float x, float lo, float hi) { return min(max(x, lo), hi); }
	inline float saturate(float x) { return x > 0.0f ? (x < 1.0f ? x : 1.0f) : 0.0f; }
	inline float lerp(float a, float b, float t) { return a + t * (b - a); }
	inline float radians(float x) { return x * 0.0174532924f; }
	inline float smoothstep(float a, float b, float x) {
		const float t = saturate((x - a) / (b - a));
		return t * t * (3.0f - 2.0f * t);
	}
	inline bool isinf(float x) { return std::isinf(x); }

	// Vector intrinsics, componentwise.
#define MX_VEC_UNARY(name)                                                                                                        \
	template <int N>                                                                                                              \
	inline Vec<float, N> name(const Vec<float, N>& a) {                                                                           \
		return Map(a, [](float p) { return name(p); });                                                                           \
	}
	MX_VEC_UNARY(abs)
	MX_VEC_UNARY(floor)
	MX_VEC_UNARY(trunc)
	MX_VEC_UNARY(frac)
	MX_VEC_UNARY(sqrt)
	MX_VEC_UNARY(rsqrt)
	MX_VEC_UNARY(sin)
	MX_VEC_UNARY(cos)
	MX_VEC_UNARY(exp)
	MX_VEC_UNARY(log)
	MX_VEC_UNARY(saturate)
	MX_VEC_UNARY(radians)
#undef MX_VEC_UNARY

	template <int N>
	inline Vec<float, N> min(const Vec<float, N>& a, const Vec<float, N>& b) {
		return Map2(a, b, [](float p, float q) { return min(p, q); });
	}
	template <int N>
	inline Vec<float, N> max(const Vec<float, N>& a, const Vec<float, N>& b) {
		return Map2(a, b, [](float p, float q) { return max(p, q); });
	}
	template <int N>
	inline Vec<float, N> min(const Vec<float, N>& a, float b) {
		return min(a, Vec<float, N>(b));
	}
	template <int N>
	inline Vec<float, N> max(const Vec<float, N>& a, float b) {
		return max(a, Vec<float, N>(b));
	}
	template <int N>
	inline Vec<float, N> pow(const Vec<float, N>& a, const Vec<float, N>& b) {
		return Map2(a, b, [](float p, float q) { return pow(p, q); });
	}
	template <int N>
	inline Vec<float, N> clamp(const Vec<float, N>& x, const Vec<float, N>& lo, const Vec<float, N>& hi) {
		return min(max(x, lo), hi);
	}
	template <int N>
	inline Vec<float, N> clamp(const Vec<float, N>& x, float lo, float hi) {
		return min(max(x, lo), hi);
	}
	template <int N>
	inline Vec<float, N> lerp(const Vec<float, N>& a, const Vec<float, N>& b, const Vec<float, N>& t) {
		return a + t * (b - a);
	}
	template <int N>
	inline Vec<float, N> lerp(const Vec<float, N>& a, const Vec<float, N>& b, float t) {
		return a + t * (b - a);
	}
	template <int N>
	inline float dot(const Vec<float, N>& a, const Vec<float, N>& b) {
		float s = a[0] * b[0];
		for (int i = 1; i < N; ++i) {
			s += a[i] * b[i];
		}
		return s;
	}
	template <int N>
	inline float length(const Vec<float, N>& a) {
		return std::sqrt(dot(a, a));
	}
	template <int N>
	inline Vec<float, N> normalize(const Vec<float, N>& a) {
		return a * rsqrt(dot(a, a));
	}
	inline float3 cross(const float3& a, const float3& b) { return float3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }

} // namespace slab::mg::mx
