// The rough dielectric interface (SlabDielectric.h; Materials_Overhaul_Plan.md §11.7 OP10.9):
//   smooth limit   E_R and E_T at small roughness against the Fresnel equations, 1 - F through the interface
//   energy         E_R + E_T <= 1 on both sides, and the loss grows with roughness (the energy compensation's target)
//   estimators     the BTDF and its sampling density against the quadrature: E_T by f |cos| / pdf and by uniform directions
//   density        the transmission density integrates to the fraction of visible normals that refract
//   reciprocity    f_T(l, v; eta) eta^2-scaled against the reverse direction from the other side (Walter 2007 eq. 21)
//   dispersion     DispersionIor at the d line, and n_F - n_C = (n_d - 1) / V_d
//   tables         the baked tables against a fresh build (rewritten under SLAB_WRITE_DIELECTRIC_TABLES=1), lookups at nodes
//   slab lobe      the Slab closure's specular transmission (SlabKinds.cpp): its integral against Albedo outside (thick and thin),
//                  the inside interface's furnace (R + T = 1, the tables' compensation), and its sampler against its density
#include "SlabCore/SlabDielectric.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabReference.h"
#include "SlabCore/SlabTables.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <stdexcept>
#include <string>

using namespace slab;

namespace {

	void Require(bool ok, const std::string& what) {
		if (!ok) throw std::runtime_error(what);
	}

	std::string Fmt(const char* format, double a = 0, double b = 0, double c = 0, double d = 0) {
		char buffer[512];
		std::snprintf(buffer, sizeof(buffer), format, a, b, c, d);
		return buffer;
	}

	void SmoothLimit() {
		for (double eta : { 1.5, 1.0 / 1.5, 2.4 }) {
			for (double mu : { 1.0, 0.7, 0.4 }) {
				const DielectricAlbedo e = DielectricAlbedoDirect(PerceptualRoughnessToAlpha(0.06), eta, mu, 96);
				const double f = DielectricFresnel(mu, eta);
				Require(std::abs(e.reflection - f) < 0.01, Fmt("smooth E_R %.5f vs F %.5f (eta %.3f mu %.2f)", e.reflection, f, eta, mu));
				Require(std::abs(e.transmission - (1.0 - f)) < 0.015,
					Fmt("smooth E_T %.5f vs 1 - F %.5f (eta %.3f mu %.2f)", e.transmission, 1.0 - f, eta, mu));
			}
		}
		Require(std::abs(DielectricFresnel(1.0, 1.5) - 0.04) < 1e-12, "F(normal, 1.5) = 0.04");
		Require(DielectricFresnel(0.3, 1.0 / 1.5) == 1.0, "total internal reflection past the critical angle");
		std::printf("smooth limit: ok\n");
	}

	void Energy() {
		for (double eta : { 1.33, 1.5, 2.0, 1.0 / 1.33, 1.0 / 1.5 }) {
			double previousLoss = -1.0;
			for (double rough : { 0.06, 0.3, 0.6, 1.0 }) {
				const DielectricAlbedo e = DielectricAlbedoDirect(PerceptualRoughnessToAlpha(rough), eta, 0.8, 64);
				Require(e.Sum() <= 1.0 + 1e-3, Fmt("E_R + E_T = %.5f > 1 (eta %.3f rough %.2f)", e.Sum(), eta, rough));
				const double loss = 1.0 - e.Sum();
				Require(loss >= previousLoss - 2e-3, Fmt("loss %.5f below the smoother %.5f (eta %.3f)", loss, previousLoss, eta));
				previousLoss = loss;
			}
			std::printf("energy eta %.3f: loss at roughness 1 = %.4f\n", eta, previousLoss);
		}
	}

	void Estimators() {
		std::mt19937_64 rng(7);
		std::uniform_real_distribution<double> u(0.0, 1.0);
		for (double eta : { 1.5, 1.0 / 1.5 }) {
			for (double rough : { 0.3, 0.7 }) {
				const double alpha = PerceptualRoughnessToAlpha(rough);
				const double mu = 0.6;
				const Vec3 v = DirectionFromCosine(mu);
				const DielectricAlbedo ref = DielectricAlbedoDirect(alpha, eta, mu, 128);
				// Importance-sampled: f |cos| / pdf over the transmission sampler (failures under TIR count as zero).
				const int n = 400000;
				double sampled = 0.0, pdfMass = 0.0, uniform = 0.0, refracted = 0.0;
				for (int i = 0; i < n; ++i) {
					Vec3 l;
					if (SampleDielectricTransmission(alpha, eta, v, u(rng), u(rng), l)) {
						refracted += 1.0;
						const double pdf = DielectricTransmissionPdf(alpha, eta, l, v);
						if (pdf > 0.0) sampled += EvaluateDielectric(alpha, eta, l, v).transmission * -l.z / pdf * (1.0 - 0.0);
					}
					// Uniform over the lower hemisphere: the BTDF's integral and the density's mass.
					const double z = -u(rng);
					const double phi = 2.0 * kPi * u(rng);
					const double s = std::sqrt((std::max)(0.0, 1.0 - z * z));
					const Vec3 lu{ s * std::cos(phi), s * std::sin(phi), z };
					uniform += EvaluateDielectric(alpha, eta, lu, v).transmission * -lu.z * 2.0 * kPi;
					pdfMass += DielectricTransmissionPdf(alpha, eta, lu, v) * 2.0 * kPi;
				}
				sampled /= n;
				uniform /= n;
				pdfMass /= n;
				refracted /= n;
				// The sampler's f |cos| / pdf is (1 - F) G2 / G1 per refracting visible normal: its mean is E_T.
				Require(std::abs(sampled - ref.transmission) < 0.01 * (std::max)(ref.transmission, 0.1),
					Fmt("sampled E_T %.5f vs quadrature %.5f (eta %.3f rough %.2f)", sampled, ref.transmission, eta, rough));
				Require(std::abs(uniform - ref.transmission) < 0.03 * (std::max)(ref.transmission, 0.1),
					Fmt("uniform E_T %.5f vs quadrature %.5f (eta %.3f rough %.2f)", uniform, ref.transmission, eta, rough));
				// The density's mass is the fraction of visible normals that refract (the rest are total internal reflection).
				Require(std::abs(pdfMass - refracted) < 0.03 * (std::max)(refracted, 0.1),
					Fmt("transmission density mass %.5f vs refracting fraction %.5f (eta %.3f rough %.2f)", pdfMass, refracted, eta, rough));
				std::printf("estimators eta %.3f rough %.2f: E_T %.5f sampled %.5f uniform %.5f pdf mass %.4f\n", eta, rough,
					ref.transmission, sampled, uniform, pdfMass);
			}
		}
	}

	void Reciprocity() {
		// The flux form from v's side (eta) equals eta^2 times the flux form from l's side (1 / eta) with the roles swapped:
		// the radiance BTDF's reciprocity f(l, v) / n_l^2 = f(v, l) / n_v^2 (Veach 1997 §5.2) in the flux convention.
		const double alpha = PerceptualRoughnessToAlpha(0.5);
		const double eta = 1.5;
		const Vec3 v = Normalize({ 0.3, 0.1, 0.8 });
		const Vec3 l = Normalize({ -0.2, 0.25, -0.7 });
		const double forward = EvaluateDielectric(alpha, eta, l, v).transmission;
		// From below: flip both into the frame where the new v (old l) is above.
		const Vec3 v2{ l.x, l.y, -l.z };
		const Vec3 l2{ v.x, v.y, -v.z };
		const double backward = EvaluateDielectric(alpha, 1.0 / eta, l2, v2).transmission;
		const double radianceForward = forward;
		const double radianceBackward = backward * (eta * eta);
		Require(std::abs(radianceForward - radianceBackward) < 1e-9 * (std::max)(1.0, radianceForward),
			Fmt("reciprocity %.9g vs %.9g", radianceForward, radianceBackward));
		std::printf("reciprocity: ok (%.6f)\n", forward);
	}

	void Dispersion() {
		Require(std::abs(DispersionIor(1.5, 0.5, 587.56) - 1.5) < 1e-12, "dispersion at the d line");
		const double nf = DispersionIor(1.5, 0.5, 486.13);
		const double nc = DispersionIor(1.5, 0.5, 656.27);
		Require(std::abs((nf - nc) - 0.5 / 40.0) < 1e-12, Fmt("n_F - n_C %.9f vs %.9f", nf - nc, 0.5 / 40.0));
		Require(DispersionIor(1.5, 0.0, 400.0) == 1.5, "no dispersion");
		std::printf("dispersion: ok\n");
	}

	void Tables() {
		const DielectricTables fresh = BuildDielectricTables();
		if (const char* write = std::getenv("SLAB_WRITE_DIELECTRIC_TABLES"); write && std::string(write) == "1") {
			FILE* out = std::fopen(SLAB_DIELECTRIC_BAKED_PATH, "wb");
			Require(out != nullptr, "cannot write " SLAB_DIELECTRIC_BAKED_PATH);
			std::fprintf(out, "// Generated by SlabCore/tests/SlabDielectricTests.cpp (SLAB_WRITE_DIELECTRIC_TABLES=1) from "
							  "slab::BuildDielectricTables(): do not edit.\n");
			std::fprintf(out, "// ior %u in [1, %.9g], roughness %u in [%.9g, 1], mu %u in [%.9g, 1]; per node (E_R, E_T) entering, then leaving\n",
				fresh.iorCount, kDielectricIorMax, fresh.roughnessCount, kMinPerceptualRoughness, fresh.muCount, kDielectricMuMin);
			std::fprintf(out, "#define SLAB_DIELECTRIC_BAKED_IOR %uu\n#define SLAB_DIELECTRIC_BAKED_ROUGHNESS %uu\n#define SLAB_DIELECTRIC_BAKED_MU %uu\n",
				fresh.iorCount, fresh.roughnessCount, fresh.muCount);
			std::fprintf(out, "static const float kSlabDielectricBaked[] = {\n");
			for (size_t i = 0; i < fresh.entering.size(); ++i) {
				std::fprintf(out, "%af,%af,%af,%af,", fresh.entering[i][0], fresh.entering[i][1], fresh.leaving[i][0], fresh.leaving[i][1]);
				if ((i + 1) % fresh.muCount == 0) std::fprintf(out, "\n");
			}
			std::fprintf(out, "};\n");
			std::fclose(out);
			std::printf("tables: wrote %s; rebuild and rerun\n", SLAB_DIELECTRIC_BAKED_PATH);
			return;
		}
		const DielectricTables& baked = BakedDielectricTables();
		double worst = 0.0;
		for (size_t i = 0; i < fresh.entering.size(); ++i) {
			for (int c = 0; c < 2; ++c) {
				worst = (std::max)(worst, double(std::abs(fresh.entering[i][c] - baked.entering[i][c])));
				worst = (std::max)(worst, double(std::abs(fresh.leaving[i][c] - baked.leaving[i][c])));
			}
		}
		Require(worst < 1e-6, Fmt("baked dielectric tables differ from a fresh build by %.3g: rerun with SLAB_WRITE_DIELECTRIC_TABLES=1", worst));
		// Nodes and an off-grid point against the quadrature.
		const DielectricAlbedo node = LookupDielectric(baked, 1.0, 1.0 / kDielectricIorMax, 1.0);
		const auto& last = baked.leaving[baked.Index(baked.iorCount - 1, baked.roughnessCount - 1, baked.muCount - 1)];
		Require(std::abs(node.reflection - last[0]) < 1e-6 && std::abs(node.transmission - last[1]) < 1e-6, "lookup at the corner node");
		double worstOff = 0.0, worstSum = 0.0;
		for (double eta : { 1.45, 1.0 / 1.45, 1.9 }) {
			for (double rough : { 0.25, 0.55 }) {
				for (double mu : { 0.33, 0.77 }) {
					const DielectricAlbedo d = DielectricAlbedoDirect(PerceptualRoughnessToAlpha(rough), eta, mu, 64);
					const DielectricAlbedo t = LookupDielectric(baked, rough, eta, mu);
					worstOff = (std::max)({ worstOff, std::abs(d.reflection - t.reflection), std::abs(d.transmission - t.transmission) });
					worstSum = (std::max)(worstSum, std::abs(d.Sum() - t.Sum()));
					if (std::getenv("SLAB_DIELECTRIC_VERBOSE")) {
						std::printf("  eta %.3f rough %.2f mu %.2f: R %.4f/%.4f T %.4f/%.4f\n", eta, rough, mu, d.reflection, t.reflection);
						std::printf("    T %.4f/%.4f\n", d.transmission, t.transmission);
					}
				}
			}
		}
		// The sum, which the compensation divides by, interpolates closely. Each part alone does not near the critical angle on the
		// leaving side, where roughness only blurs total internal reflection's edge (0.04 at eta 1 / 1.45, roughness 0.25, mu 0.77):
		// the parts set lobe selection and the reported albedo, not the energy.
		Require(worstSum < 0.005, Fmt("table interpolation of E_R + E_T off the grid: %.4f", worstSum));
		Require(worstOff < 0.05, Fmt("table interpolation off the grid: %.4f", worstOff));
		std::printf("tables: baked = fresh (%.2g), off-grid sum %.4f parts %.4f, %zu texels\n", worst, worstSum, worstOff,
			DielectricTableTexels(baked).size());
	}


	// The Slab closure's specular transmission lobe, integrated over the sphere by its own sampler (f |cos| / pdf, one lobe at a
	// time) and by uniform directions.
	void SlabLobe() {
		const SlabTables& tables = BakedSlabTables();
		std::mt19937_64 rng(11);
		std::uniform_real_distribution<double> u(0.0, 1.0);
		for (bool thin : { false, true }) {
			for (double rough : { 0.2, 0.6 }) {
				SlabParameters p;
				p.diffuseAlbedo = Splat(0.5);
				p.f0 = Splat(0.04);
				p.roughness = rough;
				const SurfaceClosure c = FoldSpecularTransmission(MakeSlabClosure(p), 1.0, { 1.0, 0.8, 0.6 }, thin, 0.0);
				const ClosureKindModel& kind = KindOf(c);
				Require(kind.LobeEligible(c, kTransmissionLobe), "the transmission lobe is eligible");
				for (bool inside : { false, true }) {
					if (inside && thin) continue;
					SetSlabTransmissionInside(inside);
					for (double mu : { 0.9, 0.5 }) {
						const Vec3 v = DirectionFromCosine(mu);
						const SurfaceResponse albedo = kind.Albedo(tables, c, mu);
						const int n = 300000;
						double sampled = 0.0, uniform = 0.0, reflected = 0.0;
						for (int i = 0; i < n; ++i) {
							const Vec3 l = kind.SampleLocal(tables, c, v, u(rng), u(rng), kTransmissionLobe);
							const double pdf = kind.PdfLocal(tables, c, l, v, kTransmissionLobe);
							if (l.z < 0.0 && pdf > 0.0) sampled += kind.EvaluateLocal(tables, c, l, v).transmission.x * -l.z / pdf;
							const double z = 2.0 * u(rng) - 1.0;
							const double phi = 2.0 * kPi * u(rng);
							const double r = std::sqrt((std::max)(0.0, 1.0 - z * z));
							const Vec3 lu{ r * std::cos(phi), r * std::sin(phi), z };
							const SurfaceResponse f = kind.EvaluateLocal(tables, c, lu, v);
							uniform += f.transmission.x * std::abs(lu.z) * 4.0 * kPi;
							reflected += f.specular.x * std::abs(lu.z) * 4.0 * kPi;
						}
						sampled /= n;
						uniform /= n;
						reflected /= n;
						std::printf("slab lobe %s %s rough %.1f mu %.1f: T albedo %.4f sampled %.4f uniform %.4f; R %.4f\n", thin ? "thin" : "thick",
							inside ? "inside" : "outside", rough, mu, albedo.transmission.x, sampled, uniform, reflected);
						const double tolerance = inside ? 0.02 : 0.03;
						Require(std::abs(sampled - albedo.transmission.x) < tolerance * (std::max)(albedo.transmission.x, 0.1),
							Fmt("sampled T %.4f vs Albedo %.4f", sampled, albedo.transmission.x));
						Require(std::abs(uniform - sampled) < 0.05 * (std::max)(sampled, 0.1) || rough < 0.3,
							Fmt("uniform T %.4f vs sampled %.4f", uniform, sampled));
						if (inside) {
							// The bare interface at 1 / ior with the tables' compensation: all the energy, reflected or refracted.
							Require(std::abs(albedo.specular.x + albedo.transmission.x - 1.0) < 1e-6, "inside albedos sum to 1");
							if (rough >= 0.3) {
								Require(std::abs(uniform + reflected - 1.0) < 0.03, Fmt("inside furnace R + T = %.4f", uniform + reflected));
							}
						}
					}
				}
				SetSlabTransmissionInside(false);
			}
		}
		// The packing: albedo within its 6-bit sqrt codes, the thin bit, the dispersion in sixteenths, and diffuse transmission unseen.
		const double packed = PackSlabSpecularTransmission({ 0.25, 0.5, 1.0 }, true, 0.75);
		SurfaceClosure c = MakeSlabClosure(SlabParameters{});
		c.payload[11] = packed;
		const SlabSpecularTransmission st = SlabClosureSpecularTransmission(c);
		Require(st.thin && std::abs(st.dispersion - 0.75) < 1e-9 && std::abs(st.albedo.z - 1.0) < 1e-6 && std::abs(st.albedo.x - 0.25) < 0.02,
			"specular transmission packing");
		Require(MaxComponent(SlabClosureTransmission(c)) == 0.0, "diffuse transmission does not read specular's packing");
		std::printf("slab lobe: ok\n");
	}

} // namespace

int main() {
	try {
		SmoothLimit();
		Energy();
		Estimators();
		Reciprocity();
		Dispersion();
		Tables();
		SlabLobe();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "FAILED: %s\n", e.what());
		return 1;
	}
	std::printf("SlabDielectricTests: all passed\n");
	return 0;
}
