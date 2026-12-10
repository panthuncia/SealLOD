#include "SlabCore/SlabKinds.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <mutex>
#include <stdexcept>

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

		// The slab BSDF (slabClosureSlab.hlsli): GGX with Turquin's compensation over EON scaled by the specular's energy
		// complement at both directions.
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
				return { MakeSlabClosure(dielectric), MakeSlabClosure(metal), MakeSlabClosure(eon) };
			}

			SurfaceResponse EvaluateLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
				SurfaceResponse r;
				if (l.z <= 0.0 || v.z <= 0.0) return r;
				const SlabParameters p = SlabClosureParameters(c);
				const double alpha = Alpha(t, p.roughness);
				const Vec3 f0 = Clamp01(p.f0), f90 = Clamp01(p.f90);
				const GgxAlbedoTerms ggxL = LookupGgx(t, p.roughness, l.z);
				const GgxAlbedoTerms ggxV = LookupGgx(t, p.roughness, v.z);
				// Specular: D G2 F / (4 mu_l mu_v) with Turquin's compensation.
				const Vec3 h = Normalize(l + v);
				const double g2 = 1.0 / (1.0 + Lambda(alpha, l.z) + Lambda(alpha, v.z));
				r.specular = Schlick(f0, f90, Dot(l, h)) * Compensation(f0, ggxV) * (GgxDLocal(alpha, h) * g2 / (4.0 * l.z * v.z));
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
				r.diffuse = eon * (Splat(1.0) - SpecularAlbedo(f0, f90, ggxL)) * (Splat(1.0) - SpecularAlbedo(f0, f90, ggxV)) / averageComplementSpec;
				return r;
			}

			SurfaceResponse Albedo(const SlabTables& t, const SurfaceClosure& c, double muV) const override {
				SurfaceResponse r;
				if (muV <= 0.0) return r;
				const SlabParameters p = SlabClosureParameters(c);
				const Vec3 f0 = Clamp01(p.f0), f90 = Clamp01(p.f90);
				const Vec3 specular = SpecularAlbedo(f0, f90, LookupGgx(t, p.roughness, muV));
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
				return r;
			}

			SurfaceResponse AverageAlbedo(const SlabTables& t, const SurfaceClosure& c) const override {
				const SlabParameters p = SlabClosureParameters(c);
				const LobeValues a = AverageLobeAlbedo(p, LookupSpecularAverage(t, Clamp01(p.f0), Clamp01(p.f90), p.roughness));
				return { a.diffuse, a.specular };
			}

			bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const override {
				return lobe == kSpecularLobe || MaxComponent(PayloadVec3(c.payload, 0)) > 0.0;
			}

			Vec3 SampleLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 v, double u0, double u1, uint32_t lobe) const override {
				if (lobe == kSpecularLobe) {
					const Vec3 h = SampleGgxVisibleNormal(v, Alpha(t, PayloadW(c.payload, 0)), u0, u1);
					return h * (2.0 * Dot(v, h)) - v;
				}
				return SampleCosine(u0, u1);
			}

			double PdfLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v, uint32_t lobe) const override {
				if (lobe == kSpecularLobe) return GgxReflectionPdf(Alpha(t, PayloadW(c.payload, 0)), l, v);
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
				const Vec3 reflected = SpecularAlbedo(Clamp01(p.f0), Clamp01(p.f90), LookupGgx(t, p.roughness, m));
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

			SurfaceResponse EvaluateLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
				SurfaceResponse r;
				if (l.z <= 0.0 || v.z <= 0.0) return r;
				const FuzzParameters p = FuzzClosureParameters(c);
				const FuzzLtc ltc = LookupFuzz(t, std::clamp(p.roughness, 0.0, 1.0), v.z);
				if (ltc.aInv <= kFuzzMinAInv) return r;
				double cs, sn;
				ViewAzimuth(v, cs, sn);
				const Vec3 lv = { l.x * cs + l.y * sn, -l.x * sn + l.y * cs, l.z };
				r.specular = Clamp01(p.color) * (ltc.reflectance * FuzzLtcDensity(ltc, lv) / l.z);
				return r;
			}

			SurfaceResponse Albedo(const SlabTables& t, const SurfaceClosure& c, double muV) const override {
				SurfaceResponse r;
				if (muV <= 0.0) return r;
				const FuzzParameters p = FuzzClosureParameters(c);
				const FuzzLtc ltc = LookupFuzz(t, std::clamp(p.roughness, 0.0, 1.0), muV);
				if (ltc.aInv > kFuzzMinAInv) r.specular = Clamp01(p.color) * ltc.reflectance;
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
				return Splat(ltc.aInv > kFuzzMinAInv ? 1.0 - ltc.reflectance : 1.0);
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

		// The Glint variant (slabVariantGlint.hlsli, SlabGlint.h).
		class GlintVariantModel final : public VariantKindModel {
		public:
			VariantKind Id() const override { return VariantKind::Glint; }
			std::string_view Name() const override { return "GLINT"; }
			std::string_view HlslType() const override { return "SlabVariantGlint"; }
			std::string_view HlslInclude() const override { return "slabVariantGlint.hlsli"; }
			std::vector<SurfaceVariant> ExampleVariants() const override {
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
				return { MakeGlintVariant(dense, 0), MakeGlintVariant(sparse, 0) };
			}
			double Modulation(const SurfaceVariant& d, double alpha, Vec3 h) const override { return GlintModulation(GlintVariantContext(d), alpha, h); }
		};

		const GlintVariantModel kGlintVariant;
		const VariantKindModel* const kVariantKinds[] = { &kGlintVariant };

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
			KindList<VariantKindModel> variants{ std::span<const VariantKindModel* const>(kVariantKinds) };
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
		void Register(KindList<Kind>& list, const Kind& kind, std::string_view what) {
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
			list.all.push_back(&kind);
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
			{ "The BSDF per channel, no cosine, local frame (normal on +z); zero when either direction is below the horizon.",
				"SlabSurfaceResponse", "EvaluateLocal", "SlabSurfaceClosure c, float3 l, float3 v", "c, l, v", "(SlabSurfaceResponse)0" },
			{ "The directional albedo of each channel at mu_v (closed form).", "SlabSurfaceResponse", "Albedo", "SlabSurfaceClosure c, float muV", "c, muV",
				"(SlabSurfaceResponse)0" },
			{ "The albedo averaged over the views, cosine weighted: what a cover above sees bounce back.", "SlabSurfaceResponse", "AverageAlbedo",
				"SlabSurfaceClosure c", "c", "(SlabSurfaceResponse)0" },
			{ "Whether the lobe (SLAB_LOBE_SPECULAR, SLAB_LOBE_DIFFUSE) can scatter at all; a lobe that cannot gets no samples.", "bool", "LobeEligible",
				"SlabSurfaceClosure c, uint lobe", "c, lobe", "false" },
			{ "A direction from the lobe's sampler for view v (local frame), u in [0, 1)^2.", "float3", "SampleLocal",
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

		constexpr KindMethod kVariantMethods[] = {
			{ "S(h): the factor on D at the half vector h (the closure's local frame), whose GGX alpha is alpha; zero below the horizon.", "float",
				"Modulation", "SlabSurfaceVariant d, float alpha, float3 h", "d, alpha, h", "1.0f" },
		};

		void WriteInterface(std::string& out, std::string_view name, std::string_view doc, std::span<const KindMethod> methods) {
			out += std::format("// {}\ninterface {}\n{{\n", doc, name);
			for (size_t i = 0; i < methods.size(); ++i) {
				const KindMethod& m = methods[i];
				out += std::format("{}    // {}\n    {} {}({});\n", i == 0 ? "" : "\n", m.doc, m.result, m.name, m.parameters);
			}
			out += "};\n\n";
		}

		// The dispatch over kinds; an id none of them has goes to defaultPrefix's function of the same method (the built-in
		// dispatch hands it to the registered one), or, without one, returns the method's fallback.
		template <class Kind>
		void WriteDispatch(std::string& out, std::string_view prefix, std::string_view idPrefix, std::string_view self,
			std::span<const Kind* const> kinds, std::span<const KindMethod> methods, std::string_view defaultPrefix) {
			for (const KindMethod& m : methods) {
				out += std::format("{} {}{}({})\n{{\n    switch ({}.kind)\n    {{\n", m.result, prefix, m.name, m.parameters, self);
				for (const Kind* kind : kinds) {
					out += std::format("    case {}{}:\n    {{\n        {} kind;\n        return kind.{}({});\n    }}\n", idPrefix, kind->Name(),
						kind->HlslType(), m.name, m.arguments);
				}
				if (defaultPrefix.empty()) {
					out += std::format("    default:\n        return {};\n    }}\n}}\n\n", m.fallback);
				} else {
					out += std::format("    default:\n        return {}{}({});\n    }}\n}}\n\n", defaultPrefix, m.name, m.arguments);
				}
			}
		}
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

	const VariantKindModel& KindOf(VariantKind kind) {
		const VariantKindModel* found = TheRegistry().variants.Find(uint32_t(kind));
		if (found == nullptr) throw std::out_of_range(std::format("unknown variant kind {}", uint32_t(kind)));
		return *found;
	}

	std::span<const VariantKindModel* const> VariantKinds() { return TheRegistry().variants.all; }

	void RegisterClosureKind(const ClosureKindModel& kind) {
		std::lock_guard lock(TheRegistry().mutex);
		Register(TheRegistry().closures, kind, "closure");
	}

	void RegisterCoverKind(const CoverKindModel& kind) {
		std::lock_guard lock(TheRegistry().mutex);
		Register(TheRegistry().covers, kind, "cover");
	}

	void RegisterVariantKind(const VariantKindModel& kind) {
		std::lock_guard lock(TheRegistry().mutex);
		Register(TheRegistry().variants, kind, "variant");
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
		return !r.closures.Registered().empty() || !r.covers.Registered().empty() || !r.variants.Registered().empty();
	}

	const ClosureKindModel* FindClosureKind(std::string_view name) { return TheRegistry().closures.FindName(name); }

	std::string GenerateKindsHlsl() {
		std::string out;
		out += "#ifndef SLAB_KINDS_HLSLI\n#define SLAB_KINDS_HLSLI\n\n";
		out += "// Generated by SlabCore's GenerateKindsHlsl (SlabCore/SlabKinds.h) from its kind registry: do not edit. Change the\n"
			   "// registry and run SlabSurfaceTests with SLAB_WRITE_KINDS_HLSL=1 to rewrite it; SlabSurfaceTests fails while the two differ.\n"
			   "// slabSurface.hlsli includes it after the types and helpers kinds use. A kind is a struct implementing ISlabClosureKind or\n"
			   "// ISlabCoverKind over its payload (SlabSurfaceClosure.p0..p2, SlabSurfaceCover.p0..p2), a distribution variant one\n"
			   "// implementing ISlabDistributionVariant over SlabSurfaceVariant.p0..p2; DXC rejects one that misses a method or changes a\n"
			   "// signature. Its CPU twin is a ClosureKindModel, CoverKindModel or VariantKindModel in SlabCore, which the same tests\n"
			   "// compare it with.\n\n";
		for (const ClosureKindModel* kind : kClosureKinds) out += std::format("#define SLAB_CLOSURE_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		for (const CoverKindModel* kind : kCoverKinds) out += std::format("#define SLAB_COVER_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		for (const VariantKindModel* kind : kVariantKinds) out += std::format("#define SLAB_VARIANT_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		out += "\n";
		WriteInterface(out, "ISlabClosureKind",
			"A closure kind: a BSDF with two lobes, SLAB_LOBE_SPECULAR answering in the specular channel and SLAB_LOBE_DIFFUSE in the diffuse.",
			kClosureMethods);
		WriteInterface(out, "ISlabCoverKind", "A cover kind: an interface over closures, summarised by its transmission and interreflection.",
			kCoverMethods);
		WriteInterface(out, "ISlabDistributionVariant",
			"A distribution variant: a factor on one closure's specular D with mean 1, so the closure's F, G, albedos and sampler stay its own.",
			kVariantMethods);
		// Through the module's shader prefix: the kinds live in the materials module's shaders/include/ (MaterialsShaders/include/).
		for (const ClosureKindModel* kind : kClosureKinds) out += std::format("#include \"MaterialsShaders/include/{}\"\n", kind->HlslInclude());
		for (const CoverKindModel* kind : kCoverKinds) out += std::format("#include \"MaterialsShaders/include/{}\"\n", kind->HlslInclude());
		for (const VariantKindModel* kind : kVariantKinds) out += std::format("#include \"MaterialsShaders/include/{}\"\n", kind->HlslInclude());
		out += "\n// The kinds modules registered (ids 16 and up) and their dispatch, which the defaults below call: generated for the registry\n"
			   "// when the renderer starts (GenerateRegisteredKindsHlsl), the materials module's stub (none registered) otherwise.\n"
			   "#include \"MaterialsKinds/slabRegisteredKinds.hlsli\"\n\n";
		WriteDispatch<ClosureKindModel>(out, "SlabClosureKind", "SLAB_CLOSURE_KIND_", "c", std::span<const ClosureKindModel* const>(kClosureKinds),
			kClosureMethods, "SlabRegisteredClosureKind");
		WriteDispatch<CoverKindModel>(out, "SlabCoverKind", "SLAB_COVER_KIND_", "c", std::span<const CoverKindModel* const>(kCoverKinds), kCoverMethods,
			"SlabRegisteredCoverKind");
		WriteDispatch<VariantKindModel>(out, "SlabVariantKind", "SLAB_VARIANT_KIND_", "d", std::span<const VariantKindModel* const>(kVariantKinds),
			kVariantMethods, "SlabRegisteredVariantKind");
		out += "#endif // SLAB_KINDS_HLSLI\n";
		return out;
	}

	std::string GenerateRegisteredKindsHlsl() {
		const Registry& r = TheRegistry();
		const std::vector<const ClosureKindModel*> closures = r.closures.Registered();
		const std::vector<const CoverKindModel*> covers = r.covers.Registered();
		const std::vector<const VariantKindModel*> variants = r.variants.Registered();
		std::string out;
		out += "#ifndef SLAB_REGISTERED_KINDS_HLSLI\n#define SLAB_REGISTERED_KINDS_HLSLI\n\n";
		out += "// Generated by SlabCore's GenerateRegisteredKindsHlsl (SlabCore/SlabKinds.h) for the kinds modules registered: do not edit.\n"
			   "// slabKinds.hlsli includes it after the built-in kinds; its dispatch takes the ids the built-in dispatch does not know.\n\n";
		// How many closure kinds can be a pixel's extension kind: lighting compiles the extension's loads out without one.
		out += std::format("#define SLAB_REGISTERED_CLOSURE_KIND_COUNT {}u\n", closures.size());
		for (const ClosureKindModel* kind : closures) out += std::format("#define SLAB_CLOSURE_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		for (const CoverKindModel* kind : covers) out += std::format("#define SLAB_COVER_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		for (const VariantKindModel* kind : variants) out += std::format("#define SLAB_VARIANT_KIND_{} {}u\n", kind->Name(), uint32_t(kind->Id()));
		// A registered kind's include is a full path under its module's shader prefix.
		for (const ClosureKindModel* kind : closures) out += std::format("#include \"{}\"\n", kind->HlslInclude());
		for (const CoverKindModel* kind : covers) out += std::format("#include \"{}\"\n", kind->HlslInclude());
		for (const VariantKindModel* kind : variants) out += std::format("#include \"{}\"\n", kind->HlslInclude());
		out += "\n";
		WriteDispatch<ClosureKindModel>(out, "SlabRegisteredClosureKind", "SLAB_CLOSURE_KIND_", "c", closures, kClosureMethods, {});
		WriteDispatch<CoverKindModel>(out, "SlabRegisteredCoverKind", "SLAB_COVER_KIND_", "c", covers, kCoverMethods, {});
		WriteDispatch<VariantKindModel>(out, "SlabRegisteredVariantKind", "SLAB_VARIANT_KIND_", "d", variants, kVariantMethods, {});
		out += "// Closure 0 of a pixel whose extension kind is kind (SlabStorageHeader.extensionKind), built as a Slab closure and turned\n"
			   "// into that kind with its record (the materials.surface.slab-ext plane); 0 or an unknown kind leaves it a Slab closure.\n"
			   "SlabSurfaceClosure SlabExtensionClosureFromBase(uint kind, SlabSurfaceClosure base, uint4 record)\n{\n    switch (kind)\n    {\n";
		for (const ClosureKindModel* kind : closures) {
			out += std::format("    case SLAB_CLOSURE_KIND_{}:\n    {{\n        {} k;\n        return k.FromBase(base, record);\n    }}\n", kind->Name(),
				kind->HlslType());
		}
		out += "    default:\n        return base;\n    }\n}\n\n";
		out += "// A registered closure kind's record from its parameters, count floats in record order (the rest take the kind's defaults):\n"
			   "// ClosureKindModel::EncodeRecord on the GPU, for material programs (materialKernel.hlsli). Zero for an unknown kind.\n"
			   "uint4 SlabExtensionEncodeRecord(uint kind, float4 parameters, uint count)\n{\n    switch (kind)\n    {\n";
		for (const ClosureKindModel* kind : closures) {
			out += std::format("    case SLAB_CLOSURE_KIND_{}:\n    {{\n        {} k;\n        return k.EncodeRecord(parameters, count);\n    }}\n",
				kind->Name(), kind->HlslType());
		}
		out += "    default:\n        return uint4(0u, 0u, 0u, 0u);\n    }\n}\n\n";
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

	SurfaceVariant MakeGlintVariant(const GlintContext& c, uint32_t closure) {
		SurfaceVariant d;
		d.kind = VariantKind::Glint;
		d.payload = { double(c.cell[0]), double(c.cell[1]), c.fraction[0], c.fraction[1], c.sigma[0], c.sigma[1], c.sigma[2], c.microRoughness,
			double(c.level), c.blend, 0.0, 0.0 };
		d.closure = closure;
		return d;
	}

	GlintContext GlintVariantContext(const SurfaceVariant& d) {
		GlintContext c;
		c.cell = { uint32_t(d.payload[0]), uint32_t(d.payload[1]) };
		c.fraction = { d.payload[2], d.payload[3] };
		c.sigma = { d.payload[4], d.payload[5], d.payload[6] };
		c.microRoughness = d.payload[7];
		c.level = uint32_t(d.payload[8]);
		c.blend = d.payload[9];
		return c;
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

	Vec3 SampleCosine(double u0, double u1) {
		const double r = std::sqrt(u0), phi = 2.0 * kPi * u1;
		return { r * std::cos(phi), r * std::sin(phi), std::sqrt((std::max)(0.0, 1.0 - u0)) };
	}

} // namespace slab
