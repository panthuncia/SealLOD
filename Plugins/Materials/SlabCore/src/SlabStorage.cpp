#include "SlabCore/SlabStorage.h"

#include <bit>
#include <cmath>

namespace slab {

	namespace {
		uint32_t Field(uint32_t bits, uint32_t shift, uint32_t width) { return (bits >> shift) & ((1u << width) - 1u); }
		uint32_t Put(uint32_t value, uint32_t shift, uint32_t width) { return (value & ((1u << width) - 1u)) << shift; }
		double Clamp01(double v) { return std::clamp(v, 0.0, 1.0); }
		double SignNotZero(double v) { return v >= 0.0 ? 1.0 : -1.0; }
	} // namespace

	uint32_t EncodeSlabHeader(const SlabHeader& header) {
		return Put(header.layoutVersion, 0, 4) | Put(header.closureCount, 4, 3) | Put(header.programTemplate, 7, 3) | Put(header.tier, 10, 2)
			| Put(header.basisCount, 12, 3) | (header.multipleNormals ? 1u << 15 : 0u) | (header.coloredTransmission ? 1u << 16 : 0u)
			| (header.fuzz ? 1u << 17 : 0u) | (header.glint ? 1u << 18 : 0u) | (header.domain ? 1u << 19 : 0u) | Put(header.extensionKind, 20, 5)
			| (header.written ? 1u << 31 : 0u);
	}

	SlabHeader DecodeSlabHeader(uint32_t bits) {
		SlabHeader header;
		header.layoutVersion = Field(bits, 0, 4);
		header.closureCount = Field(bits, 4, 3);
		header.programTemplate = Field(bits, 7, 3);
		header.tier = Field(bits, 10, 2);
		header.basisCount = Field(bits, 12, 3);
		header.multipleNormals = Field(bits, 15, 1) != 0;
		header.coloredTransmission = Field(bits, 16, 1) != 0;
		header.fuzz = Field(bits, 17, 1) != 0;
		header.glint = Field(bits, 18, 1) != 0;
		header.domain = Field(bits, 19, 1) != 0;
		header.extensionKind = Field(bits, 20, 5);
		header.written = Field(bits, 31, 1) != 0;
		return header;
	}

	namespace {
		uint32_t Unorm10(double v) { return uint32_t(std::lround(Clamp01(v) * 1023.0)); }
		double FromUnorm10(uint32_t bits) { return double(bits & 1023u) / 1023.0; }
	}

	std::array<uint32_t, 2> EncodeFuzz(const StoredFuzz& fuzz) {
		const uint32_t x = Unorm10(std::sqrt(Clamp01(fuzz.color.x))) | (Unorm10(std::sqrt(Clamp01(fuzz.color.y))) << 10)
			| (Unorm10(std::sqrt(Clamp01(fuzz.color.z))) << 20);
		const uint32_t y = Unorm10(fuzz.weight) | (Unorm10(fuzz.roughness) << 10);
		return { x, y };
	}

	StoredFuzz DecodeFuzz(const std::array<uint32_t, 2>& bits) {
		StoredFuzz fuzz;
		const double r = FromUnorm10(bits[0]), g = FromUnorm10(bits[0] >> 10), b = FromUnorm10(bits[0] >> 20);
		fuzz.color = { r * r, g * g, b * b };
		fuzz.weight = FromUnorm10(bits[1]);
		fuzz.roughness = FromUnorm10(bits[1] >> 10);
		return fuzz;
	}

	uint16_t FloatToHalf(float value) {
		const uint32_t f = std::bit_cast<uint32_t>(value);
		const uint32_t sign = (f >> 16) & 0x8000u;
		const uint32_t absBits = f & 0x7fffffffu;
		if (absBits >= 0x7f800000u) { // inf or nan
			return static_cast<uint16_t>(sign | 0x7c00u | (absBits > 0x7f800000u ? 0x200u : 0u));
		}
		if (absBits >= 0x477ff000u) { // rounds past the largest half
			return static_cast<uint16_t>(sign | 0x7c00u);
		}
		if (absBits < 0x38800000u) { // half subnormal or zero
			const float a = std::bit_cast<float>(absBits);
			// 2^-24 is the subnormal step; nearbyint rounds half to even under the default mode.
			const uint32_t m = static_cast<uint32_t>(std::nearbyint(a * 16777216.0f));
			return static_cast<uint16_t>(sign | m);
		}
		// Normal: rebias exponent, round the 13 dropped mantissa bits to nearest even.
		uint32_t h = (absBits - 0x38000000u) >> 13;
		const uint32_t rest = absBits & 0x1fffu;
		if (rest > 0x1000u || (rest == 0x1000u && (h & 1u))) {
			++h;
		}
		return static_cast<uint16_t>(sign | h);
	}

	float HalfToFloat(uint16_t half) {
		const uint32_t sign = (static_cast<uint32_t>(half) & 0x8000u) << 16;
		const uint32_t exponent = (half >> 10) & 0x1fu;
		const uint32_t mantissa = half & 0x3ffu;
		if (exponent == 0) {
			const float v = static_cast<float>(mantissa) / 16777216.0f;
			return sign ? -v : v;
		}
		if (exponent == 31) {
			return std::bit_cast<float>(sign | 0x7f800000u | (mantissa << 13));
		}
		return std::bit_cast<float>(sign | ((exponent + 112u) << 23) | (mantissa << 13));
	}

	std::array<double, 2> OctEncode(Vec3 n) {
		const double l1 = std::abs(n.x) + std::abs(n.y) + std::abs(n.z);
		double x = n.x / l1;
		double y = n.y / l1;
		if (n.z < 0.0) {
			const double ox = (1.0 - std::abs(y)) * SignNotZero(x);
			const double oy = (1.0 - std::abs(x)) * SignNotZero(y);
			x = ox;
			y = oy;
		}
		return { x, y };
	}

	Vec3 OctDecode(std::array<double, 2> e) {
		Vec3 n{ e[0], e[1], 1.0 - std::abs(e[0]) - std::abs(e[1]) };
		const double t = std::clamp(-n.z, 0.0, 1.0);
		n.x += n.x >= 0.0 ? -t : t;
		n.y += n.y >= 0.0 ? -t : t;
		return Normalize(n);
	}

	std::array<uint16_t, 8> EncodeCover(const StoredCover& cover) {
		const auto oct = OctEncode(cover.baseNormal);
		const double values[8] = {
			Clamp01(cover.transmittance.x), Clamp01(cover.transmittance.y), Clamp01(cover.transmittance.z), Clamp01(cover.coverage),
			Clamp01(cover.f0), Clamp01(cover.baseRoughness), oct[0], oct[1],
		};
		std::array<uint16_t, 8> halves{};
		for (size_t i = 0; i < 8; ++i) {
			halves[i] = FloatToHalf(static_cast<float>(values[i]));
		}
		return halves;
	}

	StoredCover DecodeCover(const std::array<uint16_t, 8>& halves) {
		double v[8];
		for (size_t i = 0; i < 8; ++i) {
			v[i] = HalfToFloat(halves[i]);
		}
		StoredCover cover;
		cover.transmittance = { v[0], v[1], v[2] };
		cover.coverage = v[3];
		cover.f0 = v[4];
		cover.baseRoughness = v[5];
		cover.baseNormal = OctDecode({ v[6], v[7] });
		return cover;
	}

} // namespace slab
