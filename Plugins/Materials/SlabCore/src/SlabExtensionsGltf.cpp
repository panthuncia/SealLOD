#include "SlabCore/SlabKinds.h"

// The materials module's own extension kinds (OP9.5b; SlabKinds.h): THIN_FILM (Fresnel) and ANISOTROPY (Frame) for glTF, F82
// (Fresnel, OP10.2), INTERIOR and DIFFUSE_TRANSMISSION (Interior, OP10.4 and OP10.5). Their HLSL twins are the module's
// shaders/include/slabExtensionThinFilm.hlsli, slabExtensionAnisotropy.hlsli, slabExtensionF82.hlsli, slabExtensionInterior.hlsli
// and slabExtensionDiffuseTransmission.hlsli; Encode is in float or integer arithmetic
// so both write the same bits.

#include <algorithm>
#include <bit>
#include <cmath>

#include "SlabCore/SlabSubsurface.h"
#include "SlabCore/SlabSurface.h"
#include "SlabCore/SlabTables.h"
#include "SlabKindMath.h"

namespace slab {

	using namespace detail;

	namespace {

		// ---- THIN_FILM ----

		inline constexpr float kThinFilmMaxThickness = 2000.0f;
		inline constexpr float kThinFilmMinIor = 1.0f;
		inline constexpr float kThinFilmMaxIor = 3.0f;

		double SchlickScalar(double f0, double cosTheta) {
			const double m = 1.0 - std::clamp(cosTheta, 0.0, 1.0);
			return f0 + (1.0 - f0) * m * m * m * m * m;
		}

		double IorToFresnel0(double transmitted, double incident) {
			const double r = (transmitted - incident) / (transmitted + incident);
			return r * r;
		}

		// The sample renderer's evalSensitivity: the film's phase response integrated against the CIE matching functions (a
		// Gaussian fit), to Rec.709.
		Vec3 EvalSensitivity(double opd, Vec3 shift) {
			const double phase = 2.0 * kPi * opd * 1.0e-9;
			const Vec3 val{ 5.4856e-13, 4.4201e-13, 5.2481e-13 };
			const Vec3 pos{ 1.6810e+06, 1.7953e+06, 2.2084e+06 };
			const Vec3 var{ 4.3278e+09, 9.3046e+09, 6.6121e+09 };
			Vec3 xyz;
			for (int i = 0; i < 3; ++i) {
				xyz[i] = val[i] * std::sqrt(2.0 * kPi * var[i]) * std::cos(pos[i] * phase + shift[i]) * std::exp(-phase * phase * var[i]);
			}
			xyz.x += 9.7470e-14 * std::sqrt(2.0 * kPi * 4.5282e+09) * std::cos(2.2399e+06 * phase + shift.x) * std::exp(-4.5282e+09 * phase * phase);
			xyz = xyz * (1.0 / 1.0685e-7);
			return { 3.2404542 * xyz.x - 1.5371385 * xyz.y - 0.4985314 * xyz.z, -0.9692660 * xyz.x + 1.8760108 * xyz.y + 0.0415560 * xyz.z,
				0.0556434 * xyz.x - 0.2040259 * xyz.y + 1.0572252 * xyz.z };
		}

		// F = mix(S, I, factor) for the payload's film, over S.
		Vec3 ThinFilmFactor(const KindPayload& p, Vec3 f0, Vec3 f90, double cosTheta, double weight) {
			const double factor = std::clamp(p[0], 0.0, 1.0) * weight;
			if (factor <= 0.0) return Splat(1.0);
			const Vec3 s = Schlick(Clamp01(f0), Clamp01(f90), cosTheta);
			const Vec3 i = ThinFilmFresnel(p[2], p[1], f0, cosTheta);
			Vec3 r;
			for (int c = 0; c < 3; ++c) r[c] = 1.0 + factor * (i[c] / (std::max)(s[c], 1.0e-6) - 1.0);
			return r;
		}

		class ThinFilmExtensionModel final : public ExtensionKindModel {
		public:
			ExtensionKind Id() const override { return static_cast<ExtensionKind>(kThinFilmExtensionId); }
			std::string_view Name() const override { return "THIN_FILM"; }
			std::string_view HlslType() const override { return "SlabExtensionThinFilm"; }
			std::string_view HlslInclude() const override { return "MaterialsShaders/include/slabExtensionThinFilm.hlsli"; }
			ExtensionInterface Interface() const override { return ExtensionInterface::Fresnel; }
			uint32_t Units() const override { return 1; }

			Vec3 FresnelFactor(const SurfaceExtension& e, Vec3 f0, Vec3 f90, double cosTheta) const override {
				return ThinFilmFactor(e.payload, f0, f90, cosTheta, 1.0);
			}

			// The film at strength s baked into F0: the cosine-weighted average of F = mix(S, I, s factor) (Gauss-Legendre, eight
			// points; exact for Schlick's polynomial), matched by Schlick's average F0 + (F90 - F0) / 21.
			SlabParameters Bake(const SurfaceExtension& e, double strength, const SlabParameters& p) const override {
				static constexpr double kNodes[8] = { -0.9602898564975363, -0.7966664774136267, -0.5255324099163290, -0.1834346424956498,
					0.1834346424956498, 0.5255324099163290, 0.7966664774136267, 0.9602898564975363 };
				static constexpr double kWeights[8] = { 0.1012285362903763, 0.2223810344533745, 0.3137066458778873, 0.3626837833783620,
					0.3626837833783620, 0.3137066458778873, 0.2223810344533745, 0.1012285362903763 };
				const Vec3 f0 = Clamp01(p.f0), f90 = Clamp01(p.f90);
				Vec3 average;
				for (int k = 0; k < 8; ++k) {
					const double mu = 0.5 * (kNodes[k] + 1.0);
					const Vec3 s = Schlick(f0, f90, mu);
					const Vec3 f = s * ThinFilmFactor(e.payload, f0, f90, mu, std::clamp(strength, 0.0, 1.0));
					average += f * (0.5 * kWeights[k] * 2.0 * mu);
				}
				SlabParameters out = p;
				out.f0 = Clamp01((average * 21.0 - f90) * (1.0 / 20.0));
				return out;
			}

			std::vector<KindRecordInput> ParameterInputs() const override {
				return { { "factor", 1, false, { 1.0, 0.0, 0.0, 0.0 } }, { "thickness", 1, false, { 400.0, 0.0, 0.0, 0.0 } },
					{ "ior", 1, false, { 1.3, 0.0, 0.0, 0.0 } } };
			}

			// parameters: the factor (1 when absent) clamped to [0, 1], the thickness in nm (400) clamped to [0, 2000], the film's
			// IOR (1.3) clamped to [1, 3].
			KindWords Encode(std::span<const double> p) const override {
				const auto at = [&](size_t i, float fallback) { return i < p.size() ? float(p[i]) : fallback; };
				const auto clamp = [](float x, float lo, float hi) { return (std::min)((std::max)(x, lo), hi); };
				const float factor = clamp(at(0, 1.0f), 0.0f, 1.0f);
				const float thickness = clamp(at(1, 400.0f), 0.0f, kThinFilmMaxThickness);
				const float ior = clamp(at(2, 1.3f), kThinFilmMinIor, kThinFilmMaxIor);
				return { 0u, std::bit_cast<uint32_t>(factor), std::bit_cast<uint32_t>(thickness), std::bit_cast<uint32_t>(ior), 0u, 0u, 0u, 0u };
			}

			KindPayload PayloadOf(const KindWords& w) const override {
				return { double(std::bit_cast<float>(w[1])), double(std::bit_cast<float>(w[2])), double(std::bit_cast<float>(w[3])), 0, 0, 0, 0, 0, 0, 0, 0, 0 };
			}

			std::vector<SurfaceExtension> ExampleExtensions() const override {
				return { MakeThinFilmExtension(1.0, 400.0, 1.3), MakeThinFilmExtension(0.6, 250.0, 1.8), MakeThinFilmExtension(1.0, 900.0, 1.1) };
			}
		};

		// ---- ANISOTROPY ----

		// The direction's octahedral code in float arithmetic (slabExtensionAnisotropy.hlsli SlabAnisotropyEncodeDirection): two
		// 16-bit snorms (round half up of 32767 x), x in the low half. A zero direction is +z.
		uint32_t EncodeDirection(float x, float y, float z) {
			float l1 = std::abs(x) + std::abs(y) + std::abs(z);
			if (!(l1 > 1.0e-20f)) {
				x = 0.0f, y = 0.0f, z = 1.0f, l1 = 1.0f;
			}
			float px = x / l1, py = y / l1;
			if (z < 0.0f) {
				const float ox = (1.0f - std::abs(py)) * (px >= 0.0f ? 1.0f : -1.0f);
				const float oy = (1.0f - std::abs(px)) * (py >= 0.0f ? 1.0f : -1.0f);
				px = ox, py = oy;
			}
			const int32_t qx = int32_t(std::floor(std::clamp(px, -1.0f, 1.0f) * 32767.0f + 0.5f));
			const int32_t qy = int32_t(std::floor(std::clamp(py, -1.0f, 1.0f) * 32767.0f + 0.5f));
			return (uint32_t(qx) & 0xFFFFu) | ((uint32_t(qy) & 0xFFFFu) << 16);
		}

		Vec3 DecodeDirection(uint32_t word) {
			double px = double(int16_t(uint16_t(word & 0xFFFFu))) / 32767.0, py = double(int16_t(uint16_t(word >> 16))) / 32767.0;
			const double z = 1.0 - std::abs(px) - std::abs(py);
			if (z < 0.0) {
				const double ox = (1.0 - std::abs(py)) * (px >= 0.0 ? 1.0 : -1.0);
				const double oy = (1.0 - std::abs(px)) * (py >= 0.0 ? 1.0 : -1.0);
				px = ox, py = oy;
			}
			return Normalize(Vec3{ px, py, z });
		}

		double AnisotropicLambda(double at, double ab, Vec3 w) {
			const double z2 = (std::max)(w.z * w.z, 1.0e-12);
			return 0.5 * (-1.0 + std::sqrt(1.0 + (at * at * w.x * w.x + ab * ab * w.y * w.y) / z2));
		}

		double AnisotropicD(double at, double ab, Vec3 h) {
			if (h.z <= 0.0) return 0.0;
			const double x = h.x / at, y = h.y / ab;
			const double d = x * x + y * y + h.z * h.z;
			return 1.0 / (kPi * at * ab * d * d);
		}

		class AnisotropyExtensionModel final : public ExtensionKindModel {
		public:
			ExtensionKind Id() const override { return static_cast<ExtensionKind>(kAnisotropyExtensionId); }
			std::string_view Name() const override { return "ANISOTROPY"; }
			std::string_view HlslType() const override { return "SlabExtensionAnisotropy"; }
			std::string_view HlslInclude() const override { return "MaterialsShaders/include/slabExtensionAnisotropy.hlsli"; }
			ExtensionInterface Interface() const override { return ExtensionInterface::Frame; }
			uint32_t Units() const override { return 1; }

			LocalFrame TangentFrame(const SurfaceExtension& e, const LocalFrame& frame) const override {
				const Vec3 direction{ e.payload[1], e.payload[2], e.payload[3] };
				const Vec3 t = direction - frame.n * Dot(frame.n, direction);
				const double l2 = Dot(t, t);
				if (!(l2 > 1.0e-12)) return frame; // the direction along the normal: no tangent
				LocalFrame out;
				out.n = frame.n;
				out.t = t * (1.0 / std::sqrt(l2));
				out.b = Cross(out.n, out.t);
				return out;
			}

			double FrameModulation(const SurfaceExtension& e, double alpha, Vec3 l, Vec3 v) const override {
				const double anisotropy = std::clamp(e.payload[0], 0.0, 1.0);
				if (anisotropy <= 0.0 || l.z <= 0.0 || v.z <= 0.0) return 1.0;
				const std::array<double, 2> a = AnisotropicAlphas(alpha, anisotropy);
				const Vec3 h = Normalize(l + v);
				const double isotropic = GgxDLocal(alpha, h) / (1.0 + Lambda(alpha, l.z) + Lambda(alpha, v.z));
				if (!(isotropic > 1.0e-30)) return 1.0;
				const double anisotropic = AnisotropicD(a[0], a[1], h) / (1.0 + AnisotropicLambda(a[0], a[1], l) + AnisotropicLambda(a[0], a[1], v));
				return anisotropic / isotropic;
			}

			std::array<double, 2> LobeAlphas(const SurfaceExtension& e, double alpha) const override {
				return AnisotropicAlphas(alpha, std::clamp(e.payload[0], 0.0, 1.0));
			}

			// The anisotropic lobe at strength s baked into the roughness: alpha moves toward sqrt((alpha_t^2 + alpha_b^2) / 2).
			SlabParameters Bake(const SurfaceExtension& e, double strength, const SlabParameters& p) const override {
				const double roughness = std::clamp(p.roughness, 0.0, 1.0);
				const double alpha = roughness * roughness;
				const std::array<double, 2> a = AnisotropicAlphas(alpha, std::clamp(e.payload[0], 0.0, 1.0));
				const double baked = std::sqrt(0.5 * (a[0] * a[0] + a[1] * a[1]));
				SlabParameters out = p;
				out.roughness = std::sqrt(alpha + std::clamp(strength, 0.0, 1.0) * (baked - alpha));
				return out;
			}

			std::vector<KindRecordInput> ParameterInputs() const override {
				return { { "strength", 1, false, { 0.0, 0.0, 0.0, 0.0 } }, { "direction", 3, false, { 1.0, 0.0, 0.0, 0.0 } } };
			}

			// parameters: the strength (0 when absent) clamped to [0, 1], then the direction's x, y, z ((1, 0, 0) where absent).
			KindWords Encode(std::span<const double> p) const override {
				const float a = (std::min)((std::max)(p.size() > 0 ? float(p[0]) : 0.0f, 0.0f), 1.0f);
				const float x = p.size() > 1 ? float(p[1]) : 1.0f, y = p.size() > 2 ? float(p[2]) : 0.0f, z = p.size() > 3 ? float(p[3]) : 0.0f;
				return { 0u, std::bit_cast<uint32_t>(a), EncodeDirection(x, y, z), 0u, 0u, 0u, 0u, 0u };
			}

			KindPayload PayloadOf(const KindWords& w) const override {
				const Vec3 d = DecodeDirection(w[2]);
				return { double(std::bit_cast<float>(w[1])), d.x, d.y, d.z, 0, 0, 0, 0, 0, 0, 0, 0 };
			}

			std::vector<SurfaceExtension> ExampleExtensions() const override {
				return { MakeAnisotropyExtension(0.8, { 1.0, 0.5, 0.3 }), MakeAnisotropyExtension(0.4, { 0.2, -1.0, -0.4 }),
					MakeAnisotropyExtension(1.0, { 0.0, 0.0, 1.0 }) };
			}
		};

		// ---- F82 ----

		inline constexpr float kF82MinExponent = 1.0f;
		inline constexpr float kF82MaxExponent = 20.0f;
		// 1 / (mu (1 - mu)^6) at OpenPBR's mu = 1/7, where the tint is specified.
		inline constexpr double kF82CosineFactor = 1.0 / ((1.0 / 7.0) * 0.3965694566039659); // (6/7)^6

		// Ten bits per channel, round half up of 1023 x, in float arithmetic (slabExtensionF82.hlsli SlabF82EncodeTint).
		uint32_t EncodeTint(float r, float g, float b) {
			const auto unorm = [](float x) { return uint32_t(std::floor((std::min)((std::max)(x, 0.0f), 1.0f) * 1023.0f + 0.5f)); };
			return unorm(r) | (unorm(g) << 10) | (unorm(b) << 20);
		}

		// The F82 term's weight a (SlabKinds.h F82Fresnel).
		Vec3 F82Weight(Vec3 f0, Vec3 f90, Vec3 tint, double exponent) {
			const double edge = std::pow(6.0 / 7.0, exponent);
			Vec3 a;
			for (int c = 0; c < 3; ++c) a[c] = (f0[c] + (f90[c] - f0[c]) * edge) * (1.0 - tint[c]) * kF82CosineFactor;
			return a;
		}

		class F82ExtensionModel final : public ExtensionKindModel {
		public:
			ExtensionKind Id() const override { return static_cast<ExtensionKind>(kF82ExtensionId); }
			std::string_view Name() const override { return "F82"; }
			std::string_view HlslType() const override { return "SlabExtensionF82"; }
			std::string_view HlslInclude() const override { return "MaterialsShaders/include/slabExtensionF82.hlsli"; }
			ExtensionInterface Interface() const override { return ExtensionInterface::Fresnel; }
			uint32_t Units() const override { return 1; }

			static Vec3 Tint(const SurfaceExtension& e) { return { e.payload[0], e.payload[1], e.payload[2] }; }

			Vec3 FresnelFactor(const SurfaceExtension& e, Vec3 f0, Vec3 f90, double cosTheta) const override {
				const Vec3 a = Clamp01(f0), b = Clamp01(f90);
				const Vec3 f = F82Fresnel(a, b, Tint(e), e.payload[3], cosTheta);
				const Vec3 s = Schlick(a, b, cosTheta);
				Vec3 r;
				for (int c = 0; c < 3; ++c) r[c] = (std::max)(f[c], 0.0) / (std::max)(s[c], 1.0e-6);
				return r;
			}

			// The split sum's F82 albedo over Schlick's (OpenPBR eq. 67's directional form): F0 A + F90 B - a c, the tables' (a, b, c)
			// at (roughness, muV), the exponent's change to the Schlick part taken at the mirror direction.
			Vec3 ImageFactor(const SurfaceExtension& e, Vec3 f0, Vec3 f90, double muV, double roughness) const override {
				const Vec3 a0 = Clamp01(f0), b0 = Clamp01(f90);
				const GgxAlbedoTerms g = LookupGgx(BakedSlabTables(), roughness, muV);
				const double exponent = e.payload[3];
				const double m = 1.0 - std::clamp(muV, 0.0, 1.0);
				const double m5 = (m * m) * (m * m) * m;
				const Vec3 weight = F82Weight(a0, b0, Tint(e), exponent);
				Vec3 r;
				for (int c = 0; c < 3; ++c) {
					const double schlick = a0[c] * g.a + b0[c] * g.b;
					const double atMirror = a0[c] + (b0[c] - a0[c]) * m5;
					const double general = a0[c] + (b0[c] - a0[c]) * std::pow(m, exponent);
					const double scaled = schlick * (general / (std::max)(atMirror, 1.0e-6));
					r[c] = (std::max)(scaled - weight[c] * g.c, 0.0) / (std::max)(schlick, 1.0e-6);
				}
				return r;
			}

			// The cosine-weighted average of F (Gauss-Legendre, eight points; OpenPBR's closed form F0 + (1 - F0) / 21 - a / 126 at
			// p = 5), matched by Schlick's average F0 + (F90 - F0) / 21.
			SlabParameters Bake(const SurfaceExtension& e, double strength, const SlabParameters& p) const override {
				static constexpr double kNodes[8] = { -0.9602898564975363, -0.7966664774136267, -0.5255324099163290, -0.1834346424956498,
					0.1834346424956498, 0.5255324099163290, 0.7966664774136267, 0.9602898564975363 };
				static constexpr double kWeights[8] = { 0.1012285362903763, 0.2223810344533745, 0.3137066458778873, 0.3626837833783620,
					0.3626837833783620, 0.3137066458778873, 0.2223810344533745, 0.1012285362903763 };
				const Vec3 f0 = Clamp01(p.f0), f90 = Clamp01(p.f90);
				const double s = std::clamp(strength, 0.0, 1.0);
				Vec3 average;
				for (int k = 0; k < 8; ++k) {
					const double mu = 0.5 * (kNodes[k] + 1.0);
					const Vec3 schlick = Schlick(f0, f90, mu);
					const Vec3 factor = FresnelFactor(e, f0, f90, mu);
					Vec3 f;
					for (int c = 0; c < 3; ++c) f[c] = schlick[c] * (1.0 + s * (factor[c] - 1.0));
					average += f * (kWeights[k] * mu);
				}
				SlabParameters out = p;
				out.f0 = Clamp01((average * 21.0 - f90) * (1.0 / 20.0));
				return out;
			}

			std::vector<KindRecordInput> ParameterInputs() const override {
				return { { "color82", 3, true, { 1.0, 1.0, 1.0, 0.0 } }, { "exponent", 1, false, { 5.0, 0.0, 0.0, 0.0 } } };
			}

			// parameters: the tint (white when absent) clamped to [0, 1] in ten bits a channel, the exponent (5) clamped to [1, 20].
			KindWords Encode(std::span<const double> p) const override {
				const auto at = [&](size_t i, float fallback) { return i < p.size() ? float(p[i]) : fallback; };
				const float exponent = (std::min)((std::max)(at(3, 5.0f), kF82MinExponent), kF82MaxExponent);
				return { 0u, EncodeTint(at(0, 1.0f), at(1, 1.0f), at(2, 1.0f)), std::bit_cast<uint32_t>(exponent), 0u, 0u, 0u, 0u, 0u };
			}

			KindPayload PayloadOf(const KindWords& w) const override {
				const auto channel = [&](uint32_t shift) { return double(float((w[1] >> shift) & 1023u) * (1.0f / 1023.0f)); };
				return { channel(0), channel(10), channel(20), double(std::bit_cast<float>(w[2])), 0, 0, 0, 0, 0, 0, 0, 0 };
			}

			std::vector<SurfaceExtension> ExampleExtensions() const override {
				return { MakeF82Extension({ 0.6, 0.8, 0.9 }), MakeF82Extension({ 0.2, 0.3, 0.5 }, 5.0), MakeF82Extension({ 0.9, 0.7, 0.5 }, 3.0) };
			}
		};

		// ---- INTERIOR (OP10.4) ----

		inline constexpr float kInteriorMaxCoefficient = 1.0e12f;

		// A non-negative coefficient in 16 bits: its float's bits 15-30, rounded (slabExtensionInterior.hlsli SlabInteriorEncodeCoefficient).
		uint32_t EncodeCoefficient(float x) {
			const float c = x > 0.0f ? (std::min)(x, kInteriorMaxCoefficient) : 0.0f; // NaN goes to 0, as HLSL's max(x, 0)
			return ((std::bit_cast<uint32_t>(c) + 0x4000u) >> 15) & 0xffffu;
		}
		double DecodeCoefficient(uint32_t code) { return double(std::bit_cast<float>((code & 0xffffu) << 15)); }

		class InteriorExtensionModel final : public ExtensionKindModel {
		public:
			ExtensionKind Id() const override { return static_cast<ExtensionKind>(kInteriorExtensionId); }
			std::string_view Name() const override { return "INTERIOR"; }
			std::string_view HlslType() const override { return "SlabExtensionInterior"; }
			std::string_view HlslInclude() const override { return "MaterialsShaders/include/slabExtensionInterior.hlsli"; }
			ExtensionInterface Interface() const override { return ExtensionInterface::Interior; }
			uint32_t Units() const override { return 1; }

			SurfaceInterior Interior(const SurfaceExtension& e) const override {
				SurfaceInterior m;
				m.sigmaA = { e.payload[0], e.payload[1], e.payload[2] };
				m.g = e.payload[3];
				m.sigmaS = { e.payload[4], e.payload[5], e.payload[6] };
				m.thinWalled = e.payload[7] > 0.5;
				m.hasVolume = !m.thinWalled; // OP10.9: what makes a closure's specular transmission thick
				return m;
			}

			std::vector<KindRecordInput> ParameterInputs() const override {
				return { { "absorption", 3, true, { 0.0, 0.0, 0.0, 0.0 } }, { "scattering", 3, true, { 0.0, 0.0, 0.0, 0.0 } },
					{ "anisotropy", 1, false, { 0.0, 0.0, 0.0, 0.0 } }, { "thin_walled", 1, false, { 0.0, 0.0, 0.0, 0.0 } } };
			}

			// parameters: sigma_a (3), sigma_s (3), g (clamped to [-1, 1]), thin-walled (set above 0.5).
			KindWords Encode(std::span<const double> p) const override {
				const auto at = [&](size_t i, float fallback) { return i < p.size() ? float(p[i]) : fallback; };
				const float g = (std::min)((std::max)(at(6, 0.0f), -1.0f), 1.0f);
				const uint32_t gCode = uint32_t(int32_t(std::floor(g * 32767.0f + 0.5f)) + 32767) & 0xffffu;
				const uint32_t thin = at(7, 0.0f) > 0.5f ? 1u : 0u;
				uint32_t c[6];
				for (size_t k = 0; k < 6; ++k) c[k] = EncodeCoefficient(at(k, 0.0f));
				return { thin | (gCode << 1), c[0] | (c[1] << 16), c[2] | (c[3] << 16), c[4] | (c[5] << 16), 0u, 0u, 0u, 0u };
			}

			KindPayload PayloadOf(const KindWords& w) const override {
				const double g = (double(int32_t((w[0] >> 1) & 0xffffu)) - 32767.0) / 32767.0;
				return { DecodeCoefficient(w[1]), DecodeCoefficient(w[1] >> 16), DecodeCoefficient(w[2]), g, DecodeCoefficient(w[2] >> 16),
					DecodeCoefficient(w[3]), DecodeCoefficient(w[3] >> 16), double(w[0] & 1u), 0, 0, 0, 0 };
			}

			std::vector<SurfaceExtension> ExampleExtensions() const override {
				SurfaceInterior skin;
				skin.sigmaA = { 30.0, 80.0, 150.0 };
				skin.sigmaS = { 900.0, 700.0, 500.0 };
				skin.g = 0.8;
				SurfaceInterior glass;
				glass.sigmaA = { 0.5, 0.1, 0.05 };
				SurfaceInterior leaf;
				leaf.sigmaA = { 400.0, 60.0, 500.0 };
				leaf.sigmaS = { 2000.0, 2000.0, 2000.0 };
				leaf.g = -0.2;
				leaf.thinWalled = true;
				return { MakeInteriorExtension(skin), MakeInteriorExtension(glass), MakeInteriorExtension(leaf, 0, 0.5) };
			}
		};

		// ---- DIFFUSE_TRANSMISSION (OP10.5) ----

		// A colour clamped to [0, 1] in ten bits a channel, red low (slabExtensionDiffuseTransmission.hlsli SlabDiffuseTransmissionEncodeColor).
		uint32_t EncodeColor10(float r, float g, float b) {
			const auto q = [](float x) { return uint32_t(std::floor(std::clamp(x, 0.0f, 1.0f) * 1023.0f + 0.5f)); };
			return q(r) | (q(g) << 10) | (q(b) << 20);
		}

		class DiffuseTransmissionExtensionModel final : public ExtensionKindModel {
		public:
			ExtensionKind Id() const override { return static_cast<ExtensionKind>(kDiffuseTransmissionExtensionId); }
			std::string_view Name() const override { return "DIFFUSE_TRANSMISSION"; }
			std::string_view HlslType() const override { return "SlabExtensionDiffuseTransmission"; }
			std::string_view HlslInclude() const override { return "MaterialsShaders/include/slabExtensionDiffuseTransmission.hlsli"; }
			ExtensionInterface Interface() const override { return ExtensionInterface::Interior; }
			uint32_t Units() const override { return 1; }

			// A thin sheet with no medium: the path continues outside, on the far side. Its diffuse transmission at full strength.
			SurfaceInterior Interior(const SurfaceExtension& e) const override {
				SurfaceInterior m;
				m.thinWalled = true;
				const double t = std::clamp(e.payload[3], 0.0, 1.0);
				m.diffuseTransmissionWeight = t;
				m.diffuseTransmission = Vec3{ e.payload[0], e.payload[1], e.payload[2] } * t;
				return m;
			}

			std::vector<KindRecordInput> ParameterInputs() const override {
				return { { "weight", 1, false, { 0.0, 0.0, 0.0, 0.0 } }, { "color", 3, true, { 1.0, 1.0, 1.0, 0.0 } } };
			}

			// parameters: the weight (0) clamped to [0, 1] as a unorm16, the colour (white) clamped to [0, 1] in ten bits a channel.
			KindWords Encode(std::span<const double> p) const override {
				const auto at = [&](size_t i, float fallback) { return i < p.size() ? float(p[i]) : fallback; };
				const uint32_t weight = uint32_t(std::floor(std::clamp(at(0, 0.0f), 0.0f, 1.0f) * 65535.0f + 0.5f));
				return { 0u, weight, EncodeColor10(at(1, 1.0f), at(2, 1.0f), at(3, 1.0f)), 0u, 0u, 0u, 0u, 0u };
			}

			KindPayload PayloadOf(const KindWords& w) const override {
				const auto channel = [&](uint32_t shift) { return double(float((w[2] >> shift) & 1023u) * (1.0f / 1023.0f)); };
				return { channel(0), channel(10), channel(20), double(float(w[1] & 0xffffu) * (1.0f / 65535.0f)), 0, 0, 0, 0, 0, 0, 0, 0 };
			}

			std::vector<SurfaceExtension> ExampleExtensions() const override {
				return { MakeDiffuseTransmissionExtension(0.5, { 0.4, 0.8, 0.2 }), MakeDiffuseTransmissionExtension(1.0, { 1.0, 1.0, 1.0 }),
					MakeDiffuseTransmissionExtension(0.3, { 0.9, 0.6, 0.3 }, 0, 0.5) };
			}
		};

		// ---- SUBSURFACE (OP10.6) ----

		// OpenPBR's conversion of one channel in float, as slabExtensionSubsurface.hlsli does it (SlabSubsurface.h's double twin is
		// SubsurfaceSingleScatteringAlbedo): van de Hulst's quadratic for s (the stable root), the reduced albedo 1 - s^2, the
		// similarity relation for g.
		float SubsurfaceAlbedoFloat(float A, float g) {
			const float a = std::clamp(A, 1.0e-3f, 1.0f);
			const float b = 1.139f + 1.17f * a;
			const float c = 1.0f - a;
			const float s = 2.0f * c / (b + std::sqrt((std::max)(b * b - 0.556f * c, 0.0f)));
			const float s2 = s * s;
			return std::clamp((1.0f - s2) / (1.0f - g * s2), 0.0f, 1.0f);
		}

		class SubsurfaceExtensionModel final : public ExtensionKindModel {
		public:
			ExtensionKind Id() const override { return static_cast<ExtensionKind>(kSubsurfaceExtensionId); }
			std::string_view Name() const override { return "SUBSURFACE"; }
			std::string_view HlslType() const override { return "SlabExtensionSubsurface"; }
			std::string_view HlslInclude() const override { return "MaterialsShaders/include/slabExtensionSubsurface.hlsli"; }
			ExtensionInterface Interface() const override { return ExtensionInterface::Interior; }
			uint32_t Units() const override { return 1; }
			// Weight 0: no subsurface lobe, the closure's diffuse as it is (D193 (b)).
			bool AbsentAtZeroWeight() const override { return true; }

			SurfaceInterior Interior(const SurfaceExtension& e) const override {
				SurfaceInterior m;
				m.sigmaA = { e.payload[0], e.payload[1], e.payload[2] };
				m.g = e.payload[3];
				m.sigmaS = { e.payload[4], e.payload[5], e.payload[6] };
				m.subsurfaceWeight = std::clamp(e.payload[7], 0.0, 1.0);
				for (int c = 0; c < 3; ++c) {
					const double t = m.sigmaA[c] + m.sigmaS[c];
					m.subsurfaceAlbedo[c] = t > 0.0 ? SubsurfaceMultipleScatteringAlbedo(m.sigmaS[c] / t, m.g) : 0.0;
				}
				return m;
			}

			std::vector<KindRecordInput> ParameterInputs() const override {
				return { { "weight", 1, false, { 0.0, 0.0, 0.0, 0.0 } }, { "color", 3, true, { 0.8, 0.8, 0.8, 0.0 } },
					{ "radius", 3, true, { 1.0, 0.5, 0.25, 0.0 } }, { "anisotropy", 1, false, { 0.0, 0.0, 0.0, 0.0 } } };
			}

			// parameters: weight (clamped to [0, 1], unorm9), colour A (3), mean free path (3, metres, floored at
			// kSubsurfaceMinMeanFreePath), g (clamped to +-kSubsurfaceMaxAnisotropy). Stored as INTERIOR's words, w a unorm9 in word 0's bits 17-25 (26-31 are the slot's strength).
			KindWords Encode(std::span<const double> p) const override {
				const auto at = [&](size_t i, float fallback) { return i < p.size() ? float(p[i]) : fallback; };
				const float w = std::clamp(at(0, 0.0f), 0.0f, 1.0f);
				const float g = std::clamp(at(7, 0.0f), -float(kSubsurfaceMaxAnisotropy), float(kSubsurfaceMaxAnisotropy));
				uint32_t a[3], sc[3];
				for (size_t k = 0; k < 3; ++k) {
					const float albedo = SubsurfaceAlbedoFloat(at(1 + k, 0.8f), g);
					const float sigmaT = 1.0f / (std::max)(at(4 + k, k == 0 ? 1.0f : (k == 1 ? 0.5f : 0.25f)), float(kSubsurfaceMinMeanFreePath));
					const float sigmaS = albedo * sigmaT;
					sc[k] = EncodeCoefficient(sigmaS);
					a[k] = EncodeCoefficient(sigmaT - sigmaS);
				}
				const uint32_t gCode = uint32_t(int32_t(std::floor(g * 32767.0f + 0.5f)) + 32767) & 0xffffu;
				const uint32_t wCode = uint32_t(std::floor(w * 511.0f + 0.5f)) & 0x1ffu;
				return { (gCode << 1) | (wCode << 17), a[0] | (a[1] << 16), a[2] | (sc[0] << 16), sc[1] | (sc[2] << 16), 0u, 0u, 0u, 0u };
			}

			KindPayload PayloadOf(const KindWords& w) const override {
				const double g = (double(int32_t((w[0] >> 1) & 0xffffu)) - 32767.0) / 32767.0;
				return { DecodeCoefficient(w[1]), DecodeCoefficient(w[1] >> 16), DecodeCoefficient(w[2]), g, DecodeCoefficient(w[2] >> 16),
					DecodeCoefficient(w[3]), DecodeCoefficient(w[3] >> 16), double(float((w[0] >> 17) & 0x1ffu) * (1.0f / 511.0f)), 0, 0, 0, 0 };
			}

			std::vector<SurfaceExtension> ExampleExtensions() const override {
				// Skin-like (OpenPBR's default radius scale, millimetres), a pale wax at g 0.5, a half-weight jade, strength 0.5.
				return { MakeSubsurfaceExtension(1.0, { 0.8, 0.5, 0.35 }, { 0.004, 0.002, 0.001 }, 0.0),
					MakeSubsurfaceExtension(0.8, { 0.9, 0.85, 0.7 }, { 0.02, 0.015, 0.01 }, 0.5),
					MakeSubsurfaceExtension(0.5, { 0.4, 0.8, 0.5 }, { 0.05, 0.08, 0.05 }, -0.2, 0, 0.5) };
			}
		};

		// ---- SPECULAR_TRANSMISSION (OP10.9) ----

		class SpecularTransmissionExtensionModel final : public ExtensionKindModel {
		public:
			ExtensionKind Id() const override { return static_cast<ExtensionKind>(kSpecularTransmissionExtensionId); }
			std::string_view Name() const override { return "SPECULAR_TRANSMISSION"; }
			std::string_view HlslType() const override { return "SlabExtensionSpecularTransmission"; }
			std::string_view HlslInclude() const override { return "MaterialsShaders/include/slabExtensionSpecularTransmission.hlsli"; }
			ExtensionInterface Interface() const override { return ExtensionInterface::Interior; }
			uint32_t Units() const override { return 1; }

			// Thin-walled unless the closure's INTERIOR gives it a volume (the fold decides): no medium of its own.
			SurfaceInterior Interior(const SurfaceExtension& e) const override {
				SurfaceInterior m;
				const double t = std::clamp(e.payload[3], 0.0, 1.0);
				m.specularTransmissionWeight = t;
				m.specularTransmission = Vec3{ e.payload[0], e.payload[1], e.payload[2] } * t;
				m.dispersion = e.payload[4];
				return m;
			}

			std::vector<KindRecordInput> ParameterInputs() const override {
				return { { "weight", 1, false, { 0.0, 0.0, 0.0, 0.0 } }, { "color", 3, true, { 1.0, 1.0, 1.0, 0.0 } },
					{ "dispersion", 1, false, { 0.0, 0.0, 0.0, 0.0 } } };
			}

			// parameters: the weight (0) clamped to [0, 1] as a unorm16, the colour (white) in ten bits a channel, the dispersion (0)
			// in sixteenths clamped to [0, 31] (bits 16-20 of word 1).
			KindWords Encode(std::span<const double> p) const override {
				const auto at = [&](size_t i, float fallback) { return i < p.size() ? float(p[i]) : fallback; };
				const uint32_t weight = uint32_t(std::floor(std::clamp(at(0, 0.0f), 0.0f, 1.0f) * 65535.0f + 0.5f));
				const uint32_t dispersion = uint32_t(std::floor(std::clamp(at(4, 0.0f), 0.0f, 31.0f / 16.0f) * 16.0f + 0.5f));
				return { 0u, weight | (dispersion << 16), EncodeColor10(at(1, 1.0f), at(2, 1.0f), at(3, 1.0f)), 0u, 0u, 0u, 0u, 0u };
			}

			KindPayload PayloadOf(const KindWords& w) const override {
				const auto channel = [&](uint32_t shift) { return double(float((w[2] >> shift) & 1023u) * (1.0f / 1023.0f)); };
				return { channel(0), channel(10), channel(20), double(float(w[1] & 0xffffu) * (1.0f / 65535.0f)),
					double(float((w[1] >> 16) & 31u) * (1.0f / 16.0f)), 0, 0, 0, 0, 0, 0, 0 };
			}

			std::vector<SurfaceExtension> ExampleExtensions() const override {
				return { MakeSpecularTransmissionExtension(1.0, { 1.0, 1.0, 1.0 }), MakeSpecularTransmissionExtension(0.6, { 0.9, 0.5, 0.3 }, 0.5),
					MakeSpecularTransmissionExtension(0.8, { 0.7, 0.9, 1.0 }, 1.0, 0, 0.5) };
			}
		};

		const ThinFilmExtensionModel kThinFilm;
		const AnisotropyExtensionModel kAnisotropy;
		const F82ExtensionModel kF82;
		const InteriorExtensionModel kInterior;
		const DiffuseTransmissionExtensionModel kDiffuseTransmission;
		const SubsurfaceExtensionModel kSubsurface;
		const SpecularTransmissionExtensionModel kSpecularTransmission;

	} // namespace

	Vec3 ThinFilmFresnel(double eta2, double thicknessNm, Vec3 baseF0, double cosTheta1) {
		const double outside = 1.0;
		const double t = std::clamp(thicknessNm / 0.03, 0.0, 1.0);
		const double iridescenceIor = outside + (eta2 - outside) * (t * t * (3.0 - 2.0 * t));
		const double c1 = std::clamp(cosTheta1, 0.0, 1.0);
		const double sinTheta2Sq = (outside / iridescenceIor) * (outside / iridescenceIor) * (1.0 - c1 * c1);
		const double cosTheta2Sq = 1.0 - sinTheta2Sq;
		if (cosTheta2Sq < 0.0) return Splat(1.0);
		const double cosTheta2 = std::sqrt(cosTheta2Sq);
		const double r0 = IorToFresnel0(iridescenceIor, outside);
		const double r12 = SchlickScalar(r0, c1);
		const double t121 = 1.0 - r12;
		const double phi12 = iridescenceIor < outside ? kPi : 0.0;
		const double phi21 = kPi - phi12;
		Vec3 r23, phi23;
		for (int c = 0; c < 3; ++c) {
			const double f = std::clamp(baseF0[c], 0.0, 0.9999);
			const double sqrtF0 = std::sqrt(f);
			const double baseIor = (1.0 + sqrtF0) / (1.0 - sqrtF0);
			r23[c] = SchlickScalar(IorToFresnel0(baseIor, iridescenceIor), cosTheta2);
			phi23[c] = baseIor < iridescenceIor ? kPi : 0.0;
		}
		const double opd = 2.0 * iridescenceIor * thicknessNm * cosTheta2;
		const Vec3 phi = Splat(phi21) + phi23;
		Vec3 r123, rs, i, cm;
		for (int c = 0; c < 3; ++c) {
			r123[c] = std::clamp(r12 * r23[c], 1.0e-5, 0.9999);
			rs[c] = t121 * t121 * r23[c] / (1.0 - r123[c]);
			i[c] = r12 + rs[c];
			cm[c] = rs[c] - t121;
		}
		for (int m = 1; m <= 2; ++m) {
			const Vec3 sm = EvalSensitivity(double(m) * opd, phi * double(m)) * 2.0;
			for (int c = 0; c < 3; ++c) {
				cm[c] *= std::sqrt(r123[c]);
				i[c] += cm[c] * sm[c];
			}
		}
		return { (std::max)(i.x, 0.0), (std::max)(i.y, 0.0), (std::max)(i.z, 0.0) };
	}

	std::array<double, 2> AnisotropicAlphas(double alpha, double anisotropy) {
		const double a = std::clamp(anisotropy, 0.0, 1.0);
		const double ab = std::clamp(alpha, 1.0e-3, 1.0);
		return { ab + (1.0 - ab) * a * a, ab };
	}

	const ExtensionKindModel& ThinFilmExtension() { return kThinFilm; }
	const ExtensionKindModel& AnisotropyExtension() { return kAnisotropy; }
	const ExtensionKindModel& F82Extension() { return kF82; }
	const ExtensionKindModel& InteriorExtension() { return kInterior; }

	SurfaceExtension MakeInteriorExtension(const SurfaceInterior& interior, uint32_t closure, double strength) {
		SurfaceExtension e;
		e.kind = kInterior.Id();
		e.payload = kInterior.PayloadOf(kInterior.Encode(std::vector<double>{ interior.sigmaA.x, interior.sigmaA.y, interior.sigmaA.z,
			interior.sigmaS.x, interior.sigmaS.y, interior.sigmaS.z, interior.g, interior.thinWalled ? 1.0 : 0.0 }));
		e.closure = closure;
		e.strength = strength;
		return e;
	}

	const ExtensionKindModel& DiffuseTransmissionExtension() { return kDiffuseTransmission; }

	SurfaceExtension MakeDiffuseTransmissionExtension(double weight, Vec3 color, uint32_t closure, double strength) {
		SurfaceExtension e;
		e.kind = kDiffuseTransmission.Id();
		e.payload = kDiffuseTransmission.PayloadOf(kDiffuseTransmission.Encode(std::vector<double>{ weight, color.x, color.y, color.z }));
		e.closure = closure;
		e.strength = strength;
		return e;
	}

	const ExtensionKindModel& SubsurfaceExtension() { return kSubsurface; }

	SurfaceExtension MakeSubsurfaceExtension(double weight, Vec3 albedo, Vec3 meanFreePath, double g, uint32_t closure, double strength) {
		SurfaceExtension e;
		e.kind = kSubsurface.Id();
		e.payload = kSubsurface.PayloadOf(kSubsurface.Encode(std::vector<double>{ weight, albedo.x, albedo.y, albedo.z, meanFreePath.x, meanFreePath.y,
			meanFreePath.z, g }));
		e.closure = closure;
		e.strength = strength;
		return e;
	}

	const ExtensionKindModel& SpecularTransmissionExtension() { return kSpecularTransmission; }

	SurfaceExtension MakeSpecularTransmissionExtension(double weight, Vec3 color, double dispersion, uint32_t closure, double strength) {
		SurfaceExtension e;
		e.kind = kSpecularTransmission.Id();
		e.payload = kSpecularTransmission.PayloadOf(kSpecularTransmission.Encode(std::vector<double>{ weight, color.x, color.y, color.z, dispersion }));
		e.closure = closure;
		e.strength = strength;
		return e;
	}

	SurfaceInterior ScaledInterior(const SurfaceExtension& e) {
		SurfaceInterior m = KindOf(e).Interior(e);
		const double s = std::clamp(e.strength, 0.0, 1.0);
		m.sigmaA = m.sigmaA * s;
		m.sigmaS = m.sigmaS * s;
		m.diffuseTransmission = m.diffuseTransmission * s;
		m.diffuseTransmissionWeight *= s;
		m.subsurfaceWeight *= s; // A is the medium's colour: the strength thins the medium, not its albedo
		m.specularTransmission = m.specularTransmission * s;
		m.specularTransmissionWeight *= s;
		return m;
	}

	Vec3 F82Fresnel(Vec3 f0, Vec3 f90, Vec3 tint, double exponent, double mu) {
		const double x = std::clamp(mu, 0.0, 1.0);
		const double m = 1.0 - x;
		const double m6 = (m * m * m) * (m * m * m);
		const double general = std::pow(m, exponent);
		const Vec3 a = F82Weight(f0, f90, tint, exponent);
		Vec3 f;
		for (int c = 0; c < 3; ++c) f[c] = f0[c] + (f90[c] - f0[c]) * general - a[c] * x * m6;
		return f;
	}

	SurfaceExtension MakeF82Extension(Vec3 tint, double exponent, uint32_t closure, double strength) {
		SurfaceExtension e;
		e.kind = kF82.Id();
		e.payload = kF82.PayloadOf(kF82.Encode(std::vector<double>{ tint.x, tint.y, tint.z, exponent }));
		e.closure = closure;
		e.strength = strength;
		return e;
	}

	SurfaceExtension MakeThinFilmExtension(double factor, double thicknessNm, double ior, uint32_t closure, double strength) {
		SurfaceExtension e;
		e.kind = kThinFilm.Id();
		e.payload = kThinFilm.PayloadOf(kThinFilm.Encode(std::vector<double>{ factor, thicknessNm, ior }));
		e.closure = closure;
		e.strength = strength;
		return e;
	}

	SurfaceExtension MakeAnisotropyExtension(double anisotropy, Vec3 direction, uint32_t closure, double strength) {
		SurfaceExtension e;
		e.kind = kAnisotropy.Id();
		e.payload = kAnisotropy.PayloadOf(kAnisotropy.Encode(std::vector<double>{ anisotropy, direction.x, direction.y, direction.z }));
		e.closure = closure;
		e.strength = strength;
		return e;
	}

} // namespace slab
