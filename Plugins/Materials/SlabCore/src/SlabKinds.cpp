#include "SlabCore/SlabKinds.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <functional>
#include <mutex>
#include <stdexcept>

#include "SlabCore/SlabDielectric.h"
#include "SlabCore/SlabSurface.h"
#include "SlabKindMath.h"

namespace slab {

	using namespace detail;

	namespace {

		Vec3 PayloadVec3(const KindPayload& p, size_t row) { return { p[row * 4 + 0], p[row * 4 + 1], p[row * 4 + 2] }; }
		double PayloadW(const KindPayload& p, size_t row) { return p[row * 4 + 3]; }
		void PutRow(KindPayload& p, size_t row, Vec3 xyz, double w) {
			p[row * 4 + 0] = xyz.x;
			p[row * 4 + 1] = xyz.y;
			p[row * 4 + 2] = xyz.z;
			p[row * 4 + 3] = w;
		}

		thread_local bool g_transmissionInside = false;

		// Specular transmission (OP10.9; slabClosureSlab.hlsli SlabClosureSlabSpecularTransmission): the interface's IOR from the
		// mean F0 (W229), its roughness and alpha, and the reflection's albedo E_spec(mu_v) outside.
		struct SpecularInterface {
			double ior = 1.5;
			double roughness = 1.0;
			double alpha = 1.0;
		};
		SpecularInterface InterfaceOf(const SlabTables& t, const SlabParameters& p) {
			SpecularInterface i;
			const Vec3 f0 = Clamp01(p.f0);
			i.ior = DielectricIorFromF0((f0.x + f0.y + f0.z) / 3.0);
			i.roughness = std::clamp(p.roughness, t.minRoughness, 1.0);
			i.alpha = Alpha(t, p.roughness);
			return i;
		}
		// Inside a thick closure's object: the bare interface at 1 / ior, reflection and refraction each over E_R + E_T there (the
		// albedo tables' compensation: together they carry all the energy).
		SurfaceResponse InsideResponse(const SpecularInterface& i, Vec3 l, Vec3 v) {
			SurfaceResponse r;
			if (v.z <= 0.0) return r;
			const double eta = 1.0 / i.ior;
			const double total = (std::max)(LookupDielectric(BakedDielectricTables(), i.roughness, eta, v.z).Sum(), 1.0e-6);
			const DielectricResponse d = EvaluateDielectric(i.alpha, eta, l, v);
			r.specular = Splat(d.reflection / total);
			r.transmission = Splat(d.transmission / total);
			return r;
		}

		// The slab BSDF (slabClosureSlab.hlsli): GGX with Kulla and Conty's reciprocal multiple-scattering compensation over EON
		// scaled by the specular's energy complement at both directions.
		class SlabClosureKindModel final : public ClosureKindModel {
		public:
			ClosureKind Id() const override { return ClosureKind::Slab; }
			std::string_view Name() const override { return "SLAB"; }
			std::string_view HlslType() const override { return "SlabClosureSlab"; }
			std::string_view HlslInclude() const override { return "slabClosureSlab.hlsli"; }
			std::vector<SurfaceClosure> ExampleClosures() const override {
				SlabParameters dielectric;
				dielectric.diffuseAlbedo = { 0.6, 0.3, 0.2 };
				dielectric.f0 = Splat(0.04);
				dielectric.roughness = 0.4;
				SlabParameters metal;
				metal.diffuseAlbedo = Splat(0.0);
				metal.f0 = { 0.95, 0.64, 0.54 };
				metal.roughness = 0.7;
				SlabParameters eon;
				eon.diffuseAlbedo = { 0.8, 0.7, 0.5 };
				eon.f0 = Splat(0.04);
				eon.roughness = 0.6;
				eon.diffuseRoughness = 0.8;
				// A leaf (OP10.5): half of its diffuse goes through the surface, colour (0.5, 0.8, 0.25) (DIFFUSE_TRANSMISSION folded:
				// FoldDiffuseTransmission takes rho_t = weight * colour).
				SlabParameters leaf;
				leaf.diffuseAlbedo = { 0.35, 0.6, 0.2 };
				leaf.f0 = Splat(0.04);
				leaf.roughness = 0.45;
				return { MakeSlabClosure(dielectric), MakeSlabClosure(metal), MakeSlabClosure(eon),
					FoldDiffuseTransmission(MakeSlabClosure(leaf), 0.5, { 0.25, 0.4, 0.125 }) };
			}

			// Diffuse transmission (OP10.5): a closure whose payload carries a transmission albedo rho_t (SlabClosureTransmission)
			// transmits it Lambertian across the surface, scaled as the diffuse is by the specular's energy complement at both
			// directions (l's taken at |mu_l|): f_t = rho_t / pi (1 - E(mu_v)) (1 - E(|mu_l|)) / (1 - E_avg), so its albedo is
			// rho_t (1 - E(mu_v)) and it is reciprocal between the sides.
			bool Transmits() const override { return true; }

			SurfaceResponse EvaluateLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
				SurfaceResponse r;
				const SlabSpecularTransmission st = SlabClosureSpecularTransmission(c);
				if (MaxComponent(st.albedo) > 0.0) {
					const SlabParameters p = SlabClosureParameters(c);
					const SpecularInterface i = InterfaceOf(t, p);
					if (!st.thin && g_transmissionInside) return InsideResponse(i, l, v);
					if (l.z < 0.0 && v.z > 0.0) {
						// Outside: the reflection's complement at v, (1 - E_spec(mu_v)) t c, crosses with the shape of the dielectric's
						// transmission, normalised by its albedo: f_T / E_T (thick) or the GGX reflection mirrored under the
						// surface over its albedo Ess (thin-walled: the two interfaces' refractions cancel, the roughness stays).
						const Vec3 f0 = Clamp01(p.f0), f90 = Clamp01(p.f90);
						const Vec3 complement = Splat(1.0) - SpecularAlbedo(f0, f90, LookupGgx(t, p.roughness, v.z), LookupGgxAverage(t, p.roughness));
						double shape = 0.0;
						if (st.thin) {
							const Vec3 lm{ l.x, l.y, -l.z };
							const Vec3 h = Normalize(lm + v);
							const double g2 = SmithG2HeightCorrelated(i.alpha, lm.z, v.z);
							shape = GgxD(i.alpha, h.z) * g2 / (4.0 * lm.z * v.z) / (std::max)(LookupGgx(t, p.roughness, v.z).Ess(), 1.0e-6);
						} else {
							const double et = LookupDielectric(BakedDielectricTables(), i.roughness, i.ior, v.z).transmission;
							shape = EvaluateDielectric(i.alpha, i.ior, l, v).transmission / (std::max)(et, 1.0e-6);
						}
						r.transmission = st.albedo * complement * shape;
						return r;
					}
				}
				if (l.z < 0.0 && v.z > 0.0) {
					const Vec3 rho = SlabClosureTransmission(c);
					if (MaxComponent(rho) <= 0.0) return r;
					const SlabParameters p = SlabClosureParameters(c);
					const Vec3 f0 = Clamp01(p.f0), f90 = Clamp01(p.f90);
					const GgxAlbedoTerms ggxAverage = LookupGgxAverage(t, p.roughness);
					const Vec3 average = LookupSpecularAverage(t, f0, f90, p.roughness);
					const Vec3 averageComplement = { (std::max)(1.0 - average.x, 1.0e-6), (std::max)(1.0 - average.y, 1.0e-6), (std::max)(1.0 - average.z, 1.0e-6) };
					r.transmission = rho * kInvPi * (Splat(1.0) - SpecularAlbedo(f0, f90, LookupGgx(t, p.roughness, -l.z), ggxAverage))
						* (Splat(1.0) - SpecularAlbedo(f0, f90, LookupGgx(t, p.roughness, v.z), ggxAverage)) / averageComplement;
					return r;
				}
				if (l.z <= 0.0 || v.z <= 0.0) return r;
				const SlabParameters p = SlabClosureParameters(c);
				const double alpha = Alpha(t, p.roughness);
				const Vec3 f0 = Clamp01(p.f0), f90 = Clamp01(p.f90);
				const GgxAlbedoTerms ggxL = LookupGgx(t, p.roughness, l.z);
				const GgxAlbedoTerms ggxV = LookupGgx(t, p.roughness, v.z);
				const GgxAlbedoTerms ggxAverage = LookupGgxAverage(t, p.roughness);
				// Specular: D G2 F / (4 mu_l mu_v) plus the compensation lobe F_ms f_ms(l, v), both reciprocal.
				const Vec3 h = Normalize(l + v);
				const double g2 = 1.0 / (1.0 + Lambda(alpha, l.z) + Lambda(alpha, v.z));
				r.specular = Schlick(f0, f90, Dot(l, h)) * (GgxDLocal(alpha, h) * g2 / (4.0 * l.z * v.z))
					+ MultipleScatteringFresnel(f0, f90, ggxAverage) * MultipleScatteringShape(ggxL, ggxV, ggxAverage);
				// Diffuse: EON scaled by the specular's energy complement at both directions.
				const double sigma = std::clamp(p.diffuseRoughness, 0.0, 1.0);
				const Vec3 rho = p.diffuseAlbedo;
				const double fonA = 1.0 / (1.0 + (0.5 - 2.0 / (3.0 * kPi)) * sigma);
				const double s = Dot(l, v) - l.z * v.z;
				const double sOverT = s > 0.0 ? s / (std::max)((std::max)(l.z, v.z), 1.0e-12) : s;
				Vec3 eon = rho * (kInvPi * fonA * (1.0 + sigma * sOverT));
				const double fonAverage = FonAverage(sigma);
				const double averageComplement = 1.0 - fonAverage;
				if (averageComplement > 1.0e-6) {
					const double fonL = LookupFon(t, sigma, l.z), fonV = LookupFon(t, sigma, v.z);
					const Vec3 multipleAlbedo = rho * rho * fonAverage / (Splat(1.0) - rho * averageComplement);
					eon += multipleAlbedo * (kInvPi * (1.0 - fonL) * (1.0 - fonV) / averageComplement);
				}
				const Vec3 average = LookupSpecularAverage(t, f0, f90, p.roughness);
				const Vec3 averageComplementSpec = { (std::max)(1.0 - average.x, 1.0e-6), (std::max)(1.0 - average.y, 1.0e-6), (std::max)(1.0 - average.z, 1.0e-6) };
				r.diffuse = eon * (Splat(1.0) - SpecularAlbedo(f0, f90, ggxL, ggxAverage)) * (Splat(1.0) - SpecularAlbedo(f0, f90, ggxV, ggxAverage))
					/ averageComplementSpec;
				return r;
			}

			SurfaceResponse Albedo(const SlabTables& t, const SurfaceClosure& c, double muV) const override {
				SurfaceResponse r;
				if (muV <= 0.0) return r;
				const SlabParameters p = SlabClosureParameters(c);
				const Vec3 f0 = Clamp01(p.f0), f90 = Clamp01(p.f90);
				const Vec3 specular = SpecularAlbedo(f0, f90, LookupGgx(t, p.roughness, muV), LookupGgxAverage(t, p.roughness));
				r.specular = specular;
				// EON's own albedo is exact: rho E_FON(mu_v) + rho_ms (1 - E_FON(mu_v)). The specular complement at L is replaced
				// by its average, which is exact when the diffuse is Lambertian in L.
				const double sigma = std::clamp(p.diffuseRoughness, 0.0, 1.0);
				const Vec3 rho = p.diffuseAlbedo;
				const double fonAverage = FonAverage(sigma);
				const double averageComplement = 1.0 - fonAverage;
				const double fonV = LookupFon(t, sigma, muV);
				Vec3 eon = rho * fonV;
				if (averageComplement > 1.0e-6) {
					eon += rho * rho * fonAverage / (Splat(1.0) - rho * averageComplement) * (1.0 - fonV);
				}
				r.diffuse = eon * (Splat(1.0) - specular);
				r.transmission = SlabClosureTransmission(c) * (Splat(1.0) - specular);
				const SlabSpecularTransmission st = SlabClosureSpecularTransmission(c);
				if (MaxComponent(st.albedo) > 0.0) {
					r.transmission = st.albedo * (Splat(1.0) - specular);
					if (!st.thin && g_transmissionInside) {
						const SpecularInterface i = InterfaceOf(t, p);
						const DielectricAlbedo e = LookupDielectric(BakedDielectricTables(), i.roughness, 1.0 / i.ior, muV);
						const double total = (std::max)(e.Sum(), 1.0e-6);
						r = SurfaceResponse{};
						r.specular = Splat(e.reflection / total);
						r.transmission = Splat(e.transmission / total);
					}
				}
				return r;
			}

			SurfaceResponse AverageAlbedo(const SlabTables& t, const SurfaceClosure& c) const override {
				const SlabParameters p = SlabClosureParameters(c);
				const Vec3 average = LookupSpecularAverage(t, Clamp01(p.f0), Clamp01(p.f90), p.roughness);
				const LobeValues a = AverageLobeAlbedo(p, average);
				const SlabSpecularTransmission st = SlabClosureSpecularTransmission(c);
				const Vec3 rho = MaxComponent(st.albedo) > 0.0 ? st.albedo : SlabClosureTransmission(c);
				return { a.diffuse, a.specular, rho * (Splat(1.0) - Clamp01(average)) };
			}

			bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const override {
				if (lobe == kTransmissionLobe) return MaxComponent(SlabClosureTransmission(c)) > 0.0 || MaxComponent(SlabClosureSpecularTransmission(c).albedo) > 0.0;
				return lobe == kSpecularLobe || (lobe == kDiffuseLobe && MaxComponent(PayloadVec3(c.payload, 0)) > 0.0);
			}

			// The specular: a visible-normal GGX reflection (Heitz 2018: AlbedoThroughput's fixed points are this mapping's; the surface's
			// sampler draws a Slab closure's specular by bounded spherical caps instead, SlabSurfaceModel::Sample), whose density is positive wherever the compensation lobe is, so it
			// samples f_ms too (unbiased; a cosine share in the mixture made AlbedoThroughput's nine fixed points miss covered
			// albedos by 5-8%, OP9.3b). The diffuse: cosine.
			Vec3 SampleLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 v, double u0, double u1, uint32_t lobe) const override {
				if (lobe == kTransmissionLobe) {
					// Specular transmission (OP10.9): a visible normal refracted (thick; none under total internal reflection, a sample of
					// no contribution: the lobe's density is defective there), or the mirrored reflection (thin-walled).
					const SlabSpecularTransmission st = SlabClosureSpecularTransmission(c);
					if (MaxComponent(st.albedo) > 0.0) {
						const SpecularInterface i = InterfaceOf(t, SlabClosureParameters(c));
						if (st.thin) {
							const Vec3 h = SampleGgxVisibleNormal(v, i.alpha, u0, u1);
							const Vec3 l = h * (2.0 * Dot(v, h)) - v;
							return { l.x, l.y, -l.z };
						}
						Vec3 l;
						const double eta = g_transmissionInside ? 1.0 / i.ior : i.ior;
						return SampleDielectricTransmission(i.alpha, eta, v, u0, u1, l) ? l : Vec3{ 0.0, 0.0, 0.0 };
					}
				}
				if (lobe == kSpecularLobe) {
					const Vec3 h = SampleGgxVisibleNormal(v, Alpha(t, PayloadW(c.payload, 0)), u0, u1);
					return h * (2.0 * Dot(v, h)) - v;
				}
				const Vec3 l = SampleCosine(u0, u1);
				return lobe == kTransmissionLobe ? Vec3{ l.x, l.y, -l.z } : l;
			}

			double PdfLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v, uint32_t lobe) const override {
				if (lobe == kSpecularLobe) return GgxReflectionPdf(Alpha(t, PayloadW(c.payload, 0)), l, v);
				if (lobe == kTransmissionLobe) {
					const SlabSpecularTransmission st = SlabClosureSpecularTransmission(c);
					if (MaxComponent(st.albedo) > 0.0) {
						const SpecularInterface i = InterfaceOf(t, SlabClosureParameters(c));
						if (st.thin) return l.z < 0.0 ? GgxReflectionPdf(i.alpha, { l.x, l.y, -l.z }, v) : 0.0;
						return DielectricTransmissionPdf(i.alpha, g_transmissionInside ? 1.0 / i.ior : i.ior, l, v);
					}
					return (std::max)(-l.z, 0.0) * kInvPi;
				}
				return (std::max)(l.z, 0.0) * kInvPi;
			}

			ClosureShape Shape(const SlabTables& t, const SurfaceClosure& c) const override {
				ClosureShape shape;
				shape.roughness = std::clamp(PayloadW(c.payload, 0), t.minRoughness, 1.0);
				shape.diffuseColor = PayloadVec3(c.payload, 0);
				shape.specularColor = Clamp01(PayloadVec3(c.payload, 1));
				return shape;
			}

			double GuideInverseEss(const SlabTables& t, const SurfaceClosure& c, double muV) const override {
				return 1.0 / (std::max)(LookupGgx(t, PayloadW(c.payload, 0), muV).Ess(), 1.0e-6);
			}
		};

		// The dielectric cover (slabCoverDielectric.hlsli): tau(mu) = (1 - E_c(mu)) T(1)^(1 / mu_inside), the interreflection
		// from SlabCompose.h CoverInterreflection.
		class DielectricCoverKindModel final : public CoverKindModel {
		public:
			CoverKind Id() const override { return CoverKind::Dielectric; }
			std::string_view Name() const override { return "DIELECTRIC"; }
			std::string_view HlslType() const override { return "SlabCoverDielectric"; }
			std::string_view HlslInclude() const override { return "slabCoverDielectric.hlsli"; }
			std::vector<SurfaceCover> ExampleCovers() const override {
				DielectricCoverParameters clear;
				clear.transmittance = Splat(0.8);
				clear.roughness = 0.2;
				DielectricCoverParameters tinted;
				tinted.transmittance = { 0.9, 0.7, 0.5 };
				tinted.roughness = 0.5;
				return { MakeDielectricCover(clear, 1.0), MakeDielectricCover(tinted, 1.0) };
			}

			Vec3 Transmission(const SlabTables& t, const SurfaceCover& c, double mu) const override {
				const DielectricCoverParameters p = DielectricCoverParametersOf(c);
				const double m = std::clamp(mu, 1.0e-6, 1.0);
				const Vec3 reflected = SpecularAlbedo(Clamp01(p.f0), Clamp01(p.f90), LookupGgx(t, p.roughness, m), LookupGgxAverage(t, p.roughness));
				const double ior = IorCapped((p.f0.x + p.f0.y + p.f0.z) / 3.0);
				const double inside = (std::max)(std::sqrt((std::max)(0.0, 1.0 - (1.0 - m * m) / (ior * ior))), 1.0e-6);
				return Clamp01(Splat(1.0) - reflected) * PowVec(Clamp01(p.transmittance), 1.0 / inside);
			}

			CoverScale Interreflection(const SlabTables& t, const SurfaceCover& c, Vec3 belowDiffuse, Vec3 belowSpecular) const override {
				const DielectricCoverParameters p = DielectricCoverParametersOf(c);
				const Vec3 average = LookupSpecularAverage(t, Clamp01(p.f0), Clamp01(p.f90), p.roughness);
				CoverScale g = CoverInterreflection(average, IorCapped((p.f0.x + p.f0.y + p.f0.z) / 3.0), p.transmittance, belowDiffuse, belowSpecular);
				// OpenPBR coat_darkening: lerp(1, scale, darkening) on what lies beneath (slabCoverDielectric.hlsli).
				const double d = std::clamp(p.darkening, 0.0, 1.0);
				g.diffuse = Splat(1.0) + (g.diffuse - Splat(1.0)) * d;
				g.specular = Splat(1.0) + (g.specular - Splat(1.0)) * d;
				return g;
			}

			double Roughness(const SlabTables&, const SurfaceCover& c) const override { return PayloadW(c.payload, 0); }

			// One crossing each way at the mean: (1 - E_avg) T(1)^2, as SlabCompose's deeper covers.
			Vec3 MeanRoundTrip(const SlabTables& t, const SurfaceCover& c) const override {
				const DielectricCoverParameters p = DielectricCoverParametersOf(c);
				const Vec3 t2 = Clamp01(p.transmittance) * Clamp01(p.transmittance);
				const Vec3 crossing = (Splat(1.0) - Clamp01(LookupSpecularAverage(t, Clamp01(p.f0), Clamp01(p.f90), p.roughness))) * t2;
				return crossing * crossing;
			}
		};

		// The sheen LTC in a frame turned about z so that v has no y component (OpenPBR's view-aligned basis): (cos, sin) of
		// v's azimuth.
		void ViewAzimuth(Vec3 v, double& c, double& s) {
			const double len = std::sqrt(v.x * v.x + v.y * v.y);
			c = len > 1.0e-12 ? v.x / len : 1.0;
			s = len > 1.0e-12 ? v.y / len : 0.0;
		}

		// Where the table holds no lobe (its zero entries, where R is 0 too) the lobe is taken as empty and samples the cosine.
		constexpr double kFuzzMinAInv = 1.0e-4;

		// D_LTC(l) for the view-aligned direction l: the clamped cosine of M^-1 l over pi, times the Jacobian
		// det(M^-1) / |M^-1 l|^3 (IBL.hlsli OpenPBRFuzzEvaluateLTC).
		double FuzzLtcDensity(const FuzzLtc& ltc, Vec3 l) {
			const Vec3 o = { ltc.aInv * l.x + ltc.bInv * l.z, ltc.aInv * l.y, l.z };
			const double len = Length(o);
			if (len <= 0.0) return 0.0;
			const double jacobian = ltc.aInv * ltc.aInv / (std::max)(len * len * len, 1.0e-6);
			return (std::max)(o.z / len, 0.0) * kInvPi * jacobian;
		}

		class FuzzClosureKindModel final : public ClosureKindModel {
		public:
			ClosureKind Id() const override { return ClosureKind::Fuzz; }
			std::string_view Name() const override { return "FUZZ"; }
			std::string_view HlslType() const override { return "SlabClosureFuzz"; }
			std::string_view HlslInclude() const override { return "slabClosureFuzz.hlsli"; }
			std::vector<SurfaceClosure> ExampleClosures() const override {
				return { MakeFuzzClosure({ Splat(0.9), 0.5 }), MakeFuzzClosure({ { 1.0, 0.6, 0.3 }, 0.3 }) };
			}

			// The reciprocal lobe (f(l, v) + f(v, l)) / 2 of the LTC lobe f(l, v) = R(mu_v) D_v(l) / mu_l, D_v the LTC density
			// in v's azimuth frame (the LTC lobe alone is not reciprocal, 0.22 of the response at
			// the worst pair). Its directional albedo is A = (R + X) / 2 (SlabTables.h); its sampler stays the LTC of v.
			SurfaceResponse EvaluateLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
				SurfaceResponse r;
				if (l.z <= 0.0 || v.z <= 0.0) return r;
				const FuzzParameters p = FuzzClosureParameters(c);
				const double roughness = std::clamp(p.roughness, 0.0, 1.0);
				const auto lobe = [&](Vec3 to, Vec3 from) {
					// R(mu_from) D_from(to) / mu_to
					const FuzzLtc ltc = LookupFuzz(t, roughness, from.z);
					if (ltc.aInv <= kFuzzMinAInv) return 0.0;
					double cs, sn;
					ViewAzimuth(from, cs, sn);
					const Vec3 aligned = { to.x * cs + to.y * sn, -to.x * sn + to.y * cs, to.z };
					return ltc.reflectance * FuzzLtcDensity(ltc, aligned) / to.z;
				};
				r.specular = Clamp01(p.color) * (0.5 * (lobe(l, v) + lobe(v, l)));
				return r;
			}

			SurfaceResponse Albedo(const SlabTables& t, const SurfaceClosure& c, double muV) const override {
				SurfaceResponse r;
				if (muV <= 0.0) return r;
				const FuzzParameters p = FuzzClosureParameters(c);
				const FuzzLtc ltc = LookupFuzz(t, std::clamp(p.roughness, 0.0, 1.0), muV);
				r.specular = Clamp01(p.color) * ltc.albedo;
				return r;
			}

			SurfaceResponse AverageAlbedo(const SlabTables& t, const SurfaceClosure& c) const override {
				const FuzzParameters p = FuzzClosureParameters(c);
				return { Vec3{}, Clamp01(p.color) * LookupFuzzAverage(t, std::clamp(p.roughness, 0.0, 1.0)) };
			}

			bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const override {
				return lobe == kSpecularLobe && MaxComponent(PayloadVec3(c.payload, 0)) > 0.0;
			}

			Vec3 SampleLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 v, double u0, double u1, uint32_t) const override {
				const Vec3 o = SampleCosine(u0, u1);
				const FuzzLtc ltc = LookupFuzz(t, std::clamp(PayloadW(c.payload, 0), 0.0, 1.0), (std::max)(v.z, 0.0));
				if (ltc.aInv <= kFuzzMinAInv) return o;
				// M o, the inverse of the map in FuzzLtcDensity; z is unchanged, so the direction stays above the horizon.
				const Vec3 lv = Normalize({ (o.x - ltc.bInv * o.z) / ltc.aInv, o.y / ltc.aInv, o.z });
				double cs, sn;
				ViewAzimuth(v, cs, sn);
				return { lv.x * cs - lv.y * sn, lv.x * sn + lv.y * cs, lv.z };
			}

			double PdfLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v, uint32_t) const override {
				if (l.z <= 0.0) return 0.0;
				const FuzzLtc ltc = LookupFuzz(t, std::clamp(PayloadW(c.payload, 0), 0.0, 1.0), (std::max)(v.z, 0.0));
				if (ltc.aInv <= kFuzzMinAInv) return l.z * kInvPi;
				double cs, sn;
				ViewAzimuth(v, cs, sn);
				return FuzzLtcDensity(ltc, { l.x * cs + l.y * sn, -l.x * sn + l.y * cs, l.z });
			}

			// The sheen has no GGX shape; the guide and the prefiltered environment take the broadest one.
			ClosureShape Shape(const SlabTables&, const SurfaceClosure& c) const override {
				ClosureShape shape;
				shape.roughness = 1.0;
				shape.specularColor = Clamp01(PayloadVec3(c.payload, 0));
				return shape;
			}

			double GuideInverseEss(const SlabTables& t, const SurfaceClosure&, double muV) const override {
				return 1.0 / (std::max)(LookupGgx(t, 1.0, muV).Ess(), 1.0e-6);
			}

			// A fuzz in a top is a Fuzz cover of its own colour and roughness.
			SurfaceCover MakeCover(const SurfaceClosure& closure, double coverage, double weight, int parent) const override {
				return MakeFuzzCover(FuzzClosureParameters(closure), coverage, closure.normal, weight, parent);
			}
		};

		class FuzzCoverKindModel final : public CoverKindModel {
		public:
			CoverKind Id() const override { return CoverKind::Fuzz; }
			std::string_view Name() const override { return "FUZZ"; }
			std::string_view HlslType() const override { return "SlabCoverFuzz"; }
			std::string_view HlslInclude() const override { return "slabCoverFuzz.hlsli"; }
			std::vector<SurfaceCover> ExampleCovers() const override {
				return { MakeFuzzCover({ Splat(0.9), 0.5 }, 1.0), MakeFuzzCover({ { 1.0, 0.6, 0.3 }, 0.3 }, 1.0) };
			}

			Vec3 Transmission(const SlabTables& t, const SurfaceCover& c, double mu) const override {
				const FuzzParameters p = FuzzCoverParameters(c);
				const FuzzLtc ltc = LookupFuzz(t, std::clamp(p.roughness, 0.0, 1.0), std::clamp(mu, 0.0, 1.0));
				return Splat(1.0 - ltc.albedo);
			}

			// Each pass from below meets the fuzz with the albedos a_d + a_s of what it left; color E_avg of it returns down
			// and 1 - E_avg escapes: R = (a_d + a_s) color E_avg, later = R (a_d + a_s) (1 - E_avg) / (1 - R), routed as the
			// dielectric cover routes it (SlabCompose.h). Emission from below escapes 1 - E_avg a pass: g_emission = 1 / (1 - R).
			// A white Lambertian under a white fuzz then returns all that entered.
			CoverScale Interreflection(const SlabTables& t, const SurfaceCover& c, Vec3 belowDiffuse, Vec3 belowSpecular) const override {
				const FuzzParameters p = FuzzCoverParameters(c);
				const double e = std::clamp(LookupFuzzAverage(t, std::clamp(p.roughness, 0.0, 1.0)), 0.0, 1.0);
				const Vec3 ad = Clamp01(belowDiffuse), as = Clamp01(belowSpecular);
				const Vec3 below = ad + as;
				const Vec3 back = Clamp01(p.color) * e;
				CoverScale g;
				for (int i = 0; i < 3; ++i) {
					const double r = (std::min)(below[i] * back[i], kCoverMaxReturn);
					const double later = r * below[i] * (1.0 - e) / (1.0 - r);
					const double toDiffuse = ad[i] / (ad[i] + kCoverDiffuseRoute);
					g.diffuse[i] = 1.0 + toDiffuse * later / (std::max)(ad[i] * (1.0 - e), 1.0e-12);
					g.specular[i] = 1.0 + (1.0 - toDiffuse) * later / (std::max)(as[i] * (1.0 - e), 1.0e-12);
					g.emission[i] = 1.0 / (1.0 - r);
				}
				return g;
			}

			double Roughness(const SlabTables&, const SurfaceCover&) const override { return 1.0; }

			Vec3 MeanRoundTrip(const SlabTables& t, const SurfaceCover& c) const override {
				const double e = std::clamp(LookupFuzzAverage(t, std::clamp(FuzzCoverParameters(c).roughness, 0.0, 1.0)), 0.0, 1.0);
				return Splat((1.0 - e) * (1.0 - e));
			}
		};

		const SlabClosureKindModel kSlabClosure;
		const FuzzClosureKindModel kFuzzClosure;
		const DielectricCoverKindModel kDielectricCover;
		const FuzzCoverKindModel kFuzzCover;
		// The built-ins, indexed by id.
		const ClosureKindModel* const kClosureKinds[] = { &kSlabClosure, &kFuzzClosure };
		const CoverKindModel* const kCoverKinds[] = { &kDielectricCover, &kFuzzCover };

		// The Glint extension (slabExtensionGlint.hlsli, SlabGlint.h): a Distribution extension of one unit.
		class GlintExtensionModel final : public ExtensionKindModel {
		public:
			ExtensionKind Id() const override { return ExtensionKind::Glint; }
			std::string_view Name() const override { return "GLINT"; }
			std::string_view HlslType() const override { return "SlabExtensionGlint"; }
			std::string_view HlslInclude() const override { return "slabExtensionGlint.hlsli"; }
			std::vector<SurfaceExtension> ExampleExtensions() const override {
				GlintContext dense;
				dense.level = 9;
				dense.blend = 0.6;
				dense.sigma = { 0.04, 0.012, 0.032 };
				dense.microRoughness = 0.02;
				dense.cell = { 101, 57 };
				dense.fraction = { 0.37, 0.81 };
				GlintContext sparse = dense;
				sparse.level = 2;
				sparse.blend = 0.4;
				sparse.sigma = { 0.0225, 0.00675, 0.018 };
				sparse.microRoughness = 0.08;
				return { MakeGlintExtension(dense, 0), MakeGlintExtension(sparse, 0) };
			}
			double Modulation(const SurfaceExtension& e, double alpha, Vec3 h, const LocalFrame&) const override {
				return GlintModulation(GlintExtensionContext(e), alpha, h);
			}
			// Parameters: the payload's ten values in order (cell.x, cell.y, fraction.x, fraction.y, sigma.xx, sigma.xy, sigma.yy,
			// microRoughness, level, blend); EncodeGlint's words, the strength bits (word 1 bits 26-31) clear.
			KindWords Encode(std::span<const double> p) const override {
				const auto at = [&](size_t i) { return i < p.size() ? p[i] : 0.0; };
				GlintContext c;
				c.cell = { uint32_t((std::max)(at(0), 0.0)), uint32_t((std::max)(at(1), 0.0)) };
				c.fraction = { at(2), at(3) };
				c.sigma = { at(4), at(5), at(6) };
				c.microRoughness = at(7);
				c.level = uint32_t((std::max)(at(8), 0.0));
				c.blend = at(9);
				const std::array<uint32_t, 4> g = EncodeGlint(c);
				return { g[0], g[1] & ~(63u << 26), g[2], g[3], 0u, 0u, 0u, 0u };
			}
			KindPayload PayloadOf(const KindWords& words) const override {
				return MakeGlintExtension(DecodeGlint({ words[0], words[1] & ~(63u << 26), words[2], words[3] }), 0).payload;
			}
		};

		const GlintExtensionModel kGlintExtension;
		const ExtensionKindModel* const kExtensionKinds[] = { &kGlintExtension };

		// The registry: the built-ins, then the registered kinds in registration order. Written only before
		// CloseKindRegistration, read after it (the renderer closes it before anything compiles or lights).
		template <class Kind>
		struct KindList {
			std::vector<const Kind*> all;
			KindList(std::span<const Kind* const> builtIns) : all(builtIns.begin(), builtIns.end()) {}
			const Kind* Find(uint32_t id) const {
				for (const Kind* kind : all) {
					if (uint32_t(kind->Id()) == id) return kind;
				}
				return nullptr;
			}
			const Kind* FindName(std::string_view name) const {
				for (const Kind* kind : all) {
					if (kind->Name() == name) return kind;
				}
				return nullptr;
			}
			std::vector<const Kind*> Registered() const {
				std::vector<const Kind*> out;
				for (const Kind* kind : all) {
					if (IsRegisteredKindId(uint32_t(kind->Id()))) out.push_back(kind);
				}
				return out;
			}
		};

		struct Registry {
			std::mutex mutex;
			bool closed = false;
			KindList<ClosureKindModel> closures{ std::span<const ClosureKindModel* const>(kClosureKinds) };
			KindList<CoverKindModel> covers{ std::span<const CoverKindModel* const>(kCoverKinds) };
			KindList<ExtensionKindModel> extensions{ std::span<const ExtensionKindModel* const>(kExtensionKinds) };
		};

		Registry& TheRegistry() {
			static Registry registry;
			return registry;
		}

		bool ValidHlslName(std::string_view name) {
			if (name.empty()) return false;
			for (const char c : name) {
				if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) return false;
			}
			return true;
		}

		template <class Kind>
		void CheckRegistration(const KindList<Kind>& list, const Kind& kind, std::string_view what) {
			Registry& r = TheRegistry();
			if (r.closed) throw std::logic_error(std::format("slab {} kind registration is closed ('{}')", what, kind.Name()));
			const uint32_t id = uint32_t(kind.Id());
			if (!IsRegisteredKindId(id)) {
				throw std::invalid_argument(std::format("slab {} kind '{}': id {} is outside the registered range {}-{}", what, kind.Name(), id,
					kFirstRegisteredKindId, kLastRegisteredKindId));
			}
			if (!ValidHlslName(kind.Name())) {
				throw std::invalid_argument(std::format("slab {} kind '{}': names are upper-case letters, digits and '_' (SLAB_*_KIND_<NAME>)", what, kind.Name()));
			}
			if (list.Find(id) != nullptr) throw std::invalid_argument(std::format("slab {} kind id {} is taken ('{}')", what, id, kind.Name()));
			if (list.FindName(kind.Name()) != nullptr) throw std::invalid_argument(std::format("slab {} kind name '{}' is taken", what, kind.Name()));
		}

		uint32_t InputFloats(std::span<const KindRecordInput> inputs) {
			uint32_t floats = 0;
			for (const KindRecordInput& input : inputs) floats += input.components;
			return floats;
		}

		// One method of a kind interface: its documentation, HLSL signature, the call's arguments and what the dispatch returns
		// for an unknown kind.
		struct KindMethod {
			std::string_view doc;
			std::string_view result;
			std::string_view name;
			std::string_view parameters;
			std::string_view arguments;
			std::string_view fallback;
		};

		constexpr KindMethod kClosureMethods[] = {
			{ "The BSDF per channel, no cosine, local frame (normal on +z), over the sphere of l (OP10.4): l above the horizon answers in\n"
			  "    // the diffuse and specular channels, l below it in the transmission channel; zero when v is below the horizon.",
				"SlabSurfaceResponse", "EvaluateLocal", "SlabSurfaceClosure c, float3 l, float3 v", "c, l, v", "(SlabSurfaceResponse)0" },
			{ "The directional albedo of each channel at mu_v (closed form): the reflection in diffuse and specular, the transmission\n"
			  "    // (over the lower hemisphere) in transmission.", "SlabSurfaceResponse", "Albedo", "SlabSurfaceClosure c, float muV", "c, muV",
				"(SlabSurfaceResponse)0" },
			{ "The albedo averaged over the views, cosine weighted: what a cover above sees bounce back.", "SlabSurfaceResponse", "AverageAlbedo",
				"SlabSurfaceClosure c", "c", "(SlabSurfaceResponse)0" },
			{ "Whether the lobe (SLAB_LOBE_SPECULAR, SLAB_LOBE_DIFFUSE, SLAB_LOBE_TRANSMISSION) can scatter at all; a lobe that cannot gets\n"
			  "    // no samples.", "bool", "LobeEligible",
				"SlabSurfaceClosure c, uint lobe", "c, lobe", "false" },
			{ "A direction from the lobe's sampler for view v (local frame), u in [0, 1)^2; the transmission lobe's lie below the horizon\n"
			  "    // (asked only when eligible).", "float3", "SampleLocal",
				"SlabSurfaceClosure c, float3 v, float2 u, uint lobe", "c, v, u, lobe", "float3(0.0f, 0.0f, 1.0f)" },
			{ "That sampler's density at l (local frame).", "float", "PdfLocal", "SlabSurfaceClosure c, float3 l, float3 v, uint lobe", "c, l, v, lobe",
				"0.0f" },
			{ "The specular lobe's perceptual roughness (guide, prefiltered environment) and the colours AO multiplies.", "SlabClosureShape", "Shape",
				"SlabSurfaceClosure c", "c", "SlabClosureShapeDefault()" },
			{ "1 / Ess(mu_v) of the guide's GGX proxy at Shape's roughness.", "float", "GuideInverseEss", "SlabSurfaceClosure c, float muV", "c, muV",
				"1.0f" },
		};

		constexpr KindMethod kCoverMethods[] = {
			{ "tau(mu): the transmission one way at mu = n_c . direction, given the cover is present.", "float3", "Transmission",
				"SlabSurfaceCover c, float mu", "c, mu", "1.0f.xxx" },
			{ "The interreflection g per channel and for emission, from the area-weighted average albedos beneath it.", "SlabCoverScale",
				"Interreflection", "SlabSurfaceCover c, float3 belowDiffuse, float3 belowSpecular", "c, belowDiffuse, belowSpecular",
				"SlabCoverScaleIdentity()" },
			{ "The perceptual roughness of its top interface, for guides that take the top surface alone.", "float", "Roughness", "SlabSurfaceCover c", "c",
				"1.0f" },
			{ "The mean round trip through it, given it is present, without its interreflection: what an outer cover sees of the closures beneath it.",
				"float3", "MeanRoundTrip", "SlabSurfaceCover c", "c", "1.0f.xxx" },
		};

		// The Distribution extension interface (ISlabDistributionExtension). Modulation dispatches on the extension's kind,
		// PayloadOf on a kind argument (the stored words have no kind of their own).
		constexpr KindMethod kExtensionModulation[] = {
			{ "S(h): the factor on D at the half vector h (the closure's local frame, `frame`: SlabMakeFrame of its normal), whose GGX\n"
			  "    // alpha is alpha; zero below the horizon. The caller applies the strength (S' = 1 + strength (S - 1)).",
				"float", "Modulation", "SlabSurfaceExtension e, float alpha, float3 h, SlabFrame frame", "e, alpha, h, frame", "1.0f" },
		};
		constexpr KindMethod kExtensionPayload[] = {
			{ "The payload (p0..p2; kind, closure and strength are the caller's) of its stored words, Units() x 4 of them in words0 then\n"
			  "    // words1, the strength bits clear (ExtensionKindModel::PayloadOf).",
				"SlabSurfaceExtension", "PayloadOf", "uint kind, uint4 words0, uint4 words1", "words0, words1", "(SlabSurfaceExtension)0" },
		};
		constexpr KindMethod kExtensionPayloadMethod = { kExtensionPayload[0].doc, kExtensionPayload[0].result, kExtensionPayload[0].name,
			"uint4 words0, uint4 words1", "", "" };
		constexpr KindMethod kExtensionInterface[] = { kExtensionModulation[0], kExtensionPayloadMethod };
		// The Fresnel interface (ISlabFresnelExtension, OP9.5b) and the Frame interface (ISlabFrameExtension). Bake is both's: the
		// fit's last resort folds the extension into a Slab closure's F0, F90 and roughness (ExtensionKindModel::Bake).
		constexpr KindMethod kExtensionBake[] = {
			{ "The fit's last resort (DropExtension): c, a Slab closure, with the extension at `strength` folded into its F0, F90 and\n"
			  "    // roughness (ExtensionKindModel::Bake).",
				"SlabSurfaceClosure", "Bake", "SlabSurfaceExtension e, float strength, SlabSurfaceClosure c", "e, strength, c", "c" },
		};
		constexpr KindMethod kExtensionFresnel[] = {
			{ "The per-channel factor on the closure's specular at cosTheta = l . h: the extension's F over the closure's Schlick\n"
			  "    // F(f0, f90, cosTheta). The caller applies the strength (F' = 1 + strength (F - 1)).",
				"float3", "FresnelFactor", "SlabSurfaceExtension e, float3 f0, float3 f90, float cosTheta", "e, f0, f90, cosTheta", "1.0f.xxx" },
			{ "The per-channel factor on the closure's single-scattering directional albedo at muV in image-based light's split sum,\n"
			  "    // roughness its perceptual roughness: the extension's F over Schlick's averaged over the reflected lobe (OP10.2). The\n"
			  "    // caller applies the strength.",
				"float3", "ImageFactor", "SlabSurfaceExtension e, float3 f0, float3 f90, float muV, float roughness", "e, f0, f90, muV, roughness",
				"1.0f.xxx" },
		};
		constexpr KindMethod kFresnelInterface[] = { kExtensionFresnel[0], kExtensionFresnel[1], kExtensionBake[0], kExtensionPayloadMethod };
		constexpr KindMethod kExtensionFrame[] = {
			{ "The closure's frame with this extension, from `frame` (SlabMakeFrame of its normal): the same normal, its tangent\n"
			  "    // turned. Every extension on the closure reads directions in it.",
				"SlabFrame", "TangentFrame", "SlabSurfaceExtension e, SlabFrame frame", "e, frame", "frame" },
			{ "The factor on the closure's specular for l and v in that frame (local, normal +z), whose GGX alpha is alpha. The\n"
			  "    // caller applies the strength.",
				"float", "FrameModulation", "SlabSurfaceExtension e, float alpha, float3 l, float3 v", "e, alpha, l, v", "1.0f" },
			{ "The GGX alphas (along the turned frame's tangent, then its bitangent) of the lobe this extension makes of a closure\n"
			  "    // whose isotropic alpha is alpha, at full strength: path tracing samples its visible normals, image-based light filters\n"
			  "    // along its major axis (OP10.1).",
				"float2", "LobeAlphas", "SlabSurfaceExtension e, float alpha", "e, alpha", "alpha.xx" },
		};
		constexpr KindMethod kFrameInterface[] = { kExtensionFrame[0], kExtensionFrame[1], kExtensionFrame[2], kExtensionBake[0], kExtensionPayloadMethod };
		// The Interior interface (ISlabInteriorExtension, OP10.4): the medium beneath the closure. No Bake: the fit never drops it.
		constexpr KindMethod kExtensionInterior[] = {
			{ "The medium beneath the closure (SlabCore SurfaceInterior): absorption and scattering per channel (1/m), the phase\n"
			  "    // function's anisotropy g, thin-walled. The caller applies the strength (it scales the coefficients).",
				"SlabSurfaceInterior", "Interior", "SlabSurfaceExtension e", "e", "SlabSurfaceInteriorNone()" },
		};
		constexpr KindMethod kInteriorInterface[] = { kExtensionInterior[0], kExtensionPayloadMethod };

		// The kinds of one interface, or of two.
		std::vector<const ExtensionKindModel*> OfInterface(std::span<const ExtensionKindModel* const> kinds, ExtensionInterface a,
			ExtensionInterface b) {
			std::vector<const ExtensionKindModel*> out;
			for (const ExtensionKindModel* kind : kinds) {
				if (kind->Interface() == a || kind->Interface() == b) out.push_back(kind);
			}
			return out;
		}
		std::vector<const ExtensionKindModel*> OfInterface(std::span<const ExtensionKindModel* const> kinds, ExtensionInterface a) {
			return OfInterface(kinds, a, a);
		}

		void WriteInterface(std::string& out, std::string_view name, std::string_view doc, std::span<const KindMethod> methods) {
			out += std::format("// {}\ninterface {}\n{{\n", doc, name);
			for (size_t i = 0; i < methods.size(); ++i) {
				const KindMethod& m = methods[i];
				out += std::format("{}    // {}\n    {} {}({});\n", i == 0 ? "" : "\n", m.doc, m.result, m.name, m.parameters);
			}
			out += "};\n\n";
		}

		// The dispatch over kinds, switching on `selector` (the kind id expression); an id none of them has goes to defaultPrefix's
		// function of the same method with defaultArguments (the built-in dispatch hands it to the registered one), or, without
		// one, returns the method's fallback.
		template <class Kind>
		void WriteDispatch(std::string& out, std::string_view prefix, std::string_view idPrefix, std::string_view selector,
			std::span<const Kind* const> kinds, std::span<const KindMethod> methods, std::string_view defaultPrefix, std::string_view defaultArguments = {}) {
			for (const KindMethod& m : methods) {
				out += std::format("{} {}{}({})\n{{\n    switch ({})\n    {{\n", m.result, prefix, m.name, m.parameters, selector);
				for (const Kind* kind : kinds) {
					out += std::format("    case {}{}:\n    {{\n        {} k;\n        return k.{}({});\n    }}\n", idPrefix, kind->Name(),
						kind->HlslType(), m.name, m.arguments);
				}
				if (defaultPrefix.empty()) {
					out += std::format("    default:\n        return {};\n    }}\n}}\n\n", m.fallback);
				} else {
					out += std::format("    default:\n        return {}{}({});\n    }}\n}}\n\n", defaultPrefix, m.name, defaultArguments.empty() ? m.arguments : defaultArguments);
				}
			}
		}

		// A switch over registered kinds with a body per kind (`body` formats with the kind's HLSL type) and a default body.
		template <class Kind>
		void WriteSwitch(std::string& out, std::string_view signature, std::string_view doc, std::string_view selector, std::string_view idPrefix,
			std::span<const Kind* const> kinds, const std::function<std::string(const Kind&)>& body, std::string_view fallback) {
			out += std::format("{}{}\n{{\n    switch ({})\n    {{\n", doc, signature, selector);
			for (const Kind* kind : kinds) {
				out += std::format("    case {}{}:\n    {{\n{}    }}\n", idPrefix, kind->Name(), body(*kind));
			}
			out += std::format("    default:\n{}    }}\n}}\n\n", fallback);
		}

		// The covers' MeanTransmission (CoverKindModel::MeanTransmission, D176): a kind's own method where it has one
		// (OwnMeanTransmission), else its Transmission at the four Gauss-Legendre points; an id none of them has goes to next's.
		void WriteMeanTransmission(std::string& out, std::string_view prefix, std::span<const CoverKindModel* const> covers, std::string_view next) {
			out += "// The cover's one-way transmission averaged over cosine-weighted directions, 2 int tau(mu) mu dmu (CoverKindModel::\n"
				   "// MeanTransmission): the kind's own, or its Transmission at four Gauss-Legendre points (kCoverMeanTransmissionNodes).\n";
			out += std::format("float3 {}MeanTransmission(SlabSurfaceCover c)\n{{\n    switch (c.kind)\n    {{\n", prefix);
			for (const CoverKindModel* kind : covers) {
				out += std::format("    case SLAB_COVER_KIND_{}:\n    {{\n        {} k;\n", kind->Name(), kind->HlslType());
				if (kind->OwnMeanTransmission()) {
					out += "        return k.MeanTransmission(c);\n";
				} else {
					out += "        float3 mean = 0.0f.xxx;\n";
					for (size_t n = 0; n < kCoverMeanTransmissionNodes.size(); ++n) {
						out += std::format("        mean += k.Transmission(c, {0}f) * (2.0f * {0}f * {1}f);\n", kCoverMeanTransmissionNodes[n],
							kCoverMeanTransmissionWeights[n]);
					}
					out += "        return mean;\n";
				}
				out += "    }\n";
			}
			out += next.empty() ? std::string("    default:\n        return 1.0f.xxx;\n    }\n}\n\n")
								: std::format("    default:\n        return {}MeanTransmission(c);\n    }}\n}}\n\n", next);
		}

		// Every extension interface's dispatch over `kinds` (SlabExtensionKind* in slabKinds.hlsli, SlabRegisteredExtensionKind* in
		// the registered file), each over the kinds of its interface; `registered` sends an unknown id on to the registered dispatch.
		void WriteExtensionDispatch(std::string& out, std::string_view prefix, std::span<const ExtensionKindModel* const> kinds, bool registered) {
			const std::string_view next = registered ? "SlabRegisteredExtensionKind" : "";
			const std::vector<const ExtensionKindModel*> distribution = OfInterface(kinds, ExtensionInterface::Distribution);
			const std::vector<const ExtensionKindModel*> fresnel = OfInterface(kinds, ExtensionInterface::Fresnel);
			const std::vector<const ExtensionKindModel*> frame = OfInterface(kinds, ExtensionInterface::Frame);
			const std::vector<const ExtensionKindModel*> interior = OfInterface(kinds, ExtensionInterface::Interior);
			const std::vector<const ExtensionKindModel*> baked = OfInterface(kinds, ExtensionInterface::Fresnel, ExtensionInterface::Frame);
			const auto span = [](const std::vector<const ExtensionKindModel*>& v) { return std::span<const ExtensionKindModel* const>(v); };
			WriteDispatch<ExtensionKindModel>(out, prefix, "SLAB_EXTENSION_KIND_", "e.kind", span(distribution), kExtensionModulation, next);
			WriteDispatch<ExtensionKindModel>(out, prefix, "SLAB_EXTENSION_KIND_", "e.kind", span(fresnel), kExtensionFresnel, next);
			WriteDispatch<ExtensionKindModel>(out, prefix, "SLAB_EXTENSION_KIND_", "e.kind", span(frame), kExtensionFrame, next);
			WriteDispatch<ExtensionKindModel>(out, prefix, "SLAB_EXTENSION_KIND_", "e.kind", span(baked), kExtensionBake, next);
			WriteDispatch<ExtensionKindModel>(out, prefix, "SLAB_EXTENSION_KIND_", "e.kind", span(interior), kExtensionInterior, next);
			WriteDispatch<ExtensionKindModel>(out, prefix, "SLAB_EXTENSION_KIND_", "kind", kinds, kExtensionPayload, next, registered ? "kind, words0, words1" : "");
			WriteSwitch<ExtensionKindModel>(out, std::format("uint {}Interface(uint kind)", prefix),
				"// The kind's interface (ExtensionKindModel::Interface): SLAB_EXTENSION_INTERFACE_DISTRIBUTION, _FRESNEL, _FRAME or _INTERIOR.\n", "kind",
				"SLAB_EXTENSION_KIND_", kinds,
				[](const ExtensionKindModel& kind) {
					const char* name = kind.Interface() == ExtensionInterface::Fresnel ? "FRESNEL"
						: kind.Interface() == ExtensionInterface::Frame                 ? "FRAME"
						: kind.Interface() == ExtensionInterface::Interior              ? "INTERIOR"
																						: "DISTRIBUTION";
					return std::format("        return SLAB_EXTENSION_INTERFACE_{};\n", name);
				},
				registered ? "        return SlabRegisteredExtensionKindInterface(kind);\n" : "        return SLAB_EXTENSION_INTERFACE_DISTRIBUTION;\n");
		}
	}

	LocalFrame ExtensionKindModel::TangentFrame(const SurfaceExtension& e, const LocalFrame& frame) const {
		(void)e;
		return frame;
	}

	const ClosureKindModel& KindOf(ClosureKind kind) {
		const ClosureKindModel* found = TheRegistry().closures.Find(uint32_t(kind));
		if (found == nullptr) throw std::out_of_range(std::format("unknown closure kind {}", uint32_t(kind)));
		return *found;
	}

	const CoverKindModel& KindOf(CoverKind kind) {
		const CoverKindModel* found = TheRegistry().covers.Find(uint32_t(kind));
		if (found == nullptr) throw std::out_of_range(std::format("unknown cover kind {}", uint32_t(kind)));
		return *found;
	}

	std::span<const ClosureKindModel* const> ClosureKinds() { return TheRegistry().closures.all; }
	std::span<const CoverKindModel* const> CoverKinds() { return TheRegistry().covers.all; }

	const ExtensionKindModel& KindOf(ExtensionKind kind) {
		const ExtensionKindModel* found = TheRegistry().extensions.Find(uint32_t(kind));
		if (found == nullptr) throw std::out_of_range(std::format("unknown extension kind {}", uint32_t(kind)));
		return *found;
	}

	std::span<const ExtensionKindModel* const> ExtensionKinds() { return TheRegistry().extensions.all; }

	void RegisterClosureKind(const ClosureKindModel& kind) {
		std::lock_guard lock(TheRegistry().mutex);
		Registry& r = TheRegistry();
		CheckRegistration(r.closures, kind, "closure");
		const uint32_t words = kind.RecordWords();
		if (words != 4 && words != 8) {
			throw std::invalid_argument(std::format("slab closure kind '{}': RecordWords() is {}; a record is 4 or 8 words (16 or 32 bytes)", kind.Name(), words));
		}
		const std::vector<KindRecordInput> inputs = kind.RecordInputs();
		if (InputFloats(inputs) > words) {
			throw std::invalid_argument(std::format("slab closure kind '{}': its record inputs take {} floats, past its {}-word record", kind.Name(),
				InputFloats(inputs), words));
		}
		// The cover role: a kind that answers its own cover registers that cover kind with itself.
		const CoverKindModel* cover = kind.CoverModel();
		if (cover != nullptr) {
			CheckRegistration(r.covers, *cover, "cover");
		}
		r.closures.all.push_back(&kind);
		if (cover != nullptr) {
			r.covers.all.push_back(cover);
		}
	}

	void RegisterExtensionKind(const ExtensionKindModel& kind) {
		std::lock_guard lock(TheRegistry().mutex);
		Registry& r = TheRegistry();
		CheckRegistration(r.extensions, kind, "extension");
		if (kind.Interface() != ExtensionInterface::Distribution && kind.Interface() != ExtensionInterface::Fresnel
			&& kind.Interface() != ExtensionInterface::Frame && kind.Interface() != ExtensionInterface::Interior) {
			throw std::invalid_argument(std::format("slab extension kind '{}': unknown interface {}", kind.Name(), uint32_t(kind.Interface())));
		}
		const uint32_t units = kind.Units();
		if (units != 1 && units != 2) {
			throw std::invalid_argument(std::format("slab extension kind '{}': Units() is {}; an extension is 1 or 2 units of 16 bytes", kind.Name(), units));
		}
		const std::vector<KindRecordInput> inputs = kind.ParameterInputs();
		if (InputFloats(inputs) > kExtensionParameterFloats) {
			throw std::invalid_argument(std::format("slab extension kind '{}': its parameters take {} floats, past {}", kind.Name(),
				InputFloats(inputs), kExtensionParameterFloats));
		}
		r.extensions.all.push_back(&kind);
	}

	void CloseKindRegistration() {
		std::lock_guard lock(TheRegistry().mutex);
		TheRegistry().closed = true;
	}

	bool KindRegistrationClosed() {
		std::lock_guard lock(TheRegistry().mutex);
		return TheRegistry().closed;
	}

	bool HasRegisteredKinds() {
		const Registry& r = TheRegistry();
		return !r.closures.Registered().empty() || !r.covers.Registered().empty() || !r.extensions.Registered().empty();
	}

	const ClosureKindModel* FindClosureKind(std::string_view name) { return TheRegistry().closures.FindName(name); }

	const ExtensionKindModel* FindExtensionKind(std::string_view name) { return TheRegistry().extensions.FindName(name); }

	std::string GenerateKindsHlsl() {
		std::string out;
		out += "#ifndef SLAB_KINDS_HLSLI\n#define SLAB_KINDS_HLSLI\n\n";
		out += "// Generated by SlabCore's GenerateKindsHlsl (SlabCore/SlabKinds.h) from its kind registry: do not edit. Change the\n"
			   "// registry and run SlabSurfaceTests with SLAB_WRITE_KINDS_HLSL=1 to rewrite it; SlabSurfaceTests fails while the two differ.\n"
			   "// slabSurface.hlsli includes it after the types and helpers kinds use. A kind is a struct implementing ISlabClosureKind or\n"
			   "// ISlabCoverKind over its payload (SlabSurfaceClosure.p0..p2, SlabSurfaceCover.p0..p2), a closure extension one implementing\n"
			   "// its interface's (ISlabDistributionExtension, ISlabFresnelExtension or ISlabFrameExtension) over SlabSurfaceExtension.p0..p2;\n"
			   "// each interface's dispatch covers the kinds of that interface. DXC rejects a kind that misses a method or\n"
			   "// changes a signature. Its CPU twin is a ClosureKindModel, CoverKindModel or ExtensionKindModel in SlabCore, which the same\n"
			   "// tests compare it with.\n\n";
		for (const ClosureKindModel* kind : kClosureKinds) out += std::format("#define SLAB_CLOSURE_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		for (const CoverKindModel* kind : kCoverKinds) out += std::format("#define SLAB_COVER_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		for (const ExtensionKindModel* kind : kExtensionKinds) out += std::format("#define SLAB_EXTENSION_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		out += "// An extension kind's interface (SlabKindIds.h ExtensionInterface).\n"
			   "#define SLAB_EXTENSION_INTERFACE_DISTRIBUTION 0u\n#define SLAB_EXTENSION_INTERFACE_FRESNEL 1u\n#define SLAB_EXTENSION_INTERFACE_FRAME 2u\n"
			   "#define SLAB_EXTENSION_INTERFACE_INTERIOR 3u\n"
			   "// Closure kinds among these whose transmission lobe can scatter (ClosureKindModel::Transmits); slabSurface.hlsli adds the\n"
			   "// registered ones' (SLAB_REGISTERED_TRANSMITTING_CLOSURE_KIND_COUNT) and compiles the lobe only when some exist.\n";
		{
			size_t transmitting = 0;
			for (const ClosureKindModel* kind : kClosureKinds) transmitting += kind->Transmits() ? 1u : 0u;
			out += std::format("#define SLAB_BUILTIN_TRANSMITTING_CLOSURE_KIND_COUNT {}u\n", transmitting);
		}
		out += "\n";
		WriteInterface(out, "ISlabClosureKind",
			"A closure kind: a BSDF with three lobes, SLAB_LOBE_SPECULAR answering in the specular channel, SLAB_LOBE_DIFFUSE in the diffuse\n"
			"// and SLAB_LOBE_TRANSMISSION (l below the horizon, OP10.4) in the transmission channel.",
			kClosureMethods);
		WriteInterface(out, "ISlabCoverKind", "A cover kind: an interface over closures, summarised by its transmission and interreflection.",
			kCoverMethods);
		WriteInterface(out, "ISlabDistributionExtension",
			"A Distribution extension: a factor on one closure's specular D with mean 1, so the closure's F, G, albedos and sampler stay its own.",
			kExtensionInterface);
		WriteInterface(out, "ISlabFresnelExtension",
			"A Fresnel extension: a per-channel factor on one closure's specular, its F over the closure's own; G, D and the sampler stay the closure's.",
			kFresnelInterface);
		WriteInterface(out, "ISlabFrameExtension",
			"A Frame extension: the closure's tangent frame, applied before its local frame, and a factor on its specular in that frame.",
			kFrameInterface);
		WriteInterface(out, "ISlabInteriorExtension",
			"An Interior extension (OP10.4): the medium beneath one closure, which its transmission enters; lighting does not read it.",
			kInteriorInterface);
		// Through the module's shader prefix: the kinds live in the materials module's shaders/include/ (MaterialsShaders/include/).
		for (const ClosureKindModel* kind : kClosureKinds) out += std::format("#include \"MaterialsShaders/include/{}\"\n", kind->HlslInclude());
		for (const CoverKindModel* kind : kCoverKinds) out += std::format("#include \"MaterialsShaders/include/{}\"\n", kind->HlslInclude());
		for (const ExtensionKindModel* kind : kExtensionKinds) out += std::format("#include \"MaterialsShaders/include/{}\"\n", kind->HlslInclude());
		out += "\n// The kinds modules registered (ids 16 and up) and their dispatch, which the defaults below call: generated for the registry\n"
			   "// when the renderer starts (GenerateRegisteredKindsHlsl), the materials module's stub (none registered) otherwise.\n"
			   "#include \"MaterialsKinds/slabRegisteredKinds.hlsli\"\n\n";
		WriteDispatch<ClosureKindModel>(out, "SlabClosureKind", "SLAB_CLOSURE_KIND_", "c.kind", std::span<const ClosureKindModel* const>(kClosureKinds),
			kClosureMethods, "SlabRegisteredClosureKind");
		WriteDispatch<CoverKindModel>(out, "SlabCoverKind", "SLAB_COVER_KIND_", "c.kind", std::span<const CoverKindModel* const>(kCoverKinds), kCoverMethods,
			"SlabRegisteredCoverKind");
		WriteMeanTransmission(out, "SlabCoverKind", std::span<const CoverKindModel* const>(kCoverKinds), "SlabRegisteredCoverKind");
		const std::span<const ExtensionKindModel* const> extensions(kExtensionKinds);
		WriteExtensionDispatch(out, "SlabExtensionKind", extensions, true);
		WriteSwitch<ExtensionKindModel>(out, "uint SlabExtensionKindUnits(uint kind)",
			"// The stored payload's size in 16-byte units (ExtensionKindModel::Units).\n", "kind", "SLAB_EXTENSION_KIND_", extensions,
			[](const ExtensionKindModel& kind) { return std::format("        return {}u;\n", kind.Units()); },
			"        return SlabRegisteredExtensionKindUnits(kind);\n");
		out += "#endif // SLAB_KINDS_HLSLI\n";
		return out;
	}

	std::string GenerateRegisteredKindsHlsl() {
		const Registry& r = TheRegistry();
		const std::vector<const ClosureKindModel*> closures = r.closures.Registered();
		const std::vector<const CoverKindModel*> covers = r.covers.Registered();
		// One dispatch per interface, each over the registered kinds of that interface (OP9.5b).
		const std::vector<const ExtensionKindModel*> extensions = r.extensions.Registered();
		uint32_t recordWords = 4, units = 1;
		for (const ClosureKindModel* kind : closures) recordWords = (std::max)(recordWords, kind->RecordWords());
		for (const ExtensionKindModel* kind : extensions) units = (std::max)(units, kind->Units());
		std::string out;
		out += "#ifndef SLAB_REGISTERED_KIND_LIMITS_HLSLI\n#define SLAB_REGISTERED_KIND_LIMITS_HLSLI\n\n";
		out += "// Generated by SlabCore's GenerateRegisteredKindsHlsl (SlabCore/SlabKinds.h) for the kinds modules registered: do not edit.\n"
			   "// slabKinds.hlsli includes it after the built-in kinds; its dispatch takes the ids the built-in dispatch does not know.\n"
			   "//\n"
			   "// The registry's limits come first, apart: materialClosure.hlsli includes this file with SLAB_REGISTERED_KIND_LIMITS_ONLY\n"
			   "// defined and sizes the closures' storage from them. With only the built-in glint, a closure holds one extension of one\n"
			   "// 16-byte unit and a registered kind's record is 16 bytes; registered kinds widen them to what they declare.\n";
		out += std::format("#define SLAB_REGISTERED_CLOSURE_KIND_COUNT {}u\n", closures.size());
		// Registered closure kinds with their own cover role (ClosureKindModel::CoverModel): a program's coverage statistics need
		// the kinds' dispatch only when some exist (materialProgram.hlsli, MaterialsKindLeafTransmittance).
		size_t ownCovers = 0;
		for (const ClosureKindModel* kind : closures) ownCovers += kind->CoverModel() != nullptr ? 1u : 0u;
		out += std::format("#define SLAB_REGISTERED_COVER_CLOSURE_KIND_COUNT {}u\n", ownCovers);
		out += std::format("#define SLAB_REGISTERED_EXTENSION_KIND_COUNT {}u\n", extensions.size());
		out += "// The widest registered closure record, in words (ClosureKindModel::RecordWords: 4 or 8).\n";
		out += std::format("#define SLAB_REGISTERED_RECORD_WORDS {}\n", recordWords);
		out += "// Extensions a closure's storage holds (kMaxExtensionsPerClosure once any is registered; the glint alone otherwise), and\n"
			   "// each slot's size in 16-byte units (the widest registered extension's Units).\n";
		out += std::format("#define SLAB_EXTENSION_SLOTS {}\n", extensions.empty() ? 1u : kMaxExtensionsPerClosure);
		out += std::format("#define SLAB_EXTENSION_SLOT_UNITS {}\n", units);
		out += "// Registered extensions of the Fresnel and Frame interfaces: lighting compiles their dispatch only when some exist.\n";
		out += std::format("#define SLAB_REGISTERED_FRESNEL_EXTENSION_COUNT {}u\n", OfInterface(extensions, ExtensionInterface::Fresnel).size());
		out += std::format("#define SLAB_REGISTERED_FRAME_EXTENSION_COUNT {}u\n", OfInterface(extensions, ExtensionInterface::Frame).size());
		out += "// Registered extensions of the Interior interface (OP10.4): lighting skips them, so it tests for them only when some exist.\n";
		out += std::format("#define SLAB_REGISTERED_INTERIOR_EXTENSION_COUNT {}u\n", OfInterface(extensions, ExtensionInterface::Interior).size());
		{
			size_t transmitting = 0;
			for (const ClosureKindModel* kind : closures) transmitting += kind->Transmits() ? 1u : 0u;
			out += "// Registered closure kinds whose transmission lobe can scatter (ClosureKindModel::Transmits, OP10.4): with none here or\n"
				   "// among the built-in kinds, the surface compiles two lobes per closure (slabSurface.hlsli SLAB_SURFACE_TRANSMISSION).\n";
			out += std::format("#define SLAB_REGISTERED_TRANSMITTING_CLOSURE_KIND_COUNT {}u\n\n", transmitting);
		}
		// The per-kind sizes, by numeric id: the limits part names no kind (its ids and types are the dispatch part's).
		const auto sizeSwitch = [&](std::string_view signature, std::string_view doc, const auto& kinds, auto size, uint32_t fallback) {
			out += std::format("{}{}\n{{\n    switch (kind)\n    {{\n", doc, signature);
			for (const auto* kind : kinds) out += std::format("    case {}u: // {}\n        return {}u;\n", uint32_t(kind->Id()), kind->Name(), size(*kind));
			out += std::format("    default:\n        return {}u;\n    }}\n}}\n\n", fallback);
		};
		sizeSwitch("uint SlabRegisteredClosureKindRecordWords(uint kind)",
			"// A registered closure kind's record in words (ClosureKindModel::RecordWords: 4 or 8); 4 for an unknown kind.\n", closures,
			[](const ClosureKindModel& kind) { return kind.RecordWords(); }, 4u);
		sizeSwitch("uint SlabRegisteredExtensionKindUnits(uint kind)",
			"// A registered extension's payload in 16-byte units (ExtensionKindModel::Units); 1 for an unknown kind.\n", extensions,
			[](const ExtensionKindModel& kind) { return kind.Units(); }, 1u);
		out += "// Whether a registered extension kind is of the Interior interface (OP10.4): storage's interior header bit, and the kinds\n"
			   "// lighting skips, without the dispatch.\nbool SlabRegisteredExtensionKindIsInterior(uint kind)\n{\n    switch (kind)\n    {\n";
		for (const ExtensionKindModel* kind : OfInterface(extensions, ExtensionInterface::Interior)) {
			out += std::format("    case {}u: // {}\n        return true;\n", uint32_t(kind->Id()), kind->Name());
		}
		out += "    default:\n        return false;\n    }\n}\n\n";
		out += "#endif // SLAB_REGISTERED_KIND_LIMITS_HLSLI\n\n";
		out += "#if !defined(SLAB_REGISTERED_KIND_LIMITS_ONLY) && !defined(SLAB_REGISTERED_KINDS_HLSLI)\n#define SLAB_REGISTERED_KINDS_HLSLI\n\n";
		for (const ClosureKindModel* kind : closures) out += std::format("#define SLAB_CLOSURE_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		for (const CoverKindModel* kind : covers) out += std::format("#define SLAB_COVER_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		for (const ExtensionKindModel* kind : extensions) out += std::format("#define SLAB_EXTENSION_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		// A registered kind's include is a full path under its module's shader prefix (a kind and its cover may share one file).
		std::vector<std::string_view> includes;
		const auto include = [&](std::string_view file) {
			if (std::find(includes.begin(), includes.end(), file) == includes.end()) includes.push_back(file);
		};
		for (const ClosureKindModel* kind : closures) include(kind->HlslInclude());
		for (const CoverKindModel* kind : covers) include(kind->HlslInclude());
		for (const ExtensionKindModel* kind : extensions) include(kind->HlslInclude());
		for (std::string_view file : includes) out += std::format("#include \"{}\"\n", file);
		out += "\n";
		const std::span<const ClosureKindModel* const> closureSpan(closures);
		const std::span<const ExtensionKindModel* const> extensionSpan(extensions);
		WriteDispatch<ClosureKindModel>(out, "SlabRegisteredClosureKind", "SLAB_CLOSURE_KIND_", "c.kind", closureSpan, kClosureMethods, {});
		WriteDispatch<CoverKindModel>(out, "SlabRegisteredCoverKind", "SLAB_COVER_KIND_", "c.kind", std::span<const CoverKindModel* const>(covers), kCoverMethods, {});
		WriteMeanTransmission(out, "SlabRegisteredCoverKind", std::span<const CoverKindModel* const>(covers), {});
		WriteExtensionDispatch(out, "SlabRegisteredExtensionKind", extensionSpan, false);
		WriteSwitch<ExtensionKindModel>(out,
			"void SlabRegisteredExtensionKindEncode(uint kind, float4 parameters0, float4 parameters1, uint count, out uint4 words0, out uint4 words1)",
			"// A registered extension's stored words from its parameters, count floats in parameter order (the rest take the kind's\n"
			"// defaults): ExtensionKindModel::Encode on the GPU, for material programs (materialKernel.hlsli), word 0 bits 26-31 left 0.\n"
			"// Zero for an unknown kind.\n",
			"kind", "SLAB_EXTENSION_KIND_", extensionSpan,
			[](const ExtensionKindModel& kind) {
				return std::format("        {} k;\n        k.Encode(parameters0, parameters1, count, words0, words1);\n        return;\n", kind.HlslType());
			},
			"        words0 = uint4(0u, 0u, 0u, 0u);\n        words1 = uint4(0u, 0u, 0u, 0u);\n        return;\n");
		WriteSwitch<ClosureKindModel>(out, "SlabSurfaceClosure SlabRegisteredClosureKindFromBase(uint kind, SlabSurfaceClosure base, uint4 record0, uint4 record1)",
			"// A Slab closure turned into a registered kind with its record (words 0-3, then 4-7 of an 8-word record; zero past its\n"
			"// RecordWords): ClosureKindModel::FromBase. An unknown kind leaves it a Slab closure.\n",
			"kind", "SLAB_CLOSURE_KIND_", closureSpan,
			[](const ClosureKindModel& kind) { return std::format("        {} k;\n        return k.FromBase(base, record0, record1);\n", kind.HlslType()); },
			"        return base;\n");
		WriteSwitch<ClosureKindModel>(out,
			"void SlabRegisteredClosureKindEncodeRecord(uint kind, float4 parameters0, float4 parameters1, uint count, out uint4 record0, out uint4 record1)",
			"// A registered closure kind's record from its parameters, count floats in record order (the rest take the kind's defaults):\n"
			"// ClosureKindModel::EncodeRecord on the GPU, for material programs (materialKernel.hlsli). Zero for an unknown kind.\n",
			"kind", "SLAB_CLOSURE_KIND_", closureSpan,
			[](const ClosureKindModel& kind) {
				return std::format("        {} k;\n        k.EncodeRecord(parameters0, parameters1, count, record0, record1);\n        return;\n", kind.HlslType());
			},
			"        record0 = uint4(0u, 0u, 0u, 0u);\n        record1 = uint4(0u, 0u, 0u, 0u);\n        return;\n");
		std::vector<const ClosureKindModel*> covered;
		for (const ClosureKindModel* kind : closures) {
			if (kind->CoverModel() != nullptr) covered.push_back(kind);
		}
		out += "// The cover role of a registered closure kind with its own (ClosureKindModel::CoverModel): the cover the closure makes in a\n"
			   "// Layer's top, from the closure and its medium's T(1) (0 for an opaque closure; the GPU closure has no slot for it), with the\n"
			   "// cover's coverage, weight and parent. False for every other kind: its cover is the Slab kind's rule on its base Slab closure\n"
			   "// (surfaceKinds.hlsli).\n"
			   "bool SlabRegisteredClosureKindMakeCover(uint kind, SlabSurfaceClosure closure, float3 transmittance, float coverage, float weight,\n"
			   "    int parent, out SlabSurfaceCover cover)\n{\n    cover = (SlabSurfaceCover)0;\n    switch (kind)\n    {\n";
		for (const ClosureKindModel* kind : covered) {
			out += std::format("    case SLAB_CLOSURE_KIND_{}:\n    {{\n        {} k;\n        cover = k.MakeCover(closure, transmittance, coverage, weight, parent);\n"
							   "        return true;\n    }}\n",
				kind->Name(), kind->HlslType());
		}
		out += "    default:\n        return false;\n    }\n}\n\n";
		out += "#endif // SLAB_REGISTERED_KINDS_HLSLI\n";
		return out;
	}

	SurfaceClosure MakeSlabClosure(const SlabParameters& p, Vec3 normal, double weight, int cover) {
		SurfaceClosure c;
		c.kind = ClosureKind::Slab;
		PutRow(c.payload, 0, p.diffuseAlbedo, p.roughness);
		PutRow(c.payload, 1, p.f0, p.diffuseRoughness);
		PutRow(c.payload, 2, p.f90, 0.0);
		c.normal = normal;
		c.weight = weight;
		c.cover = cover;
		return c;
	}

	double PackSlabTransmission(Vec3 albedo) {
		// In float, as the GPU computes it (surfaceLighting.hlsli MaterialsPackSlabTransmission).
		const auto q = [](double x) { return uint32_t(std::floor(std::sqrt(std::clamp(float(x), 0.0f, 1.0f)) * 255.0f + 0.5f)); };
		return double(q(albedo.x) | (q(albedo.y) << 8) | (q(albedo.z) << 16));
	}

	Vec3 UnpackSlabTransmission(double packed) {
		const uint32_t code = packed > 0.0 ? uint32_t(packed) : 0u;
		const auto c = [&](uint32_t shift) {
			const double x = double(float((code >> shift) & 255u) * (1.0f / 255.0f));
			return x * x;
		};
		return { c(0), c(8), c(16) };
	}

	Vec3 SlabClosureTransmission(const SurfaceClosure& c) {
		if (c.kind != ClosureKind::Slab) return {};
		return UnpackSlabTransmission(c.payload[11]);
	}

	SurfaceClosure FoldDiffuseTransmission(const SurfaceClosure& c, double weight, Vec3 albedo) {
		if (c.kind != ClosureKind::Slab || !(weight > 0.0 || MaxComponent(albedo) > 0.0)) return c;
		SurfaceClosure out = c;
		const double keep = 1.0 - std::clamp(weight, 0.0, 1.0);
		for (int k = 0; k < 3; ++k) out.payload[size_t(k)] *= keep;
		out.payload[11] = PackSlabTransmission(albedo);
		return out;
	}

	double PackSlabSpecularTransmission(Vec3 albedo, bool thin, double dispersion) {
		// In float, as the GPU computes it (slabSurface.hlsli SlabPackSpecularTransmission).
		const auto q = [](double x) { return uint32_t(std::floor(std::sqrt(std::clamp(float(x), 0.0f, 1.0f)) * 63.0f + 0.5f)); };
		const uint32_t d = uint32_t(std::floor(std::clamp(float(dispersion), 0.0f, 31.0f / 16.0f) * 16.0f + 0.5f));
		const uint32_t code = q(albedo.x) | (q(albedo.y) << 6) | (q(albedo.z) << 12) | (thin ? 1u << 18 : 0u) | (d << 19);
		return -double(code + 1u);
	}

	SlabSpecularTransmission SlabClosureSpecularTransmission(const SurfaceClosure& c) {
		SlabSpecularTransmission st;
		if (c.kind != ClosureKind::Slab || !(c.payload[11] < 0.0)) return st;
		const uint32_t code = uint32_t(-c.payload[11]) - 1u;
		const auto ch = [&](uint32_t shift) {
			const double x = double(float((code >> shift) & 63u) * (1.0f / 63.0f));
			return x * x;
		};
		st.albedo = { ch(0), ch(6), ch(12) };
		st.thin = ((code >> 18) & 1u) != 0u;
		st.dispersion = double(float((code >> 19) & 31u) * (1.0f / 16.0f));
		return st;
	}

	SurfaceClosure FoldSpecularTransmission(const SurfaceClosure& c, double weight, Vec3 albedo, bool thin, double dispersion) {
		if (c.kind != ClosureKind::Slab || !(weight > 0.0 || MaxComponent(albedo) > 0.0)) return c;
		SurfaceClosure out = c;
		const double keep = 1.0 - std::clamp(weight, 0.0, 1.0);
		for (int k = 0; k < 3; ++k) out.payload[size_t(k)] *= keep;
		out.payload[11] = PackSlabSpecularTransmission(albedo, thin, dispersion);
		return out;
	}

	void SetSlabTransmissionInside(bool inside) { g_transmissionInside = inside; }
	bool SlabTransmissionInside() { return g_transmissionInside; }

	SlabParameters SlabClosureParameters(const SurfaceClosure& c) {
		SlabParameters p;
		p.diffuseAlbedo = PayloadVec3(c.payload, 0);
		p.roughness = PayloadW(c.payload, 0);
		p.f0 = PayloadVec3(c.payload, 1);
		p.diffuseRoughness = PayloadW(c.payload, 1);
		p.f90 = PayloadVec3(c.payload, 2);
		return p;
	}

	SurfaceClosure MakeFuzzClosure(const FuzzParameters& p, Vec3 normal, double weight, int cover) {
		SurfaceClosure c;
		c.kind = ClosureKind::Fuzz;
		PutRow(c.payload, 0, p.color, p.roughness);
		c.normal = normal;
		c.weight = weight;
		c.cover = cover;
		return c;
	}

	FuzzParameters FuzzClosureParameters(const SurfaceClosure& c) { return { PayloadVec3(c.payload, 0), PayloadW(c.payload, 0) }; }

	SurfaceCover MakeFuzzCover(const FuzzParameters& p, double coverage, Vec3 normal, double weight, int parent) {
		SurfaceCover c;
		c.kind = CoverKind::Fuzz;
		PutRow(c.payload, 0, p.color, p.roughness);
		c.normal = normal;
		c.coverage = coverage;
		c.weight = weight;
		c.parent = parent;
		return c;
	}

	FuzzParameters FuzzCoverParameters(const SurfaceCover& c) { return { PayloadVec3(c.payload, 0), PayloadW(c.payload, 0) }; }

	SurfaceCover MakeDielectricCover(const DielectricCoverParameters& p, double coverage, Vec3 normal, double weight, int parent) {
		SurfaceCover c;
		c.parent = parent;
		c.kind = CoverKind::Dielectric;
		PutRow(c.payload, 0, p.transmittance, p.roughness);
		PutRow(c.payload, 1, p.f0, std::clamp(p.darkening, 0.0, 1.0));
		PutRow(c.payload, 2, p.f90, 0.0);
		c.normal = normal;
		c.coverage = coverage;
		c.weight = weight;
		return c;
	}

	DielectricCoverParameters DielectricCoverParametersOf(const SurfaceCover& c) {
		DielectricCoverParameters p;
		p.transmittance = PayloadVec3(c.payload, 0);
		p.roughness = PayloadW(c.payload, 0);
		p.f0 = PayloadVec3(c.payload, 1);
		p.f90 = PayloadVec3(c.payload, 2);
		p.darkening = PayloadW(c.payload, 1);
		return p;
	}

	SurfaceExtension MakeGlintExtension(const GlintContext& c, uint32_t closure, double strength) {
		SurfaceExtension e;
		e.kind = ExtensionKind::Glint;
		e.payload = { double(c.cell[0]), double(c.cell[1]), c.fraction[0], c.fraction[1], c.sigma[0], c.sigma[1], c.sigma[2], c.microRoughness,
			double(c.level), c.blend, 0.0, 0.0 };
		e.closure = closure;
		e.strength = strength;
		return e;
	}

	GlintContext GlintExtensionContext(const SurfaceExtension& e) {
		GlintContext c;
		c.cell = { uint32_t(e.payload[0]), uint32_t(e.payload[1]) };
		c.fraction = { e.payload[2], e.payload[3] };
		c.sigma = { e.payload[4], e.payload[5], e.payload[6] };
		c.microRoughness = e.payload[7];
		c.level = uint32_t(e.payload[8]);
		c.blend = e.payload[9];
		return c;
	}

	SurfaceCover ClosureKindModel::MakeCover(const SurfaceClosure& closure, double coverage, double weight, int parent) const {
		const SlabParameters p = SlabClosureParameters(closure);
		DielectricCoverParameters d;
		d.transmittance = closure.transmittance;
		d.f0 = p.f0;
		d.f90 = p.f90;
		d.roughness = p.roughness;
		return MakeDielectricCover(d, coverage, closure.normal, weight, parent);
	}

	Vec3 CoverKindModel::MeanTransmission(const SlabTables& t, const SurfaceCover& c) const {
		// In float, the sum in the order the generated dispatch takes it.
		float sum[3] = { 0.0f, 0.0f, 0.0f };
		for (size_t k = 0; k < kCoverMeanTransmissionNodes.size(); ++k) {
			const float node = float(kCoverMeanTransmissionNodes[k]);
			const Vec3 tau = Transmission(t, c, node);
			const float w = 2.0f * node * float(kCoverMeanTransmissionWeights[k]);
			sum[0] += float(tau.x) * w;
			sum[1] += float(tau.y) * w;
			sum[2] += float(tau.z) * w;
		}
		return { sum[0], sum[1], sum[2] };
	}

	Vec3 ClosureMediumTransmittance(const SlabParameters& p, double thickness) {
		if (!p.hasMedium) {
			return Splat(0.0);
		}
		if (thickness <= 0.0) {
			return Splat(1.0);
		}
		return PowVec(Clamp01(p.mediumTransmittance), thickness / (std::max)(p.mediumDistance, 1.0e-12));
	}

	SurfaceClosure MakeKindClosure(const SlabParameters& p, Vec3 normal, double weight, int cover) {
		if (p.kind == ClosureKind::Fuzz) {
			return MakeFuzzClosure({ Clamp01(p.diffuseAlbedo), std::clamp(p.roughness, 0.0, 1.0) }, normal, weight, cover);
		}
		const SurfaceClosure base = MakeSlabClosure(p, normal, weight, cover);
		return p.kind == ClosureKind::Slab ? base : KindOf(p.kind).FromBase(base, p.kindRecord);
	}

	SurfaceCover MakeClosureCover(const SlabParameters& p, double crossing, double coverage, Vec3 normal, double weight, int parent) {
		// A kind with its own cover role (Fuzz, or a registered kind with a CoverModel) makes it from its closure; any other the
		// Slab rule's cover of its base Slab closure (ClosureKindModel::MakeCover).
		const ClosureKindModel& kind = KindOf(p.kind);
		const bool own = p.kind == ClosureKind::Fuzz || kind.CoverModel() != nullptr;
		SurfaceClosure closure = own ? MakeKindClosure(p, normal) : MakeSlabClosure(p, normal);
		closure.transmittance = p.kind == ClosureKind::Fuzz ? Splat(1.0) : ClosureMediumTransmittance(p, (std::max)(crossing, 0.0));
		return own ? kind.MakeCover(closure, coverage, weight, parent) : KindOf(ClosureKind::Slab).MakeCover(closure, coverage, weight, parent);
	}

	double GgxReflectionPdf(double alpha, Vec3 l, Vec3 v) {
		if (v.z <= 0.0) return 0.0;
		const Vec3 sum = l + v;
		const double len = Length(sum);
		if (len <= 1.0e-12) return 0.0;
		const Vec3 h = sum * (1.0 / len);
		if (Dot(v, h) <= 0.0 || h.z <= 0.0) return 0.0;
		const double g1 = 1.0 / (1.0 + Lambda(alpha, v.z));
		return g1 * GgxDLocal(alpha, h) / (4.0 * v.z);
	}

	namespace {
		// The bound's k (Tokuyoshi and Eto 2024, eq. 5): the spherical cap's lower end -k vs.z instead of -vs.z, so most visible
		// normals whose reflection falls below the horizon are never drawn. Its anisotropic form takes the smaller alpha (loose,
		// still a bound).
		double BoundedVndfK(double ax, double ay, Vec3 v) {
			const double a = std::clamp((std::min)(ax, ay), 0.0, 1.0);
			const double s = 1.0 + std::sqrt(v.x * v.x + v.y * v.y);
			const double a2 = a * a, s2 = s * s;
			return (1.0 - a2) * s2 / (s2 + a2 * v.z * v.z);
		}
	} // namespace

	Vec3 SampleGgxVisibleNormalBounded(Vec3 v, double ax, double ay, double u0, double u1) {
		// Dupuy and Benyoub 2023, "Sampling Visible GGX Normals with Spherical Caps", listing 3 (the same density as Heitz 2018),
		// with Tokuyoshi and Eto 2024's bounded cap for a view above the horizon.
		const Vec3 vs = Normalize({ ax * v.x, ay * v.y, v.z });
		const double b = v.z > 0.0 ? BoundedVndfK(ax, ay, v) * vs.z : vs.z;
		const double phi = 2.0 * kPi * u1;
		const double z = (1.0 - u0) * (1.0 + b) - b;
		const double sinTheta = std::sqrt(std::clamp(1.0 - z * z, 0.0, 1.0));
		const Vec3 c{ sinTheta * std::cos(phi) + vs.x, sinTheta * std::sin(phi) + vs.y, z + vs.z };
		return Normalize({ ax * c.x, ay * c.y, (std::max)(0.0, c.z) });
	}

	double GgxBoundedReflectionPdf(double ax, double ay, Vec3 l, Vec3 v) {
		if (v.z <= 0.0) return 0.0;
		const Vec3 sum = l + v;
		const double len = Length(sum);
		if (len <= 1.0e-12) return 0.0;
		const Vec3 h = sum * (1.0 / len);
		if (Dot(v, h) <= 0.0 || h.z <= 0.0) return 0.0;
		const double x = h.x / ax, y = h.y / ay;
		const double q = x * x + y * y + h.z * h.z;
		const double d = 1.0 / (kPi * ax * ay * q * q);
		// Only half vectors the bounded cap draws: in the stretched space, the cap point o = 2 (m . vs) m - vs of h's direction m
		// lies at o.z >= -k vs.z.
		const Vec3 vs = Normalize({ ax * v.x, ay * v.y, v.z });
		const Vec3 m = Normalize({ h.x / ax, h.y / ay, h.z });
		const double k = BoundedVndfK(ax, ay, v);
		if (2.0 * Dot(m, vs) * m.z - vs.z < -k * vs.z) return 0.0;
		const double t = std::sqrt(ax * ax * v.x * v.x + ay * ay * v.y * v.y + v.z * v.z);
		return d / (2.0 * (k * v.z + t));
	}

	Vec3 SampleCosine(double u0, double u1) {
		const double r = std::sqrt(u0), phi = 2.0 * kPi * u1;
		return { r * std::cos(phi), r * std::sin(phi), std::sqrt((std::max)(0.0, 1.0 - u0)) };
	}

} // namespace slab
