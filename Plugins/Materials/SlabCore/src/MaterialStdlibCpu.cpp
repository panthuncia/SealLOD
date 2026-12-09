#include "MaterialStdlibCpu.h"

#include <algorithm>
#include <cmath>

namespace slab::mg::cpu {

	namespace {
		constexpr float kPi = 3.14159265358979323846f;
		constexpr float kFloatEps = 1e-8f; // M_FLOAT_EPS

		uint32_t Rotl(uint32_t x, int k) { return (x << k) | (x >> (32 - k)); }

		void BjMix(uint32_t& a, uint32_t& b, uint32_t& c) {
			a -= c; a ^= Rotl(c, 4); c += b;
			b -= a; b ^= Rotl(a, 6); a += c;
			c -= b; c ^= Rotl(b, 8); b += a;
			a -= c; a ^= Rotl(c, 16); c += b;
			b -= a; b ^= Rotl(a, 19); a += c;
			c -= b; c ^= Rotl(b, 4); b += a;
		}

		uint32_t BjFinal(uint32_t a, uint32_t b, uint32_t c) {
			c ^= b; c -= Rotl(b, 14);
			a ^= c; a -= Rotl(c, 11);
			b ^= a; b -= Rotl(a, 25);
			c ^= b; c -= Rotl(b, 16);
			a ^= c; a -= Rotl(c, 4);
			b ^= a; b -= Rotl(a, 14);
			c ^= b; c -= Rotl(b, 24);
			return c;
		}

		uint32_t Seed(uint32_t len) { return 0xdeadbeefu + (len << 2u) + 13u; }

		// GLSL int(floor(x)): undefined out of range; the D3D rule here (NaN 0, clamp).
		int32_t FloorInt(float x) {
			const double f = std::floor(static_cast<double>(x));
			if (std::isnan(f)) {
				return 0;
			}
			return static_cast<int32_t>(std::clamp(f, -2147483648.0, 2147483647.0));
		}
		float FloorFrac(float x, int32_t& i) {
			i = FloorInt(x);
			return x - static_cast<float>(i);
		}

		float Select(bool b, float t, float f) { return b ? t : f; }
		float NegateIf(float v, bool b) { return b ? -v : v; }

		float Gradient(uint32_t hash, float x, float y) {
			const uint32_t h = hash & 7u;
			const float u = Select(h < 4u, x, y);
			const float v = 2.0f * Select(h < 4u, y, x);
			return NegateIf(u, (h & 1u) != 0) + NegateIf(v, (h & 2u) != 0);
		}
		float Gradient(uint32_t hash, float x, float y, float z) {
			const uint32_t h = hash & 15u;
			const float u = Select(h < 8u, x, y);
			const float v = Select(h < 4u, y, Select(h == 12u || h == 14u, x, z));
			return NegateIf(u, (h & 1u) != 0) + NegateIf(v, (h & 2u) != 0);
		}

		std::array<uint32_t, 3> HashVec3(int32_t x, int32_t y) {
			const uint32_t h = HashInt(x, y);
			return { h & 0xffu, (h >> 8) & 0xffu, (h >> 16) & 0xffu };
		}
		std::array<uint32_t, 3> HashVec3(int32_t x, int32_t y, int32_t z) {
			const uint32_t h = HashInt(x, y, z);
			return { h & 0xffu, (h >> 8) & 0xffu, (h >> 16) & 0xffu };
		}

		float Fade(float t) { return t * t * t * (t * (t * 6.0f - 15.0f) + 10.0f); }

		float Bilerp(float v0, float v1, float v2, float v3, float s, float t) {
			const float s1 = 1.0f - s;
			return (1.0f - t) * (v0 * s1 + v1 * s) + t * (v2 * s1 + v3 * s);
		}
		float Trilerp(float v0, float v1, float v2, float v3, float v4, float v5, float v6, float v7, float s, float t, float r) {
			const float s1 = 1.0f - s;
			const float t1 = 1.0f - t;
			const float r1 = 1.0f - r;
			return (r1 * (t1 * (v0 * s1 + v1 * s) + t * (v2 * s1 + v3 * s)) + r * (t1 * (v4 * s1 + v5 * s) + t * (v6 * s1 + v7 * s)));
		}

		F3 Sub(F3 a, F3 b) { return { a[0] - b[0], a[1] - b[1], a[2] - b[2] }; }
		F3 Scale(F3 a, float s) { return { a[0] * s, a[1] * s, a[2] * s }; }
		F3 Add(F3 a, F3 b) { return { a[0] + b[0], a[1] + b[1], a[2] + b[2] }; }
		float Dot(F3 a, F3 b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
		F3 Cross(F3 a, F3 b) { return { a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0] }; }
		F3 Normalize(F3 a) {
			const float l = std::sqrt(Dot(a, a));
			return Scale(a, 1.0f / l); // GLSL normalize: no guard (an imported body)
		}
		float GlslSmoothstep(float e0, float e1, float x) {
			const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
			return t * t * (3.0f - 2.0f * t);
		}
	} // namespace

	uint32_t HashInt(int32_t x) {
		const uint32_t seed = Seed(1);
		return BjFinal(seed + static_cast<uint32_t>(x), seed, seed);
	}
	uint32_t HashInt(int32_t x, int32_t y) {
		uint32_t a = Seed(2), b = a, c = a;
		a += static_cast<uint32_t>(x);
		b += static_cast<uint32_t>(y);
		return BjFinal(a, b, c);
	}
	uint32_t HashInt(int32_t x, int32_t y, int32_t z) {
		uint32_t a = Seed(3), b = a, c = a;
		a += static_cast<uint32_t>(x);
		b += static_cast<uint32_t>(y);
		c += static_cast<uint32_t>(z);
		return BjFinal(a, b, c);
	}
	uint32_t HashInt(int32_t x, int32_t y, int32_t z, int32_t w) {
		uint32_t a = Seed(4), b = a, c = a;
		a += static_cast<uint32_t>(x);
		b += static_cast<uint32_t>(y);
		c += static_cast<uint32_t>(z);
		BjMix(a, b, c);
		a += static_cast<uint32_t>(w);
		return BjFinal(a, b, c);
	}

	float BitsTo01(uint32_t bits) { return static_cast<float>(bits) / static_cast<float>(0xffffffffu); }

	float PerlinFloat(F2 p) {
		int32_t X, Y;
		const float fx = FloorFrac(p[0], X);
		const float fy = FloorFrac(p[1], Y);
		const float u = Fade(fx);
		const float v = Fade(fy);
		const float r = Bilerp(Gradient(HashInt(X, Y), fx, fy), Gradient(HashInt(X + 1, Y), fx - 1.0f, fy), Gradient(HashInt(X, Y + 1), fx, fy - 1.0f),
			Gradient(HashInt(X + 1, Y + 1), fx - 1.0f, fy - 1.0f), u, v);
		return 0.6616f * r;
	}

	float PerlinFloat(F3 p) {
		int32_t X, Y, Z;
		const float fx = FloorFrac(p[0], X);
		const float fy = FloorFrac(p[1], Y);
		const float fz = FloorFrac(p[2], Z);
		const float u = Fade(fx);
		const float v = Fade(fy);
		const float w = Fade(fz);
		const float r = Trilerp(Gradient(HashInt(X, Y, Z), fx, fy, fz), Gradient(HashInt(X + 1, Y, Z), fx - 1.0f, fy, fz),
			Gradient(HashInt(X, Y + 1, Z), fx, fy - 1.0f, fz), Gradient(HashInt(X + 1, Y + 1, Z), fx - 1.0f, fy - 1.0f, fz),
			Gradient(HashInt(X, Y, Z + 1), fx, fy, fz - 1.0f), Gradient(HashInt(X + 1, Y, Z + 1), fx - 1.0f, fy, fz - 1.0f),
			Gradient(HashInt(X, Y + 1, Z + 1), fx, fy - 1.0f, fz - 1.0f), Gradient(HashInt(X + 1, Y + 1, Z + 1), fx - 1.0f, fy - 1.0f, fz - 1.0f), u, v, w);
		return 0.9820f * r;
	}

	F3 PerlinVec3(F2 p) {
		int32_t X, Y;
		const float fx = FloorFrac(p[0], X);
		const float fy = FloorFrac(p[1], Y);
		const float u = Fade(fx);
		const float v = Fade(fy);
		const auto h00 = HashVec3(X, Y), h10 = HashVec3(X + 1, Y), h01 = HashVec3(X, Y + 1), h11 = HashVec3(X + 1, Y + 1);
		F3 r;
		for (int c = 0; c < 3; ++c) {
			r[c] = 0.6616f
				* Bilerp(Gradient(h00[c], fx, fy), Gradient(h10[c], fx - 1.0f, fy), Gradient(h01[c], fx, fy - 1.0f), Gradient(h11[c], fx - 1.0f, fy - 1.0f), u, v);
		}
		return r;
	}

	F3 PerlinVec3(F3 p) {
		int32_t X, Y, Z;
		const float fx = FloorFrac(p[0], X);
		const float fy = FloorFrac(p[1], Y);
		const float fz = FloorFrac(p[2], Z);
		const float u = Fade(fx);
		const float v = Fade(fy);
		const float w = Fade(fz);
		const auto h000 = HashVec3(X, Y, Z), h100 = HashVec3(X + 1, Y, Z), h010 = HashVec3(X, Y + 1, Z), h110 = HashVec3(X + 1, Y + 1, Z);
		const auto h001 = HashVec3(X, Y, Z + 1), h101 = HashVec3(X + 1, Y, Z + 1), h011 = HashVec3(X, Y + 1, Z + 1), h111 = HashVec3(X + 1, Y + 1, Z + 1);
		F3 r;
		for (int c = 0; c < 3; ++c) {
			r[c] = 0.9820f
				* Trilerp(Gradient(h000[c], fx, fy, fz), Gradient(h100[c], fx - 1.0f, fy, fz), Gradient(h010[c], fx, fy - 1.0f, fz),
					Gradient(h110[c], fx - 1.0f, fy - 1.0f, fz), Gradient(h001[c], fx, fy, fz - 1.0f), Gradient(h101[c], fx - 1.0f, fy, fz - 1.0f),
					Gradient(h011[c], fx, fy - 1.0f, fz - 1.0f), Gradient(h111[c], fx - 1.0f, fy - 1.0f, fz - 1.0f), u, v, w);
		}
		return r;
	}

	float CellFloat(float p) { return BitsTo01(HashInt(FloorInt(p))); }
	float CellFloat(F2 p) { return BitsTo01(HashInt(FloorInt(p[0]), FloorInt(p[1]))); }
	float CellFloat(F3 p) { return BitsTo01(HashInt(FloorInt(p[0]), FloorInt(p[1]), FloorInt(p[2]))); }
	float CellFloat(F4 p) { return BitsTo01(HashInt(FloorInt(p[0]), FloorInt(p[1]), FloorInt(p[2]), FloorInt(p[3]))); }

	F3 CellVec3(F2 p) {
		const int32_t ix = FloorInt(p[0]), iy = FloorInt(p[1]);
		return { BitsTo01(HashInt(ix, iy, 0)), BitsTo01(HashInt(ix, iy, 1)), BitsTo01(HashInt(ix, iy, 2)) };
	}
	F3 CellVec3(F3 p) {
		uint32_t a = Seed(4), b = a, c = a;
		a += static_cast<uint32_t>(FloorInt(p[0]));
		b += static_cast<uint32_t>(FloorInt(p[1]));
		c += static_cast<uint32_t>(FloorInt(p[2]));
		BjMix(a, b, c);
		return { BitsTo01(BjFinal(a, b, c)), BitsTo01(BjFinal(a + 1u, b, c)), BitsTo01(BjFinal(a + 2u, b, c)) };
	}
	F3 CellVec3(F4 p) {
		uint32_t a = Seed(5), b = a, c = a;
		a += static_cast<uint32_t>(FloorInt(p[0]));
		b += static_cast<uint32_t>(FloorInt(p[1]));
		c += static_cast<uint32_t>(FloorInt(p[2]));
		BjMix(a, b, c);
		a += static_cast<uint32_t>(FloorInt(p[3]));
		return { BitsTo01(BjFinal(a, b, c)), BitsTo01(BjFinal(a, b + 1u, c)), BitsTo01(BjFinal(a, b + 2u, c)) };
	}

	float FractalFloat(F2 p, int32_t octaves, float lacunarity, float diminish) {
		float result = 0.0f, amplitude = 1.0f;
		for (int32_t i = 0; i < octaves; ++i) {
			result += amplitude * PerlinFloat(p);
			amplitude *= diminish;
			p = { p[0] * lacunarity, p[1] * lacunarity };
		}
		return result;
	}
	float FractalFloat(F3 p, int32_t octaves, float lacunarity, float diminish) {
		float result = 0.0f, amplitude = 1.0f;
		for (int32_t i = 0; i < octaves; ++i) {
			result += amplitude * PerlinFloat(p);
			amplitude *= diminish;
			p = Scale(p, lacunarity);
		}
		return result;
	}
	F3 FractalVec3(F2 p, int32_t octaves, float lacunarity, float diminish) {
		F3 result{};
		float amplitude = 1.0f;
		for (int32_t i = 0; i < octaves; ++i) {
			result = Add(result, Scale(PerlinVec3(p), amplitude));
			amplitude *= diminish;
			p = { p[0] * lacunarity, p[1] * lacunarity };
		}
		return result;
	}
	F3 FractalVec3(F3 p, int32_t octaves, float lacunarity, float diminish) {
		F3 result{};
		float amplitude = 1.0f;
		for (int32_t i = 0; i < octaves; ++i) {
			result = Add(result, Scale(PerlinVec3(p), amplitude));
			amplitude *= diminish;
			p = Scale(p, lacunarity);
		}
		return result;
	}

	namespace {
		F2 WorleyCell(int32_t x, int32_t y, int32_t xoff, int32_t yoff, float jitter) {
			const F3 tmp = CellVec3(F2{ static_cast<float>(x + xoff), static_cast<float>(y + yoff) });
			F2 off{ tmp[0], tmp[1] };
			for (float& o : off) {
				o = (o - 0.5f) * jitter + 0.5f;
			}
			return { static_cast<float>(x) + off[0], static_cast<float>(y) + off[1] };
		}
		F3 WorleyCell(int32_t x, int32_t y, int32_t z, int32_t xoff, int32_t yoff, int32_t zoff, float jitter) {
			F3 off = CellVec3(F3{ static_cast<float>(x + xoff), static_cast<float>(y + yoff), static_cast<float>(z + zoff) });
			for (float& o : off) {
				o = (o - 0.5f) * jitter + 0.5f;
			}
			return { static_cast<float>(x) + off[0], static_cast<float>(y) + off[1], static_cast<float>(z) + off[2] };
		}
		template <size_t N>
		float WorleyDistance(const std::array<float, N>& diff, int32_t metric) {
			if (metric == 2) {
				float s = 0.0f;
				for (float d : diff) {
					s += std::abs(d);
				}
				return s;
			}
			if (metric == 3) {
				float m = std::abs(diff[0]);
				for (size_t k = 1; k < N; ++k) {
					m = std::max(m, std::abs(diff[k]));
				}
				return m;
			}
			float s = 0.0f;
			for (float d : diff) {
				s += d * d;
			}
			return s;
		}
		void Insert(F3& sq, float dist, uint32_t count, bool& nearest) {
			nearest = false;
			if (dist < sq[0]) {
				if (count > 2) {
					sq[2] = sq[1];
				}
				if (count > 1) {
					sq[1] = sq[0];
				}
				sq[0] = dist;
				nearest = true;
			} else if (count > 1 && dist < sq[1]) {
				if (count > 2) {
					sq[2] = sq[1];
				}
				sq[1] = dist;
			} else if (count > 2 && dist < sq[2]) {
				sq[2] = dist;
			}
		}
		F3 WorleyResult(F3 sq, int32_t style, int32_t metric, F3 cellValue) {
			if (style == 1) {
				return cellValue;
			}
			if (metric == 0) {
				for (float& s : sq) {
					s = std::sqrt(s);
				}
			}
			return sq;
		}
	} // namespace

	F3 Worley(F2 p, float jitter, int32_t style, int32_t metric, uint32_t count) {
		int32_t X, Y;
		const F2 local{ FloorFrac(p[0], X), FloorFrac(p[1], Y) };
		F3 sq{ 1e6f, 1e6f, 1e6f };
		F2 minpos{ 0.0f, 0.0f };
		for (int32_t x = -1; x <= 1; ++x) {
			for (int32_t y = -1; y <= 1; ++y) {
				const F2 cell = WorleyCell(x, y, X, Y, jitter);
				const F2 cellpos{ cell[0] - local[0], cell[1] - local[1] };
				bool nearest = false;
				Insert(sq, WorleyDistance<2>(cellpos, metric), count, nearest);
				if (nearest) {
					minpos = cellpos;
				}
			}
		}
		const F2 q{ minpos[0] + p[0], minpos[1] + p[1] };
		const F3 cellValue = count == 1 ? F3{ CellFloat(q), 0.0f, 0.0f } : CellVec3(q);
		return WorleyResult(sq, style, metric, cellValue);
	}

	F3 Worley(F3 p, float jitter, int32_t style, int32_t metric, uint32_t count) {
		int32_t X, Y, Z;
		const F3 local{ FloorFrac(p[0], X), FloorFrac(p[1], Y), FloorFrac(p[2], Z) };
		F3 sq{ 1e6f, 1e6f, 1e6f };
		F3 minpos{ 0.0f, 0.0f, 0.0f };
		for (int32_t x = -1; x <= 1; ++x) {
			for (int32_t y = -1; y <= 1; ++y) {
				for (int32_t z = -1; z <= 1; ++z) {
					const F3 cellpos = Sub(WorleyCell(x, y, z, X, Y, Z, jitter), local);
					bool nearest = false;
					Insert(sq, WorleyDistance<3>(cellpos, metric), count, nearest);
					if (nearest) {
						minpos = cellpos;
					}
				}
			}
		}
		const F3 q = Add(minpos, p);
		const F3 cellValue = count == 1 ? F3{ CellFloat(q), 0.0f, 0.0f } : CellVec3(q);
		return WorleyResult(sq, style, metric, cellValue);
	}

	F3 HsvToRgb(F3 hsv) {
		float h = hsv[0];
		const float s = hsv[1], v = hsv[2];
		if (s < 0.0001f) {
			return { v, v, v };
		}
		h = 6.0f * (h - std::floor(h));
		const int hi = static_cast<int>(std::trunc(h));
		const float f = h - static_cast<float>(hi);
		const float p = v * (1.0f - s);
		const float q = v * (1.0f - s * f);
		const float t = v * (1.0f - s * (1.0f - f));
		switch (hi) {
		case 0: return { v, t, p };
		case 1: return { q, v, p };
		case 2: return { p, v, t };
		case 3: return { p, q, v };
		case 4: return { t, p, v };
		default: return { v, p, q };
		}
	}

	F3 RgbToHsv(F3 c) {
		const float r = c[0], g = c[1], b = c[2];
		const float mincomp = std::min(r, std::min(g, b));
		const float maxcomp = std::max(r, std::max(g, b));
		const float delta = maxcomp - mincomp;
		float h = 0.0f;
		const float v = maxcomp;
		const float s = maxcomp > 0.0f ? delta / maxcomp : 0.0f;
		if (s > 0.0f) {
			if (r >= maxcomp) {
				h = (g - b) / delta;
			} else if (g >= maxcomp) {
				h = 2.0f + (b - r) / delta;
			} else {
				h = 4.0f + (r - g) / delta;
			}
			h *= 1.0f / 6.0f;
			if (h < 0.0f) {
				h += 1.0f;
			}
		}
		return { h, s, v };
	}

	float Burn(float fg, float bg, float mix) {
		if (std::abs(fg) < kFloatEps) {
			return 0.0f;
		}
		return mix * (1.0f - ((1.0f - bg) / fg)) + ((1.0f - mix) * bg);
	}

	float Dodge(float fg, float bg, float mix) {
		if (std::abs(1.0f - fg) < kFloatEps) {
			return 0.0f;
		}
		return mix * (bg / (1.0f - fg)) + ((1.0f - mix) * bg);
	}

	F4 Disjointover(F4 fg, F4 bg, float mix) {
		F4 r{};
		const float summed = fg[3] + bg[3];
		if (summed <= 1.0f) {
			for (int k = 0; k < 3; ++k) {
				r[k] = fg[k] + bg[k];
			}
		} else if (std::abs(bg[3]) < kFloatEps) {
			r[0] = r[1] = r[2] = 0.0f;
		} else {
			const float x = (1.0f - fg[3]) / bg[3];
			for (int k = 0; k < 3; ++k) {
				r[k] = fg[k] + bg[k] * x;
			}
		}
		r[3] = std::min(summed, 1.0f);
		for (int k = 0; k < 4; ++k) {
			r[k] = r[k] * mix + (1.0f - mix) * bg[k];
		}
		return r;
	}

	F2 Rotate2d(F2 in, float degrees) {
		const float rad = degrees * (kPi / 180.0f);
		const float sa = std::sin(rad), ca = std::cos(rad);
		return { ca * in[0] + sa * in[1], -sa * in[0] + ca * in[1] };
	}

	F3 Rotate3d(F3 in, float degrees, F3 axis) {
		axis = Normalize(axis);
		const float rad = degrees * (kPi / 180.0f);
		const float s = std::sin(rad), c = std::cos(rad), oc = 1.0f - c;
		return Add(Add(Scale(in, c), Scale(Cross(in, axis), s)), Scale(axis, Dot(axis, in) * oc));
	}

	F3 Normalmap(F3 value, F2 scale, F3 n, F3 t, F3 b) {
		value = Dot(value, value) == 0.0f ? F3{ 0.0f, 0.0f, 1.0f } : F3{ value[0] * 2.0f - 1.0f, value[1] * 2.0f - 1.0f, value[2] * 2.0f - 1.0f };
		const F3 v = Add(Add(Scale(t, value[0] * scale[0]), Scale(b, value[1] * scale[1])), Scale(n, value[2]));
		// Total (Materials_Language_Reference.md §2.3): a perturbation that cancels (e.g. a 0.5 grey texel) gives the
		// unperturbed normal, not NaN. MaterialX's GLSL normalizes unguarded here.
		if (!(Dot(v, v) >= 1e-12f)) {
			return Normalize(n);
		}
		return Normalize(v);
	}

	float Smoothstep(float x, float low, float high) {
		if (x >= high) {
			return 1.0f;
		}
		if (x <= low) {
			return 0.0f;
		}
		return GlslSmoothstep(low, high, x);
	}

	namespace {
		// mat3(c0..c8) is column-major: column k is (c[3k], c[3k+1], c[3k+2]); m * p sums column k times p[k].
		F3 RotateFlake(F3 p, F3 i) {
			const float theta = kPi * 2.0f * i[0];
			const float phi = kPi * 2.0f * i[1];
			const float z = i[2] * 2.0f;
			const float r = std::sqrt(z);
			const float vx = std::sin(phi) * r;
			const float vy = std::cos(phi) * r;
			const float vz = std::sqrt(2.0f - z);
			const float st = std::sin(theta), ct = std::cos(theta);
			const float sx = vx * ct - vy * st;
			const float sy = vx * st + vy * ct;
			const F3 c0{ vx * sx - ct, vx * sy - st, vx * vz };
			const F3 c1{ vy * sx + st, vy * sy - ct, vy * vz };
			const F3 c2{ vz * sx, vz * sy, 1.0f - z };
			return Add(Add(Scale(c0, p[0]), Scale(c1, p[1])), Scale(c2, p[2]));
		}
		float FlakeProbability(float x) {
			const float xx = x * x;
			return (-26.19771808f * xx + 26.39663835f * x) / (85.53857017f * xx * x + -102.35069432f * xx + -101.42634862f * x + 118.45082288f);
		}
	} // namespace

	Flake FlakeAt(float size, float roughness, float coverage, F3 position, F3 normal, F3 tangent, F3 bitangent) {
		const float probability = FlakeProbability(std::clamp(coverage, 0.0f, 1.0f));
		const float diameter = 1.5f / std::sqrt(3.0f);
		const F3 P{ position[0] / size, position[1] / size, position[2] / size };
		const F3 base{ std::floor(P[0]), std::floor(P[1]), std::floor(P[2]) };
		float priorityBest = 0.0f;
		F3 cellBest{};
		for (int i = -1; i < 2; ++i) {
			for (int j = -1; j < 2; ++j) {
				for (int k = -1; k < 2; ++k) {
					const F3 cell{ base[0] + static_cast<float>(i), base[1] + static_cast<float>(j), base[2] + static_cast<float>(k) };
					F3 pp = Sub(Sub(P, cell), F3{ 0.5f, 0.5f, 0.5f });
					if (Dot(pp, pp) >= diameter * diameter * 3.0f) {
						continue;
					}
					if (CellFloat(cell) > probability) {
						continue;
					}
					const float priority = CellFloat(F4{ cell[0], cell[1], cell[2], 3.0f });
					if (priority < priorityBest) {
						continue;
					}
					pp = RotateFlake(pp, CellVec3(cell));
					if (std::abs(pp[0]) <= diameter && std::abs(pp[1]) <= diameter && std::abs(pp[2]) <= diameter) {
						priorityBest = priority;
						cellBest = cell;
					}
				}
			}
		}
		Flake out;
		if (priorityBest <= 0.0f) {
			out.normal = normal;
			return out;
		}
		const F3 noise = CellVec3(F4{ cellBest[0], cellBest[1], cellBest[2], 2.0f });
		out.rand = noise[2];
		out.id = static_cast<int32_t>(out.rand * 16777215.0f);
		out.presence = priorityBest;
		const float phi = kPi * 2.0f * noise[0];
		const float tanTheta = roughness * roughness * std::sqrt(noise[1]) / std::sqrt(1.0f - noise[1]);
		const float sinTheta = tanTheta / std::sqrt(1.0f + tanTheta * tanTheta);
		const float cosTheta = std::sqrt(1.0f - sinTheta * sinTheta);
		out.normal = Normalize(Add(Add(Scale(tangent, std::cos(phi) * sinTheta), Scale(bitangent, std::sin(phi) * sinTheta)), Scale(normal, cosTheta)));
		return out;
	}

	F3 Blackbody(float kelvin) {
		kelvin = std::clamp(kelvin, 800.0f, 25000.0f);
		const float t = 1000.0f / kelvin, t2 = t * t, t3 = t * t * t;
		const float xc = kelvin < 4000.0f ? -0.2661239f * t3 - 0.2343580f * t2 + 0.8776956f * t + 0.179910f
										  : -3.0258469f * t3 + 2.1070379f * t2 + 0.2226347f * t + 0.240390f;
		const float xc2 = xc * xc, xc3 = xc * xc * xc;
		float yc;
		if (kelvin < 2222.0f) {
			yc = -1.1063814f * xc3 - 1.34811020f * xc2 + 2.18555832f * xc - 0.20219683f;
		} else if (kelvin < 4000.0f) {
			yc = -0.9549476f * xc3 - 1.37418593f * xc2 + 2.09137015f * xc - 0.16748867f;
		} else {
			yc = 3.0817580f * xc3 - 5.87338670f * xc2 + 3.75112997f * xc - 0.37001483f;
		}
		if (yc <= 0.0f) {
			return { 1.0f, 1.0f, 1.0f };
		}
		const F3 xyz{ xc / yc, 1.0f, (1.0f - xc - yc) / yc };
		// mat3 XYZ_to_RGB is column-major; mx_matrix_mul(m, v) = m * v.
		const F3 c0{ 3.2406f, -0.9689f, 0.0557f }, c1{ -1.5372f, 1.8758f, -0.2040f }, c2{ -0.4986f, 0.0415f, 1.0570f };
		F3 rgb = Add(Add(Scale(c0, xyz[0]), Scale(c1, xyz[1])), Scale(c2, xyz[2]));
		for (float& c : rgb) {
			c = std::max(c, 0.0f);
		}
		return rgb;
	}

	void ArtisticIor(F3 reflectivity, F3 edgeColor, F3& ior, F3& extinction) {
		for (int k = 0; k < 3; ++k) {
			const float r = std::clamp(reflectivity[k], 0.0f, 0.99f);
			const float g = std::clamp(edgeColor[k], 0.0f, 1.0f);
			const float rs = std::sqrt(r);
			const float nMin = (1.0f - r) / (1.0f + r);
			const float nMax = (1.0f + rs) / (1.0f - rs);
			ior[k] = nMax * (1.0f - g) + nMin * g;
			const float np1 = ior[k] + 1.0f, nm1 = ior[k] - 1.0f;
			const float k2 = std::max((np1 * np1 * r - nm1 * nm1) / (1.0f - r), 0.0f);
			extinction[k] = std::sqrt(k2);
		}
	}

	F2 RoughnessAnisotropy(float roughness, float anisotropy) {
		const float sq = std::clamp(roughness * roughness, kFloatEps, 1.0f);
		if (anisotropy > 0.0f) {
			const float aspect = std::sqrt(1.0f - std::clamp(anisotropy, 0.0f, 0.98f));
			return { std::min(sq / aspect, 1.0f), sq * aspect };
		}
		return { sq, sq };
	}

	F2 RoughnessDual(F2 roughness) {
		if (roughness[1] < 0.0f) {
			roughness[1] = roughness[0];
		}
		return { std::clamp(roughness[0] * roughness[0], kFloatEps, 1.0f), std::clamp(roughness[1] * roughness[1], kFloatEps, 1.0f) };
	}

	F3 DeonHairAbsorptionFromMelanin(float concentration, float redness, F3 eumelanin, F3 pheomelanin) {
		const float melanin = -std::log(std::max(1.0f - concentration, 0.0001f));
		const float eu = melanin * (1.0f - redness);
		const float pheo = melanin * redness;
		F3 out;
		for (int k = 0; k < 3; ++k) {
			out[k] = std::max(eu * -std::log(eumelanin[k]) + pheo * -std::log(pheomelanin[k]), 0.0f);
		}
		return out;
	}

	F3 ChiangHairAbsorptionFromColor(F3 color, float betaN) {
		const float b2 = betaN * betaN;
		const float b4 = b2 * b2;
		const float bFac = 5.969f - (0.215f * betaN) + (2.532f * b2) - (10.73f * b2 * betaN) + (5.574f * b4) + (0.245f * b4 * betaN);
		F3 out;
		for (int k = 0; k < 3; ++k) {
			const float sigma = std::log(std::min(std::max(color[k], 0.001f), 1.0f)) / bFac;
			out[k] = sigma * sigma;
		}
		return out;
	}

	void ChiangHairRoughness(float longitudinal, float azimuthal, float scaleTT, float scaleTRT, F2& r, F2& tt, F2& trt) {
		const float lr = std::clamp(longitudinal, 0.001f, 1.0f);
		const float ar = std::clamp(azimuthal, 0.001f, 1.0f);
		float v = 0.726f * lr + 0.812f * lr * lr + 3.7f * std::pow(lr, 20.0f);
		v = v * v;
		const float s = 0.265f * ar + 1.194f * ar * ar + 5.372f * std::pow(ar, 22.0f);
		r = { v, s };
		tt = { v * scaleTT * scaleTT, s };
		trt = { v * scaleTRT * scaleTRT, s };
	}

} // namespace slab::mg::cpu
