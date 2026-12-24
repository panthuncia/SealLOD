// SlabKindGenericGpuTests (P5b.5, OP8.1; docs/material/Materials_Module_Plan.md stage 11): every slab kind's HLSL twin against
// its SlabCore model on WARP, called through the generated dispatch, built-in and registered kinds alike. The test registers the
// example kind defined outside the materials module (EXTERNAL_DIFFUSE, Plugins/ExampleMaterialKinds) and the test kinds
// (Plugins/ExampleMaterialKinds/tests/TestKinds.h: TEST_RIPPLE, a two-unit extension; TEST_VEIL, a closure kind with a 32-byte
// record and its own cover role), writes the registered kinds' dispatch (GenerateRegisteredKindsHlsl) and the kinds' HLSL to a
// temporary folder, and compiles with that folder ahead of the runtime directory on the include path, as the renderer registers
// MaterialsKinds/ for registered kinds.
//
// Per kind, at each of its examples: closures over a spread of lights and views (EvaluateLocal, Albedo, AverageAlbedo,
// LobeEligible, PdfLocal, SampleLocal and the pdf there, Shape, GuideInverseEss); covers over mu and below albedos
// (Transmission, Interreflection, MeanRoundTrip, Roughness); extensions over half vectors (Modulation), and each extension's
// stored words (PayloadOf of the CPU's Encode, Units; a registered kind's GPU Encode bit for bit); each registered closure kind's
// record round trip: its GPU EncodeRecord (SlabRegisteredClosureKindEncodeRecord) of 0-8 parameters bit for bit against
// EncodeRecord, then FromBase of a Slab closure with that record (SlabRegisteredClosureKindFromBase); and every closure kind's
// cover role (MakeCover; a registered kind's through SlabRegisteredClosureKindMakeCover).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include <ExampleMaterialKinds/ExampleKinds.h>
#include "TestKinds.h"
#include <ORGMaterials/Slab/SlabDielectric.h>
#include <ORGMaterials/Slab/SlabKinds.h>
#include <ORGMaterials/Slab/SlabSurface.h>
#include <ORGMaterials/Slab/SlabTables.h>
#include <ORGMaterials/Slab/SlabThinMedium.h>
#include "SlabGpuHarness.h"

using namespace org::materials::slab;
using namespace slab_gpu_test;

namespace {

	// Mirrors KindCase in tests/data/slab_kind_generic_test.hlsl.
	struct KindCase {
		uint32_t header[4];
		float p0[4];
		float p1[4];
		float p2[4];
		float l[4];
		float v[4];
		float u[4];
		float u1[4];
		float belowDiffuse[4];
		float belowSpecular[4];
		uint32_t words0[4];
		uint32_t words1[4];
		float normalWeight[4];
		int32_t cover[4];
		float base0[4];
		float base1[4];
		float base2[4];
		float coverage[4];
	};
	static_assert(sizeof(KindCase) == 16 * 18);
	constexpr size_t kOutputs = 10;

	void PutPayload(KindCase& k, const KindPayload& p) {
		for (int i = 0; i < 4; ++i) {
			k.p0[i] = float(p[i]);
			k.p1[i] = float(p[4 + i]);
			k.p2[i] = float(p[8 + i]);
		}
	}

	void PutParameters(KindCase& k, const std::vector<double>& parameters) {
		for (size_t j = 0; j < parameters.size() && j < 8; ++j) (j < 4 ? k.u[j] : k.u1[j - 4]) = float(parameters[j]);
	}

	double PayloadError(const float* gpu, const KindPayload& ref) {
		double error = 0.0;
		for (int j = 0; j < 12; ++j) {
			if (!std::isfinite(gpu[j])) return 1.0e30;
			error = (std::max)(error, std::abs(double(gpu[j]) - ref[j]) / (std::abs(ref[j]) + 1.0e-3));
		}
		return error;
	}

	// The payload as the GPU holds it (float), so the CPU model sees the same inputs.
	KindPayload AsFloat(const KindPayload& p) {
		KindPayload out;
		for (size_t i = 0; i < p.size(); ++i) out[i] = double(float(p[i]));
		return out;
	}

	void Put(float* out, Vec3 v, double w = 0.0) {
		out[0] = float(v.x);
		out[1] = float(v.y);
		out[2] = float(v.z);
		out[3] = float(w);
	}

	Vec3 AsFloat(Vec3 v) { return { double(float(v.x)), double(float(v.y)), double(float(v.z)) }; }
	Vec3 Get(const float* p) { return { p[0], p[1], p[2] }; }
	double Frac(double x) { return x - std::floor(x); }

	// Relative error against the CPU's largest channel plus an absolute floor.
	double TripleError(const float* gpu, Vec3 ref, double floor) {
		const double r[3] = { ref.x, ref.y, ref.z };
		const double scale = (std::max)({ std::abs(ref.x), std::abs(ref.y), std::abs(ref.z) }) + floor;
		double worst = 0.0;
		for (int ch = 0; ch < 3; ++ch) {
			if (!std::isfinite(gpu[ch])) return 1.0e30;
			worst = (std::max)(worst, std::abs(double(gpu[ch]) - r[ch]) / scale);
		}
		return worst;
	}

	double ScalarError(float gpu, double ref, double floor) {
		if (!std::isfinite(gpu)) return 1.0e30;
		return std::abs(double(gpu) - ref) / (std::abs(ref) + floor);
	}

	struct Metric {
		const char* name;
		double tolerance;
		double worst = 0.0;
		std::string where;
		size_t failures = 0;
		void Add(double error, const std::string& at) {
			if (error > worst || !std::isfinite(error)) {
				worst = std::isfinite(error) ? error : 1.0e30;
				where = at;
			}
			if (!(error <= tolerance) && failures++ < 5) std::printf("FAIL %s: %s error %.3g > %.3g\n", at.c_str(), name, error, tolerance);
		}
	};

	std::string ReadFile(const std::filesystem::path& path) {
		std::ifstream in(path, std::ios::binary);
		Require(bool(in), "cannot read " + path.string());
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	void WriteFile(const std::filesystem::path& path, const std::string& text) {
		std::filesystem::create_directories(path.parent_path());
		std::ofstream out(path, std::ios::binary | std::ios::trunc);
		out << text;
		Require(bool(out), "cannot write " + path.string());
	}

} // namespace

int main() {
	try {
		example_kinds::RegisterExampleKinds({});
		test_kinds::RegisterTestKinds();
		RegisterExtensionKind(ThinFilmExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(AnisotropyExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(F82Extension(), kind_modules::kMaterials);
		RegisterExtensionKind(InteriorExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(DiffuseTransmissionExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(SubsurfaceExtension(), kind_modules::kMaterials);
		RegisterExtensionKind(SpecularTransmissionExtension(), kind_modules::kMaterials);
		RegisterClosureKind(ThinMediumKind(), kind_modules::kMaterials); // D139 (its HLSL resolves under MaterialsShaders/, the test's include root)
		CloseKindRegistration();
		// The registered kinds' dispatch and the example kind's HLSL under the prefixes the generated file includes them by.
		const std::filesystem::path generated = std::filesystem::temp_directory_path() / ("SlabKindGenericGpuTests-" + std::to_string(GetCurrentProcessId()));
		WriteFile(generated / "MaterialsKinds" / "slabRegisteredKinds.hlsli", GenerateRegisteredKindsHlsl());
		for (const char* name : { "externalDiffuse.hlsli", "externalTwoTone.hlsli", "exampleBrush.hlsli" }) {
			WriteFile(generated / "ExampleKindsShaders" / name, ReadFile(std::filesystem::path(EXAMPLE_KINDS_SHADER_DIR) / name));
		}
		for (const char* name : { "testRipple.hlsli", "testVeil.hlsli" }) {
			WriteFile(generated / "TestKinds" / name, ReadFile(std::filesystem::path(TEST_KINDS_SHADER_DIR) / name));
		}

		const SlabTables& tables = BakedSlabTables();
		std::vector<KindCase> cases;
		std::vector<std::string> labels;
		struct Expected {
			int category = 0;
			const ClosureKindModel* closure = nullptr;
			const CoverKindModel* cover = nullptr;
			const ExtensionKindModel* extension = nullptr;
			SurfaceClosure c;
			SurfaceCover k;
			SurfaceExtension d;
			Vec3 l, v, u, belowDiffuse, belowSpecular;
			double mu = 0.0, alpha = 0.0, spread = 0.0;
			uint32_t lobe = 0;
			KindWords record{};
			bool registered = false;
			LocalFrame frame{};
			SlabParameters base{};
			double strength = 0.0;
		};
		std::vector<Expected> expected;

		std::vector<Vec3> views;
		for (double theta : { 0.05, 0.5, 1.0, 1.35, 1.5 }) views.push_back(DirectionFromAngles(theta, 2.4 * theta + 0.3));
		std::vector<Vec3> lights;
		for (int t = 0; t < 4; ++t) {
			for (int p = 0; p < 4; ++p) lights.push_back(DirectionFromAngles((double(t) + 0.5) / 4.0 * 0.62 * kPi, (double(p) + 0.25 * t) / 4.0 * 2.0 * kPi));
		}
		lights.push_back(DirectionFromAngles(0.75 * kPi, 1.0)); // below the horizon

		size_t closureKinds = 0, registeredClosureKinds = 0, registeredExtensionKinds = 0, coverRoles = 0;
		for (const ClosureKindModel* kind : ClosureKinds()) {
			++closureKinds;
			const std::vector<SurfaceClosure> examples = kind->ExampleClosures();
			for (size_t e = 0; e < examples.size(); ++e) {
				SurfaceClosure c = examples[e];
				c.payload = AsFloat(c.payload);
				for (size_t vi = 0; vi < views.size(); ++vi) {
					for (size_t li = 0; li < lights.size(); ++li) {
						Expected x;
						x.category = 0;
						x.closure = kind;
						x.c = c;
						x.l = AsFloat(lights[li]);
						x.v = AsFloat(views[vi]);
						const double n = double(cases.size()) + 1.0;
						x.u = AsFloat(Vec3{ Frac(n * 0.7548776662466927), Frac(n * 0.5698402909980532), 0.0 });
						x.lobe = uint32_t(li % kLobesPerClosure);
						KindCase k{};
						k.header[0] = 0;
						k.header[1] = uint32_t(kind->Id());
						k.header[2] = x.lobe;
						PutPayload(k, c.payload);
						Put(k.l, x.l);
						Put(k.v, x.v);
						Put(k.u, x.u);
						cases.push_back(k);
						expected.push_back(x);
						labels.push_back(std::string(kind->Name()) + " example " + std::to_string(e) + " view " + std::to_string(vi) + " light " + std::to_string(li));
					}
				}
			}
			// A registered kind from a Slab closure (an extension pixel's closure 0).
			if (IsRegisteredKindId(uint32_t(kind->Id()))) {
				++registeredClosureKinds;
				SlabParameters p;
				p.diffuseAlbedo = { 0.5, 0.4, 0.3 };
				p.roughness = 0.35;
				p.diffuseRoughness = 0.2;
				SurfaceClosure base = MakeSlabClosure(p, Normalize({ 0.1, -0.2, 1.0 }), 0.75, 1);
				base.payload = AsFloat(base.payload);
				base.normal = AsFloat(base.normal);
				base.weight = double(float(base.weight));
				for (std::vector<double> parameters : { std::vector<double>{}, std::vector<double>{ 0.6 }, std::vector<double>{ 1.0, 0.2 },
						 std::vector<double>{ 0.3, 1.0, 0.5 }, std::vector<double>{ 0.3, 1.0, 0.5, 0.25 }, std::vector<double>{ 1.7, -0.2, 2.5, 0.123456789 },
						 std::vector<double>{ 0.9, 0.1, 0.4, 0.6, 0.35, 0.7, 0.2, 0.05 } }) {
					if (parameters.size() > kind->RecordWords()) continue;
					for (double& value : parameters) value = double(float(value)); // as the GPU holds them
					Expected x;
					x.category = 3;
					x.closure = kind;
					x.c = base;
					x.record = kind->EncodeRecord(parameters);
					KindCase k{};
					k.header[0] = 3;
					k.header[1] = uint32_t(kind->Id());
					k.header[2] = uint32_t(parameters.size());
					PutParameters(k, parameters);
					PutPayload(k, base.payload);
					Put(k.normalWeight, base.normal, base.weight);
					k.cover[0] = base.cover;
					cases.push_back(k);
					expected.push_back(x);
					labels.push_back(std::string(kind->Name()) + " from base, " + std::to_string(parameters.size()) + " parameter(s)");
				}
			}
			// The cover role: the kind's first example in a top, over a base Slab closure of its interface and a medium's T(1).
			{
				SlabParameters p;
				p.diffuseAlbedo = { 0.5, 0.4, 0.3 };
				p.f0 = { 0.05, 0.04, 0.03 };
				p.f90 = { 1.0, 0.9, 0.8 };
				p.roughness = 0.3;
				const Vec3 normal = AsFloat(Normalize({ 0.2, 0.1, 1.0 }));
				SurfaceClosure baseClosure = MakeSlabClosure(p, normal);
				baseClosure.payload = AsFloat(baseClosure.payload);
				SurfaceClosure closure = kind->ExampleClosures().front();
				closure.payload = AsFloat(closure.payload);
				closure.normal = normal;
				closure.weight = 1.0;
				const Vec3 transmittance = AsFloat(Vec3{ 0.7, 0.5, 0.3 });
				const double coverage = double(0.8f), weight = double(0.6f);
				const int parent = 2;
				Expected x;
				x.category = 5;
				x.closure = kind;
				// A kind with its own role makes its cover from its closure; any other kind's is the Slab rule on its base Slab
				// closure (MakeClosureCover).
				const bool own = kind->Id() == ClosureKind::Fuzz || kind->CoverModel() != nullptr;
				SurfaceClosure roleClosure = own ? closure : baseClosure;
				roleClosure.transmittance = transmittance;
				x.k = (own ? *kind : KindOf(ClosureKind::Slab)).MakeCover(roleClosure, coverage, weight, parent);
				KindCase k{};
				k.header[0] = 5;
				k.header[1] = uint32_t(kind->Id());
				PutPayload(k, closure.payload);
				Put(k.normalWeight, normal, weight);
				Put(k.belowDiffuse, transmittance);
				for (int j = 0; j < 4; ++j) {
					k.base0[j] = float(baseClosure.payload[j]);
					k.base1[j] = float(baseClosure.payload[4 + j]);
					k.base2[j] = float(baseClosure.payload[8 + j]);
				}
				k.coverage[0] = float(coverage);
				k.cover[0] = parent;
				cases.push_back(k);
				expected.push_back(x);
				labels.push_back(std::string(kind->Name()) + " cover role");
				++coverRoles;
			}
		}
		for (const CoverKindModel* kind : CoverKinds()) {
			const std::vector<SurfaceCover> examples = kind->ExampleCovers();
			for (size_t e = 0; e < examples.size(); ++e) {
				SurfaceCover c = examples[e];
				c.payload = AsFloat(c.payload);
				for (double mu : { 0.02, 0.2, 0.5, 0.8, 1.0 }) {
					for (Vec3 below : { Vec3{ 0.0, 0.0, 0.0 }, Vec3{ 0.5, 0.3, 0.1 }, Vec3{ 0.95, 0.95, 0.95 } }) {
						Expected x;
						x.category = 1;
						x.cover = kind;
						x.k = c;
						x.mu = double(float(mu));
						// Mostly diffuse beneath at the higher mu, mostly specular at the lower ones, so a cover's spread term
						// (SlabLobeSpread) is read where it matters.
						x.belowDiffuse = AsFloat(below * (mu > 0.6 ? 1.0 : 0.05));
						x.belowSpecular = AsFloat(below * (mu > 0.6 ? 0.1 : 0.9));
						x.spread = double(float(0.7 * mu));
						KindCase k{};
						k.header[0] = 1;
						k.header[1] = uint32_t(kind->Id());
						PutPayload(k, c.payload);
						k.v[3] = float(mu);
						Put(k.belowDiffuse, x.belowDiffuse);
						Put(k.belowSpecular, x.belowSpecular);
						k.belowSpecular[3] = float(x.spread);
						cases.push_back(k);
						expected.push_back(x);
						labels.push_back(std::string(kind->Name()) + " example " + std::to_string(e) + " mu " + std::to_string(mu));
					}
				}
			}
		}
		for (const ExtensionKindModel* kind : ExtensionKinds()) {
			const std::vector<SurfaceExtension> examples = kind->ExampleExtensions();
			for (size_t e = 0; e < examples.size(); ++e) {
				SurfaceExtension d = examples[e];
				d.payload = AsFloat(d.payload);
				if (kind->Interface() == ExtensionInterface::Interior) {
					// An Interior extension (OP10.4): its medium from the payload.
					Expected x;
					x.category = 6;
					x.extension = kind;
					x.d = d;
					KindCase k{};
					k.header[0] = 6;
					k.header[1] = uint32_t(kind->Id());
					k.header[2] = 3u;
					PutPayload(k, d.payload);
					cases.push_back(k);
					expected.push_back(x);
					labels.push_back(std::string(kind->Name()) + " example " + std::to_string(e));
					continue;
				}
				if (kind->Interface() != ExtensionInterface::Distribution) {
					// A Fresnel or Frame extension: its factor or turned frame and modulation over views, then Bake of a Slab base.
					const bool fresnel = kind->Interface() == ExtensionInterface::Fresnel;
					for (int i = 0; i < 24; ++i) {
						Expected x;
						x.category = 6;
						x.extension = kind;
						x.d = d;
						KindCase k{};
						k.header[0] = 6;
						k.header[1] = uint32_t(kind->Id());
						k.header[2] = fresnel ? 1u : 2u;
						PutPayload(k, d.payload);
						x.alpha = double(float(i % 3 == 0 ? 0.05 : i % 3 == 1 ? 0.2 : 0.6));
						x.l = AsFloat(DirectionFromAngles(0.45 * kPi * (i + 0.5) / 24.0, 0.61 * i));
						x.v = AsFloat(DirectionFromAngles(0.4 * kPi * (23.5 - i) / 24.0, 2.3 + 0.37 * i));
						Put(k.l, x.l, x.alpha);
						x.mu = double(float((i + 0.5) / 24.0));
						Put(k.v, x.v, x.mu);
						x.u = AsFloat(Vec3{ 0.02 + 0.04 * (i % 5), 0.04 + 0.2 * (i % 4), 0.9 - 0.03 * i }); // f0
						x.belowDiffuse = AsFloat(Vec3{ 1.0, 1.0 - 0.02 * i, 0.8 + 0.01 * (i % 7) });     // f90
						Put(k.u, x.u);
						Put(k.u1, x.belowDiffuse);
						const LocalFrame frame = MakeLocalFrame(Normalize(Vec3{ std::sin(0.3 * i), std::cos(0.7 * i), 1.2 }));
						x.frame = { AsFloat(frame.t), AsFloat(frame.b), AsFloat(frame.n) };
						Put(k.belowDiffuse, x.frame.t);
						Put(k.belowSpecular, x.frame.b);
						Put(k.normalWeight, x.frame.n);
						// The Slab base: f0 p1.rgb, f90 p2.rgb, the perceptual roughness p0.w.
						x.base.f0 = x.u;
						x.base.f90 = x.belowDiffuse;
						x.base.roughness = double(float(0.05 + 0.04 * i));
						x.strength = double(float(i % 4 == 0 ? 0.0 : i % 4 == 1 ? 1.0 : 0.25 + 0.1 * i / 4.0));
						const float b0[4] = { 0.5f, 0.5f, 0.5f, float(x.base.roughness) };
						const float b1[4] = { float(x.base.f0.x), float(x.base.f0.y), float(x.base.f0.z), 0.0f };
						const float b2[4] = { float(x.base.f90.x), float(x.base.f90.y), float(x.base.f90.z), 0.0f };
						std::memcpy(k.base0, b0, sizeof(b0));
						std::memcpy(k.base1, b1, sizeof(b1));
						std::memcpy(k.base2, b2, sizeof(b2));
						k.coverage[0] = float(x.strength);
						cases.push_back(k);
						expected.push_back(x);
						labels.push_back(std::string(kind->Name()) + " example " + std::to_string(e) + " case " + std::to_string(i));
					}
					continue;
				}
				for (double alpha : { 0.1, 0.4 }) {
					for (int i = 0; i < 24; ++i) {
						Expected x;
						x.category = 2;
						x.extension = kind;
						x.d = d;
						x.alpha = double(float(alpha));
						x.l = AsFloat(DirectionFromAngles(0.5 * kPi * (i + 0.5) / 24.0 * 0.9, 0.61 * i));
						KindCase k{};
						k.header[0] = 2;
						k.header[1] = uint32_t(kind->Id());
						PutPayload(k, d.payload);
						Put(k.l, x.l, x.alpha);
						cases.push_back(k);
						expected.push_back(x);
						labels.push_back(std::string(kind->Name()) + " example " + std::to_string(e) + " alpha " + std::to_string(alpha) + " h " + std::to_string(i));
					}
				}
			}
			// The stored words: PayloadOf of Encode's words for a spread of parameter lists; a registered kind's GPU Encode.
			const bool registered = IsRegisteredKindId(uint32_t(kind->Id()));
			registeredExtensionKinds += registered ? 1 : 0;
			for (std::vector<double> parameters : { std::vector<double>{}, std::vector<double>{ 0.3 }, std::vector<double>{ 0.8, 4.0 }, std::vector<double>{ 1.4, 6.6 },
					 std::vector<double>{ 101.0, 57.0, 0.37, 0.81, 0.04, 0.012, 0.032, 0.02, 9.0, 0.6 } }) {
				if (registered && parameters.size() > 4 * kind->Units()) continue; // the Glint takes its ten payload values
				for (double& value : parameters) value = double(float(value));
				Expected x;
				x.category = 4;
				x.extension = kind;
				x.registered = registered;
				x.record = kind->Encode(parameters);
				KindCase k{};
				k.header[0] = 4;
				k.header[1] = uint32_t(kind->Id());
				k.header[2] = uint32_t(parameters.size());
				k.header[3] = registered ? 1u : 0u;
				PutParameters(k, parameters);
				std::memcpy(k.words0, x.record.data(), sizeof(k.words0));
				std::memcpy(k.words1, x.record.data() + 4, sizeof(k.words1));
				cases.push_back(k);
				expected.push_back(x);
				labels.push_back(std::string(kind->Name()) + " words, " + std::to_string(parameters.size()) + " parameter(s)");
			}
		}
		Require(registeredClosureKinds == 4, "the example kinds (EXTERNAL_DIFFUSE, EXTERNAL_TWO_TONE), TEST_VEIL and THIN_MEDIUM are registered");
		Require(registeredExtensionKinds == 9, "EXAMPLE_BRUSH, TEST_RIPPLE, THIN_FILM, ANISOTROPY, F82, INTERIOR, DIFFUSE_TRANSMISSION, SUBSURFACE and SPECULAR_TRANSMISSION are registered");

		const std::vector<std::wstring> includes = { generated.wstring(), SLAB_GPU_TEST_INCLUDE_DIR };
		const auto shader = CompileComputeShader(SLAB_KIND_GENERIC_TEST_SHADER, includes, {});
		const std::vector<std::array<float, 2>> dielectric = DielectricTableTexels(BakedDielectricTables());
		const std::vector<uint8_t> bytes = RunOnGpu(shader, { Bytes(cases), Bytes(tables.ggx), Bytes(tables.fon), Bytes(tables.average), Bytes(tables.fuzz),
			Bytes(dielectric) },
			cases.size() * kOutputs * sizeof(float) * 4, static_cast<uint32_t>((cases.size() + 63) / 64));
		std::vector<float> gpu(cases.size() * kOutputs * 4);
		std::memcpy(gpu.data(), bytes.data(), bytes.size());
		std::error_code ec;
		std::filesystem::remove_all(generated, ec);

		// Tolerances: float32 against double over identical tables, from the measured worst errors (2026-12-08) with margin;
		// responses near zero are judged against an absolute floor. A sampled direction's pdf and value are compared at the GPU's
		// own direction.
		Metric evaluate{ "evaluate", 2.0e-5 }, albedo{ "albedo", 5.0e-5 }, average{ "average albedo", 2.0e-5 }, pdf{ "pdf", 2.0e-5 };
		Metric sampleDirection{ "sample direction", 2.0e-4 }, samplePdf{ "sample pdf", 2.0e-4 }, shape{ "shape", 2.0e-5 }, guide{ "guide", 2.0e-4 };
		Metric eligible{ "lobe eligible", 0.0 }, transmission{ "transmission", 2.0e-5 }, interreflection{ "interreflection", 2.0e-5 };
		Metric roundTrip{ "mean round trip", 2.0e-5 }, modulation{ "modulation", 2.0e-3 }, fromBase{ "from base", 1.0e-6 };
		Metric meanTransmission{ "mean transmission", 2.0e-5 }; // D176: the cover's own or the four-point default
		Metric encodeRecord{ "encode record", 0.0 }; // bit for bit
		Metric payloadOf{ "payload of", 1.0e-6 }, encode{ "encode", 0.0 }, coverRole{ "cover role", 1.0e-6 };
		Metric interior{ "interior", 1.0e-6 };
		Metric fresnelFactor{ "fresnel factor", 2.0e-5 }, tangentFrame{ "tangent frame", 1.0e-6 }, frameModulation{ "frame modulation", 2.0e-5 };
		Metric bake{ "bake", 2.0e-5 }; // fresnel, frame, bake: measured 2026-12-15 (2e-6, 6e-8, 5e-7, 5e-7)
		for (size_t i = 0; i < cases.size(); ++i) {
			const Expected& x = expected[i];
			const float* out = &gpu[i * kOutputs * 4];
			const std::string& at = labels[i];
			if (x.category == 0) {
				const ClosureKindModel& kind = *x.closure;
				const SurfaceResponse f = kind.EvaluateLocal(tables, x.c, x.l, x.v);
				evaluate.Add((std::max)(TripleError(out + 0, f.diffuse, 1.0e-3), TripleError(out + 4, f.specular, 1.0e-3)), at);
				eligible.Add((out[3] != 0.0f) != kind.LobeEligible(x.c, 0) || (out[7] != 0.0f) != kind.LobeEligible(x.c, 1) ? 1.0 : 0.0, at);
				const SurfaceResponse a = kind.Albedo(tables, x.c, x.v.z);
				albedo.Add((std::max)(TripleError(out + 8, a.diffuse, 1.0e-3), TripleError(out + 12, a.specular, 1.0e-3)), at);
				guide.Add(ScalarError(out[11], kind.GuideInverseEss(tables, x.c, x.v.z), 1.0e-3), at);
				const ClosureShape s = kind.Shape(tables, x.c);
				shape.Add((std::max)({ ScalarError(out[15], s.roughness, 1.0e-3), TripleError(out + 28, s.diffuseColor, 1.0e-3),
							  TripleError(out + 32, s.specularColor, 1.0e-3) }),
					at);
				const SurfaceResponse avg = kind.AverageAlbedo(tables, x.c);
				average.Add((std::max)(TripleError(out + 16, avg.diffuse, 1.0e-3), TripleError(out + 20, avg.specular, 1.0e-3)), at);
				pdf.Add(ScalarError(out[19], kind.PdfLocal(tables, x.c, x.l, x.v, x.lobe), 1.0e-3), at);
				if (kind.LobeEligible(x.c, x.lobe)) {
					const Vec3 sampled = kind.SampleLocal(tables, x.c, x.v, x.u.x, x.u.y, x.lobe);
					const Vec3 gl = Get(out + 24);
					sampleDirection.Add(MaxComponent({ std::abs(gl.x - sampled.x), std::abs(gl.y - sampled.y), std::abs(gl.z - sampled.z) }), at);
					samplePdf.Add(ScalarError(out[27], kind.PdfLocal(tables, x.c, AsFloat(gl), x.v, x.lobe), 1.0e-3), at);
				}
			} else if (x.category == 1) {
				const CoverKindModel& kind = *x.cover;
				transmission.Add(TripleError(out + 0, kind.Transmission(tables, x.k, x.mu), 1.0e-3), at);
				const CoverScale g = kind.Interreflection(tables, x.k, x.belowDiffuse, x.belowSpecular, x.belowSpecular * x.spread);
				interreflection.Add((std::max)({ TripleError(out + 4, g.diffuse, 1.0e-3), TripleError(out + 8, g.specular, 1.0e-3),
										TripleError(out + 12, g.emission, 1.0e-3) }),
					at);
				roundTrip.Add((std::max)(TripleError(out + 16, kind.MeanRoundTrip(tables, x.k), 1.0e-3), ScalarError(out[19], kind.Roughness(tables, x.k), 1.0e-3)), at);
				meanTransmission.Add(TripleError(out + 20, kind.MeanTransmission(tables, x.k), 1.0e-3), at);
			} else if (x.category == 2) {
				// S has mean 1: an absolute floor of 1e-2 on that scale.
				modulation.Add(ScalarError(out[0], x.extension->Modulation(x.d, x.alpha, x.l, MakeLocalFrame({ 0.0, 0.0, 1.0 })), 1.0e-2), at);
			} else if (x.category == 6) {
				const ExtensionKindModel& kind = *x.extension;
				if (kind.Interface() == ExtensionInterface::Interior) {
					const SurfaceInterior m = kind.Interior(x.d);
					interior.Add((std::max)({ TripleError(out + 0, m.sigmaA, 1.0e-3), ScalarError(out[3], m.g, 1.0e-3), TripleError(out + 4, m.sigmaS, 1.0e-3),
									 ScalarError(out[7], m.thinWalled ? 1.0 : 0.0, 1.0) }),
						at);
					continue;
				}
				if (kind.Interface() == ExtensionInterface::Fresnel) {
					fresnelFactor.Add(TripleError(out + 0, kind.FresnelFactor(x.d, x.u, x.belowDiffuse, x.mu), 1.0e-3), at);
				} else {
					const LocalFrame f = kind.TangentFrame(x.d, x.frame);
					tangentFrame.Add((std::max)({ TripleError(out + 0, f.t, 1.0), TripleError(out + 4, f.b, 1.0), TripleError(out + 8, f.n, 1.0) }), at);
					frameModulation.Add(ScalarError(out[3], kind.FrameModulation(x.d, x.alpha, x.l, x.v), 1.0e-2), at);
				}
				const SlabParameters b = kind.Bake(x.d, x.strength, x.base);
				bake.Add((std::max)({ ScalarError(out[19], b.roughness, 1.0e-3), TripleError(out + 20, b.f0, 1.0e-3), TripleError(out + 24, b.f90, 1.0e-3) }), at);
			} else if (x.category == 4) {
				double error = PayloadError(out, x.extension->PayloadOf(x.record));
				if (uint32_t(out[12]) != x.extension->Units()) error = 1.0e30;
				payloadOf.Add(error, at);
				if (x.registered) {
					uint32_t words[8];
					std::memcpy(words, out + 16, sizeof(words));
					encode.Add(std::memcmp(words, x.record.data(), sizeof(words)) == 0 ? 0.0 : 1.0, at);
				}
			} else if (x.category == 5) {
				const SurfaceCover& c = x.k;
				double error = PayloadError(out, c.payload);
				error = (std::max)(error, TripleError(out + 12, c.normal, 1.0e-3));
				error = (std::max)({ error, ScalarError(out[15], c.coverage, 1.0e-3), ScalarError(out[16], c.weight, 1.0e-3) });
				if (int(out[17]) != c.parent || uint32_t(out[18]) != uint32_t(c.kind)) error = 1.0e30;
				coverRole.Add(error, at);
			} else {
				const SurfaceClosure c = x.closure->FromBase(x.c, x.record);
				double error = PayloadError(out, c.payload);
				error = (std::max)(error, TripleError(out + 12, c.normal, 1.0e-3));
				error = (std::max)(error, ScalarError(out[15], c.weight, 1.0e-3));
				if (uint32_t(out[16]) != uint32_t(c.kind) || int(out[17]) != c.cover) error = 1.0e30;
				fromBase.Add(error, at);
				uint32_t gpuRecord[8];
				std::memcpy(gpuRecord, out + 20, sizeof(gpuRecord));
				encodeRecord.Add(std::memcmp(gpuRecord, x.record.data(), sizeof(gpuRecord)) == 0 ? 0.0 : 1.0, at);
			}
		}
		std::printf("%zu cases: %zu closure kinds (%zu registered, %zu cover roles), %zu cover kinds, %zu extension kinds (%zu registered)\n", cases.size(),
			closureKinds, registeredClosureKinds, coverRoles, CoverKinds().size(), ExtensionKinds().size(), registeredExtensionKinds);
		size_t failures = 0;
		for (const Metric* m : { &evaluate, &eligible, &albedo, &guide, &shape, &average, &pdf, &sampleDirection, &samplePdf, &transmission, &interreflection,
				 &roundTrip, &meanTransmission, &modulation, &fromBase, &encodeRecord, &payloadOf, &encode, &coverRole, &fresnelFactor,
				 &tangentFrame, &frameModulation, &bake, &interior }) {
			std::printf("  %-18s worst %.3g (tolerance %.3g) at %s\n", m->name, m->worst, m->tolerance, m->where.c_str());
			failures += m->failures;
		}
		Require(failures == 0, std::to_string(failures) + " comparisons outside tolerance");
		std::puts("SlabKindGenericGpuTests passed");
		return 0;
	}
	catch (const std::exception& e) {
		std::fprintf(stderr, "SlabKindGenericGpuTests failed: %s\n", e.what());
		return 1;
	}
}
