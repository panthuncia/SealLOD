// Gate T2 of the materials overhaul (Materials_Overhaul_Plan.md §11 OP3; docs/material/Materials_Codegen.md §7): every fixture
// material's generated HLSL (SlabCore GenerateProgramHlsl), compiled with DXC and run on WARP through the kernel skeleton with a
// test host, matches the f64 reference (MaterialReference) with the instance's binary32 values, per slice:
//   surface     closures by label (parameters, normal, glint), the form's response and emission (NormalFormModel), C and U
//               (the generated code's own and the form's), the occlusion
//   coverage    EvaluateCoverage and the alpha cutoff
//   displacement, occlusion, blend exports
//   gradients   every texture sample's coordinate and screen gradients against EvaluateGradients
// at several sample points with seeded gradients. Value graphs of the fixtures run as blend exports. The material library's
// parallax (orgm_openpbr_surface with a height slot) runs with the fixtures: its orgm_parallax_uv HLSL (MaterialsShaders/include/
// materialParallax.hlsli) against the CPU twin, through the marched coordinate every sample reads (Materials_Cutover.md stage
// 4b); its displacement output (stage 4c), EvaluateDisplacement against the reference, from an atlas in UV set 1 read untransformed
// and clamped, and from a height map under the UV transform; object triplanar (stage 4d), orgmlib's MaterialX function with
// lazy taps. Runtime gates (D193 (b)): a gated layer open, closed, and closed in a program generated without gates. With
// --testsuite, MaterialX's stdlib test documents' value graphs (compiled, and a sample of them run).
//
//   MaterialsCodegenGpuTests --mtlx-libraries <dir> --orgmlib <dir> <fixture.mtlx>... [--testsuite <dir>]

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <format>
#include <future>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "SlabGpuHarness.h"

#include <ORGMaterials/MaterialDynamicRecord.h>
#include <ORGMaterials/MaterialInstanceData.h>
#include <ORGMaterials/MaterialProgramSources.h>
#include <ORGMaterials/MaterialsMtlx.h>
#include <ORGMaterials/Skyrim/SkyrimMaterial.h>
#include <ORGMaterials/Graph/MaterialCompiler.h>
#include <ORGMaterials/Graph/MaterialDerivatives.h>
#include <ORGMaterials/Graph/MaterialHlsl.h>
#include <ORGMaterials/Graph/MaterialLibrary.h>
#include <ORGMaterials/Slab/ParallelFor.h>
#include <ORGMaterials/Graph/MaterialProgram.h>
#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/Graph/MaterialReference.h>
#include <ORGMaterials/Slab/SlabFit.h>
#include <ORGMaterials/Slab/SlabKinds.h>
#include <ORGMaterials/Slab/SlabNormalForm.h>
#include <ORGMaterials/Slab/SlabTables.h>

using namespace slab_gpu_test;
using namespace org::materials::slab;
using namespace org::materials::graph;
namespace mtlx = org::materials::mtlx;
using org::materials::graph::Diagnostic;
using org::materials::graph::Severity;
using org::materials::graph::Value;

namespace {

	struct Arguments {
		std::string mtlxLibraries;
		std::string orgmlib;
		std::string testsuite;
		std::vector<std::string> fixtures;
	} g_args;

	const mtlx::Libraries &Libs() {
		static const std::shared_ptr<const mtlx::Libraries> libs = mtlx::Libraries::Load(g_args.mtlxLibraries, g_args.orgmlib);
		return *libs;
	}

	// EXTERNAL_DIFFUSE (kind id 16) as mix3_kinds.mtlx declares it (MaterialCompilerFixtureTests' stand-in).
	class ExternalDiffuseStandIn final : public ClosureKindModel {
	  public:
		ClosureKind Id() const override { return static_cast<ClosureKind>(16); }
		std::string_view Name() const override { return "EXTERNAL_DIFFUSE"; }
		std::string_view HlslType() const override { return "ExternalDiffuse"; }
		std::string_view HlslInclude() const override { return "externalDiffuse.hlsli"; }
		SurfaceResponse EvaluateLocal(const SlabTables &, const SurfaceClosure &c, Vec3 l, Vec3 v) const override {
			SurfaceResponse r;
			if (l.z > 0.0 && v.z > 0.0) {
				r.diffuse = AlbedoOf(c) * (1.0 / kPi);
			}
			return r;
		}
		SurfaceResponse Albedo(const SlabTables &, const SurfaceClosure &c, double) const override { return {AlbedoOf(c), Splat(0.0)}; }
		SurfaceResponse AverageAlbedo(const SlabTables &, const SurfaceClosure &c) const override { return {AlbedoOf(c), Splat(0.0)}; }
		bool LobeEligible(const SurfaceClosure &, uint32_t lobe) const override { return lobe == kDiffuseLobe; }
		Vec3 SampleLocal(const SlabTables &, const SurfaceClosure &, Vec3, double u0, double u1, uint32_t) const override {
			const double r = std::sqrt(u0), phi = 2.0 * kPi * u1;
			return {r * std::cos(phi), r * std::sin(phi), std::sqrt(std::max(0.0, 1.0 - u0))};
		}
		double PdfLocal(const SlabTables &, const SurfaceClosure &, Vec3 l, Vec3, uint32_t) const override { return l.z > 0.0 ? l.z / kPi : 0.0; }
		ClosureShape Shape(const SlabTables &, const SurfaceClosure &c) const override { return {1.0, AlbedoOf(c), Splat(0.0)}; }
		double GuideInverseEss(const SlabTables &, const SurfaceClosure &, double) const override { return 1.0; }
		KindWords EncodeRecord(std::span<const double> p) const override {
			return {std::bit_cast<uint32_t>(static_cast<float>(p.empty() ? 0.0 : p[0])), 0u, 0u, 0u};
		}
		SurfaceClosure FromBase(const SurfaceClosure &base, const KindWords &) const override {
			const Vec3 albedo = SlabClosureParameters(base).diffuseAlbedo;
			SurfaceClosure c;
			c.kind = Id();
			c.payload[0] = albedo.x;
			c.payload[1] = albedo.y;
			c.payload[2] = albedo.z;
			c.normal = base.normal;
			c.weight = base.weight;
			c.cover = base.cover;
			return c;
		}
		std::vector<SurfaceClosure> ExampleClosures() const override { return {}; }

	  private:
		static constexpr double kPi = 3.14159265358979323846;
		static Vec3 AlbedoOf(const SurfaceClosure &c) { return {c.payload[0], c.payload[1], c.payload[2]}; }
	};

	// A registered kind with a published schema (OP5 stage 4e): the stand-in's lobe, a record of sigma and an RGB tint clamped to
	// [0, 1] (EncodeRecord's defaults 0.5 and white, as RecordInputs states them), registered with RegisteredKindSchema as
	// org::materials::RegisterClosureKind does.
	class TintedKindStandIn final : public ClosureKindModel {
	  public:
		ClosureKind Id() const override { return static_cast<ClosureKind>(17); }
		std::string_view Name() const override { return "CODEGEN_TINTED"; }
		std::string_view HlslType() const override { return "CodegenTinted"; }
		std::string_view HlslInclude() const override { return "codegenTinted.hlsli"; }
		SurfaceResponse EvaluateLocal(const SlabTables &t, const SurfaceClosure &c, Vec3 l, Vec3 v) const override { return m_lobe.EvaluateLocal(t, c, l, v); }
		SurfaceResponse Albedo(const SlabTables &t, const SurfaceClosure &c, double mu) const override { return m_lobe.Albedo(t, c, mu); }
		SurfaceResponse AverageAlbedo(const SlabTables &t, const SurfaceClosure &c) const override { return m_lobe.AverageAlbedo(t, c); }
		bool LobeEligible(const SurfaceClosure &c, uint32_t lobe) const override { return m_lobe.LobeEligible(c, lobe); }
		Vec3 SampleLocal(const SlabTables &t, const SurfaceClosure &c, Vec3 v, double u0, double u1, uint32_t lobe) const override {
			return m_lobe.SampleLocal(t, c, v, u0, u1, lobe);
		}
		double PdfLocal(const SlabTables &t, const SurfaceClosure &c, Vec3 l, Vec3 v, uint32_t lobe) const override {
			return m_lobe.PdfLocal(t, c, l, v, lobe);
		}
		ClosureShape Shape(const SlabTables &t, const SurfaceClosure &c) const override { return m_lobe.Shape(t, c); }
		double GuideInverseEss(const SlabTables &t, const SurfaceClosure &c, double mu) const override { return m_lobe.GuideInverseEss(t, c, mu); }
		KindWords EncodeRecord(std::span<const double> p) const override {
			const auto at = [&](size_t k, double fallback) {
				return std::bit_cast<uint32_t>(static_cast<float>(std::clamp(k < p.size() ? p[k] : fallback, 0.0, 1.0)));
			};
			return {at(0, 0.5), at(1, 1.0), at(2, 1.0), at(3, 1.0)};
		}
		std::vector<KindRecordInput> RecordInputs() const override {
			return {{"sigma", 1, false, {0.5, 0.0, 0.0, 0.0}}, {"tint", 3, true, {1.0, 1.0, 1.0, 0.0}}};
		}
		SurfaceClosure FromBase(const SurfaceClosure &base, const KindWords &record) const override {
			SurfaceClosure c = m_lobe.FromBase(base, record);
			c.kind = Id();
			for (int k = 0; k < 3; ++k) {
				c.payload[k] *= std::bit_cast<float>(record[1 + k]);
			}
			return c;
		}
		std::vector<SurfaceClosure> ExampleClosures() const override { return {}; }

	  private:
		ExternalDiffuseStandIn m_lobe;
	};

	void RegisterTestKind() {
		static const ExternalDiffuseStandIn kind;
		if (!FindClosureKind(kind.Name())) {
			RegisterClosureKind(kind, kind_modules::kExamples);
		}
		static const TintedKindStandIn tinted;
		if (!FindClosureKind(tinted.Name())) {
			RegisterClosureKind(tinted, kind_modules::kExamples);
			RegisterKindSchema(RegisteredKindSchema(tinted));
		}
	}

	// MaterialCompilerFixtureTests' providers.
	const ProviderRegistry &Providers() {
		static const ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			const auto add = [&](const char *name, BaseType type, ProviderDomain domain = ProviderDomain::Surface) {
				ProviderRegistration p;
				p.name = name;
				p.type = {type, Space::None};
				p.domain = domain;
				r.Register(std::move(p));
			};
			add("paint.color", BaseType::Color3);
			add("terrain.height", BaseType::Float, ProviderDomain::Field);
			add("terrain.layerWeights", BaseType::Vector4, ProviderDomain::Field);
			add("weather.wetness", BaseType::Float, ProviderDomain::Field);
			add("test.parallax_scale", BaseType::Float);
			add("test.parallax_steps", BaseType::Float);
			ProviderRegistration st;
			st.name = "st";
			st.type = {BaseType::Vector2, Space::None};
			st.requirements.bits = kRequireTexcoord;
			r.Register(std::move(st));
			// record_list.mtlx's record list (OP9.2): UV set 0 in kSplatGrid cells, served through the descriptor heap (heap buffers 0 and 1)
			// (materials_program_host.hlsli: the state at row 0, the export at row 4). test.unregistered stays unregistered.
			add("test.splat_index", BaseType::Integer);
			ProviderRegistration splats;
			splats.name = "test.splats";
			splats.shape = ProviderShape::ResourceView;
			splats.addressing = "uv";
			splats.exportName = "TestSplatRecords";
			splats.stateResource = "TestSplatState";
			splats.requirements.bits = kRequireTexcoord;
			// arr, vol and cube: texture_handles.mtlx's handles beyond 2D.
			splats.record = *ParseRecordSchema("tint:color3, weight:float, tex:filename, arr:orgmtexture2darray, vol:orgmtexture3d, cube:orgmtexturecube");
			if (HasErrors(r.Register(std::move(splats)))) {
				throw std::runtime_error("test.splats does not register");
			}
			return r;
		}();
		return registry;
	}

	// record_list.mtlx's records per cell (test.splats): cell 0 holds two, cell 1 three, one without a texture. The handles beyond
	// 2D (texture_handles.mtlx) are empty in cell 0's first record and cell 1's last.
	constexpr uint32_t kSplatGrid[2] = {2, 1};
	constexpr uint32_t kListStateRows = 4;
	std::vector<std::vector<RecordValues>> SplatCells() {
		const auto record = [](Value tint, double weight, const char *tex, bool dims = true) {
			const auto handle = [&](BaseType type, const char *file) {
				Value v = Value::Filename(dims ? file : "");
				v.type = type;
				return v;
			};
			return RecordValues{{"tint", tint},
								{"weight", Value::Float(weight)},
								{"tex", Value::Filename(tex)},
								{"arr", handle(BaseType::TextureArray, "C:/textures/layers.dds")},
								{"vol", handle(BaseType::Texture3D, tex[0] ? tex : "C:/textures/volume.dds")},
								{"cube", handle(BaseType::TextureCube, "C:/textures/sky.dds")}};
		};
		return {{record(Value::Color3(0.8, 0.5, 0.3), 0.25, "C:/textures/splat_a.png", false), record(Value::Color3(0.1, 0.9, 0.4), 0.75, "C:/textures/splat_b.png")},
				{record(Value::Color3(0.6, 0.6, 0.2), 0.4, "C:/textures/splat_c.png"), record(Value::Color3(0.3, 0.2, 0.9), 0.6, ""),
				 record(Value::Color3(0.5, 0.5, 0.5), 0.1, "C:/textures/splat_a.png", false)}};
	}

	constexpr uint32_t kPoints = 6;
	constexpr uint32_t kClosureFloats = 36;

	double Frac(double x) { return x - std::floor(x); }
	uint32_t Fnv32(std::string_view s) {
		uint32_t h = 2166136261u;
		for (char c : s) {
			h = (h ^ static_cast<uint8_t>(c)) * 16777619u;
		}
		return h;
	}

	// The test texture (materials_program_host.hlsli MaterialsTestTexel).
	std::array<double, 4> TestTexel(uint32_t file, double u, double v) {
		const double k = Frac(static_cast<double>(static_cast<float>(file) * 0.618034f));
		const double tau = 6.28318530718;
		return {0.5 + 0.35 * std::sin(tau * (u + k)), 0.5 + 0.35 * std::cos(tau * (v + 0.5 * k)), 0.5 + 0.3 * std::sin(tau * (u + v + 0.25 * k)),
				0.6 + 0.3 * std::cos(tau * (u - v + k))};
	}
	uint32_t FileId(const std::string &file) { return Fnv32(file) % 997u + 1u; }
	// The handles beyond 2D (materials_program_host.hlsli MaterialsHostSampleTexture2DArray/3D/Cube): a 2D array of 4 layers,
	// each its own test texture; a 3D texture and a cube read as smooth functions of the coordinate and the normalised direction.
	std::array<double, 4> TestTexelDims(const TextureQuery &q) {
		const uint32_t file = FileId(q.file);
		switch (q.handle) {
		case BaseType::TextureArray:
			return TestTexel(file + 101u * static_cast<uint32_t>(std::clamp(q.layer, 0, 3)), q.uv[0], q.uv[1]);
		case BaseType::Texture3D:
			return TestTexel(file, q.coord[0] + 0.5 * q.coord[2], q.coord[1] - 0.25 * q.coord[2]);
		case BaseType::TextureCube: {
			const double l = std::sqrt(q.coord[0] * q.coord[0] + q.coord[1] * q.coord[1] + q.coord[2] * q.coord[2]);
			const double x = q.coord[0] / l, y = q.coord[1] / l, z = q.coord[2] / l;
			return TestTexel(file, 0.5 * x + 0.25 * z, 0.5 * y - 0.125 * z);
		}
		default:
			return TestTexel(file, q.uv[0], q.uv[1]);
		}
	}
	uint32_t AddressMode(const std::string &mode) { return mode == "clamp" ? 1u : mode == "mirror" ? 2u : mode == "constant" ? 3u : 0u; }

	// A sample point's value of an input, by name and type.
	Value TestValue(const std::string &name, BaseType type, uint32_t point) {
		Value v = Value::Of(type);
		const double p = point;
		const auto unit = [&](double x, double y, double z) {
			const double l = std::sqrt(x * x + y * y + z * z);
			v.f[0] = x / l;
			v.f[1] = y / l;
			v.f[2] = z / l;
			if (v.Components() == 4) {
				v.f[3] = 1.0;
			}
		};
		if (name == "Nworld" || name == "Nobject") {
			unit(0.2 + 0.1 * p, -0.3 + 0.05 * p, 0.9);
		} else if (name.rfind("Tworld", 0) == 0 || name == "Tobject") {
			unit(0.9, 0.2 - 0.04 * p, -0.1);
		} else if (name == "Bworld" || name == "Bobject") {
			unit(-0.15, 0.95, 0.25 + 0.03 * p);
		} else if (name == kViewDirectionWorld) {
			unit(-0.3 + 0.1 * p, 0.25 - 0.08 * p, -0.9); // from the camera, against the normal
		} else if (type == BaseType::Vector2 && (name.rfind("uv", 0) == 0 || name == "st")) {
			// Point 5 leaves [0, 1]: address modes. The others stay off round values: the reference has no screen footprint, so
			// splitlr's antialiased step is a hard step there, and a point within the footprint of a test-suite centre (0.3, 0.5)
			// would compare MaterialX's filtered edge with a step.
			v.f[0] = point == 5 ? 1.3 : 0.137 + 0.17 * p + (name == "uv1" ? 0.05 : 0.0);
			v.f[1] = point == 5 ? -0.2 : 0.71 - 0.11 * p;
		} else if (type == BaseType::Integer) {
			v.i = static_cast<int32_t>(point % 3);
		} else if (type == BaseType::Boolean) {
			v.b = point % 2 == 1;
		} else {
			const double h = static_cast<double>(Fnv32(name) % 1000u) / 1000.0;
			for (uint32_t k = 0; k < v.Components(); ++k) {
				v.f[k] = 0.1 + 0.8 * Frac(h + 0.13 * p + 0.29 * k);
			}
		}
		return v;
	}

	Value TestMatrix(uint32_t index) {
		// A rotation about z by 0.3 + 0.2 index, a scale, a translation (row vectors: translation in the last row).
		const double a = 0.3 + 0.2 * index, c = std::cos(a), s = std::sin(a);
		Value m = Value::Identity(BaseType::Matrix44);
		const double rows[4][4] = {{1.2 * c, 1.2 * s, 0, 0}, {-0.9 * s, 0.9 * c, 0, 0}, {0, 0, 1.1, 0}, {0.5, -0.25, 2.0, 1}};
		for (int r = 0; r < 4; ++r) {
			for (int k = 0; k < 4; ++k) {
				m.f[r * 4 + k] = rows[r][k];
			}
		}
		return m;
	}

	SlabParameters TestFieldSurface(const std::string &name) {
		SlabParameters p;
		const double h = static_cast<double>(Fnv32(name) % 100u) / 100.0;
		p.diffuseAlbedo = {0.3 + 0.4 * h, 0.5, 0.2};
		p.f0 = {0.05, 0.06, 0.07};
		p.roughness = 0.35 + 0.2 * h;
		return p;
	}

	// A value graph's outputs as blend exports with a constant closure as its surface (MaterialCompilerFixtureTests ReadAll).
	MaterialGraph ReadAll(const mtlx::LoadedValueGraph &v) {
		MaterialGraph g = v.graph;
		for (const auto &[name, port] : v.outputs) {
			const BaseType t = g.OutputType(port).base;
			if (t == BaseType::Float || t == BaseType::Vector2 || t == BaseType::Vector3 || t == BaseType::Color3) {
				g.outputs.blend.push_back({"value." + name, port});
			}
		}
		MaterialGraphBuilder b;
		const NodeId closure = b.Closure("orgm_slab", {Arg("normal", Value::Vector3(0.0, 0.0, 1.0))}, "value_graph_surface");
		const MaterialGraph c = b.Build();
		const uint32_t n0 = static_cast<uint32_t>(g.body.nodes.size()), i0 = static_cast<uint32_t>(g.body.inputs.size());
		const uint32_t o0 = static_cast<uint32_t>(g.body.outputTypes.size()), l0 = static_cast<uint32_t>(g.literals.size());
		g.literals.insert(g.literals.end(), c.literals.begin(), c.literals.end());
		for (Input in : c.body.inputs) {
			if (in.source == InputSource::Connection) {
				in.port.node += n0;
			} else if (in.literal != kInvalid) {
				in.literal += l0;
			}
			g.body.inputs.push_back(in);
		}
		g.body.outputTypes.insert(g.body.outputTypes.end(), c.body.outputTypes.begin(), c.body.outputTypes.end());
		for (Node n : c.body.nodes) {
			n.firstInput += i0;
			n.firstOutput += o0;
			g.body.nodes.push_back(std::move(n));
		}
		g.outputs.surface = {n0 + closure, 0};
		return g;
	}

	// --- One material ---

	struct Case {
		std::string name;
		MaterialGraph source;
		std::shared_ptr<const Program> program;
		Instance instance;
		GeneratedProgram generated;
		std::string failure;
		// The program's record lists are unavailable this frame (their state's [0].x is 0): every list is empty (OP9.2).
		bool listsUnavailable = false;
		// Runtime gates (D193 (b)). closeGates: the slots of every gate the program has are zeroed in the instance's block, which
		// the reference reads too, so the gated layers are compared at weight 0. ungated: the program is generated without gates
		// (HlslOptions::runtimeGates off), the same layers evaluated in line.
		bool closeGates = false;
		bool ungated = false;
		// The run.
		std::vector<float> values;
		// Worst differences per slice.
		std::map<std::string, double> worst;
		uint32_t comparisons = 0;
	};

	struct Layout {
		uint32_t blends = 0, closures = 0, merges = 0, splits = 0, taps = 0;
		uint32_t Stride() const { return 12 + 4 * blends + kClosureFloats * closures + (kClosureFloats + 1) * merges + splits + 8 * taps; }
		uint32_t Blend(uint32_t b) const { return 12 + 4 * b; }
		uint32_t Closure(uint32_t c) const { return 12 + 4 * blends + kClosureFloats * c; }
		uint32_t Merge(uint32_t m) const { return Closure(closures) + (kClosureFloats + 1) * m; }
		uint32_t Split(uint32_t s) const { return Merge(merges) + s; }
		uint32_t Tap(uint32_t t) const { return Stride() - 8 * taps + 8 * t; }
	};
	Layout LayoutOf(const GeneratedProgram &g) {
		return {static_cast<uint32_t>(g.blends.size()), static_cast<uint32_t>(g.surface.closures.size()), static_cast<uint32_t>(g.surface.merges.size()),
				static_cast<uint32_t>(g.surface.splits.size()), static_cast<uint32_t>(g.samples.size())};
	}

	uint32_t RecordCount(const MaterialGraph &g, NodeId node) {
		if (node == kInvalid || g.body.nodes[node].cls != NodeClass::Closure) {
			return 0;
		}
		uint32_t n = 0;
		for (const KindSchemaInput &si : GetKindSchema(g.body.nodes[node].def).inputs) {
			if (si.role == KindInputRole::Record) {
				n += std::max(FloatComponents(si.type.base), 1u);
			}
		}
		return n;
	}

	struct GpuClosure {
		SlabParameters p;
		Vec3 normal;
		std::array<double, 4> glint{};
		double weight = 0.0, crossing = -1.0;
	};
	GpuClosure ReadClosure(const float *f, ClosureKind kind, uint32_t recordCount) {
		GpuClosure c;
		c.p.kind = static_cast<ClosureKind>(std::bit_cast<uint32_t>(f[0]));
		(void)kind;
		const uint32_t flags = std::bit_cast<uint32_t>(f[1]);
		c.weight = f[2];
		c.crossing = f[3];
		c.normal = {f[4], f[5], f[6]};
		c.p.diffuseAlbedo = {f[7], f[8], f[9]};
		c.p.f0 = {f[10], f[11], f[12]};
		c.p.f90 = {f[13], f[14], f[15]};
		c.p.roughness = f[16];
		c.p.diffuseRoughness = f[17];
		c.p.emission = {f[18], f[19], f[20]};
		c.p.mediumTransmittance = {f[21], f[22], f[23]};
		c.p.mediumDistance = f[24];
		c.p.hasMedium = (flags & 1u) != 0u;
		c.glint = {f[25], f[26], f[27], f[28]};
		if (IsRegisteredKindId(static_cast<uint32_t>(c.p.kind))) {
			std::vector<double> record;
			for (uint32_t k = 0; k < recordCount && k < 4; ++k) {
				record.push_back(f[29 + k]);
			}
			c.p.kindRecord = KindOf(c.p.kind).EncodeRecord(record);
		}
		return c;
	}

	void ApplyFormRules(SlabParameters &p) {
		if (p.hasMedium) {
			p.diffuseAlbedo = Splat(0.0);
		}
		if (p.kind == ClosureKind::Fuzz) {
			p.emission = Splat(0.0);
		}
	}

	// SlabNormalForm.cpp Emit's pruning and CompactSplits.
	NormalForm Prune(NormalForm form) {
		std::vector<NormalFormClosure> kept;
		for (NormalFormClosure &c : form.closures) {
			if (c.weight > 0.0) {
				kept.push_back(std::move(c));
			}
		}
		form.closures = std::move(kept);
		std::vector<std::array<bool, 2>> populated(form.splits.size(), {false, false});
		for (const NormalFormClosure &c : form.closures) {
			for (const NormalFormStep &step : c.path) {
				populated[step.split][step.side] = true;
			}
		}
		std::vector<int> remap(form.splits.size(), -1);
		std::vector<NormalFormSplit> splits;
		for (size_t s = 0; s < form.splits.size(); ++s) {
			if (populated[s][0] && populated[s][1]) {
				remap[s] = static_cast<int>(splits.size());
				splits.push_back(form.splits[s]);
			}
		}
		for (NormalFormClosure &c : form.closures) {
			std::vector<NormalFormStep> path;
			for (const NormalFormStep &step : c.path) {
				if (remap[step.split] >= 0) {
					path.push_back({static_cast<uint32_t>(remap[step.split]), step.side});
				}
			}
			c.path = std::move(path);
		}
		form.splits = std::move(splits);
		return form;
	}

	// Inputs of one case: the reference's sample and the GPU buffers, from the same values.
	struct CaseInputs {
		ReferenceInputs reference;
		GradientInputs gradients;
		std::vector<std::array<float, 4>> inputs;	// per point, per slot: value, ddx, ddy, present
		std::vector<std::array<float, 4>> matrices; // per matrix: rows
		std::vector<std::array<float, 4>> fields;	// per slot: 9 float4
		std::vector<std::array<uint32_t, 4>> dynamic;
		std::array<uint32_t, 4> params{};
		std::array<uint32_t, 4> instanceParams{}; // g_params[1]: the per-instance table's first row, object id, program
		std::vector<std::array<uint32_t, 4>> lists; // test.splats' state (kListStateRows), then its export
	};

	std::array<float, 4> Pad(const Value &v) {
		std::array<float, 4> q{};
		if (v.type == BaseType::Integer) {
			q[0] = static_cast<float>(v.i);
			return q;
		}
		if (v.type == BaseType::Boolean) {
			q[0] = v.b ? 1.0f : 0.0f;
			return q;
		}
		const uint32_t n = v.Components();
		for (uint32_t k = 0; k < 4; ++k) {
			q[k] = k < n ? static_cast<float>(v.f[k]) : (k == 3 ? 1.0f : 0.0f);
		}
		return q;
	}

	ReferenceInputs BaseReference() {
		ReferenceInputs in;
		in.customOutputs["ND_fixture_brick"] = {Value::Color3(0.55, 0.2, 0.12), Value::Float(0.25)};
		in.customOutputs["ND_fixture_pom"] = {Value::Vector2(0.3, 0.6), Value::Float(0.1)};
		// custom_surface.mtlx's fixture_stripes (OP7.2): the closure the GPU tests' FixtureStripes writes (its color_a is 0.2, 0.5, 0.7).
		{
			SlabParameters stripes;
			stripes.diffuseAlbedo = {0.2, 0.5, 0.7};
			stripes.f0 = Splat(0.05);
			stripes.roughness = 0.45;
			in.customSurfaces["ND_fixture_stripes"] = stripes;
		}
		library::AddLibraryCustomTwins(in);
		// record_list.mtlx's fixture_list_probe (fixtureListProbe.hlsli): its texture handle argument sampled at its coordinate.
		in.customTwins["ND_fixture_list_probe"] = [](const CustomNodeCall &call) -> std::optional<std::vector<Value>> {
			const std::string &file = call.inputs[0].s;
			if (file.empty()) {
				return std::vector<Value>{Value::Color3(0.0, 0.0, 0.0)};
			}
			TextureQuery q;
			q.file = file;
			q.uv = {call.inputs[1].f[0], 1.0 - call.inputs[1].f[1]};
			q.node = std::string(call.node);
			const std::optional<std::array<double, 4>> t = call.texels(q);
			return std::vector<Value>{t ? Value::Color3((*t)[0], (*t)[1], (*t)[2]) : Value::Color3(0.0, 0.0, 0.0)};
		};
		return in;
	}

	// The list rows for a program reading test.splats: the state (available unless `unavailable`; the cell grid), the cells' headers
	// and the records as LayoutRecord places them; and each point's cell's records for the reference (none outside [0, 1]^2 or
	// when unavailable). A texture handle is (the file's id, address modes 0: periodic, streaming id 0, packed bits 0), no
	// texture both indices invalid.
	std::vector<std::array<uint32_t, 4>> BuildLists(const GeneratedProgram &g, bool unavailable, std::vector<CaseInputs> &points) {
		std::vector<std::array<uint32_t, 4>> rows(kListStateRows);
		if (g.lists.empty()) {
			return rows;
		}
		if (g.lists.size() != 1 || g.lists[0].provider != "test.splats") {
			throw std::runtime_error("the test host serves only test.splats");
		}
		const HlslList &list = g.lists[0];
		rows[0] = {unavailable ? 0u : 1u, 0u, 0u, 0u};
		rows[3] = {kSplatGrid[0], kSplatGrid[1], 0u, 0u};
		const std::vector<std::vector<RecordValues>> cells = SplatCells();
		const size_t exportBase = rows.size();
		rows.resize(exportBase + cells.size());
		for (size_t c = 0; c < cells.size(); ++c) {
			const uint32_t first = static_cast<uint32_t>(rows.size() - exportBase);
			rows[exportBase + c] = {first, static_cast<uint32_t>(cells[c].size()), 0u, 0u};
			for (const RecordValues &r : cells[c]) {
				std::vector<uint32_t> words(4u * list.stride, 0u);
				for (const RecordField &f : list.record) {
					const Value &v = r.at(f.name);
					if (IsTextureHandle(f.type)) {
						const bool none = v.s.empty();
						words[f.word] = none ? 0xFFFFFFFFu : FileId(v.s);
						words[f.word + 1] = none ? 0xFFFFFFFFu : 0u;
						continue;
					}
					for (uint32_t k = 0; k < v.Components(); ++k) {
						words[f.word + k] = std::bit_cast<uint32_t>(static_cast<float>(v.f[k]));
					}
				}
				for (uint32_t row = 0; row < list.stride; ++row) {
					rows.push_back({words[4 * row], words[4 * row + 1], words[4 * row + 2], words[4 * row + 3]});
				}
			}
		}
		for (uint32_t p = 0; p < kPoints; ++p) {
			// The cell as MaterialsListOpen finds it, in float: UV set 0 read at (u, 1 - v).
			const Value uv = TestValue("uv0", BaseType::Vector2, p);
			const float u = static_cast<float>(uv.f[0]), v = 1.0f - static_cast<float>(uv.f[1]);
			if (unavailable || u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
				continue;
			}
			const uint32_t x = std::min(static_cast<uint32_t>(u * float(kSplatGrid[0])), kSplatGrid[0] - 1u);
			const uint32_t y = std::min(static_cast<uint32_t>(v * float(kSplatGrid[1])), kSplatGrid[1] - 1u);
			points[p].reference.sample.lists[list.provider] = cells[y * kSplatGrid[0] + x];
		}
		return rows;
	}

	std::vector<CaseInputs> BuildInputs(const Case &c) {
		const GeneratedProgram &g = c.generated;
		std::vector<CaseInputs> points(kPoints);
		std::vector<std::array<float, 4>> inputs;
		std::vector<std::array<float, 4>> fields(std::max<size_t>(g.inputs.size(), 1) * 9);
		std::vector<std::array<float, 4>> matrices(std::max<size_t>(g.matrices.size(), 1) * 4);
		for (uint32_t m = 0; m < g.matrices.size(); ++m) {
			const Value v = TestMatrix(m);
			for (int r = 0; r < 4; ++r) {
				matrices[m * 4 + r] = {static_cast<float>(v.f[r * 4]), static_cast<float>(v.f[r * 4 + 1]), static_cast<float>(v.f[r * 4 + 2]),
									   static_cast<float>(v.f[r * 4 + 3])};
			}
		}
		// Dynamic records (ORGMaterials/MaterialDynamicRecord.h, as hosts store them): per-frame then per-instance. Every other slot has
		// its test value and the rest are absent, so the program reads its default for those, as the reference does for a value it
		// is not given (Materials_Cutover.md stage 3d).
		std::vector<std::array<uint32_t, 4>> dynamic;
		std::array<uint32_t, 2> dynamicRows{};
		std::vector<std::pair<std::string, Value>> dynamicValues;
		for (uint32_t cls = 1; cls < kConstantClassCount; ++cls) {
			const ConstantLayout &layout = c.program->layouts[cls];
			if (layout.slots.empty()) {
				continue;
			}
			std::vector<std::optional<Value>> values;
			for (size_t s = 0; s < layout.slots.size(); ++s) {
				values.emplace_back();
				if (s % 2 == 0) {
					values.back() = TestValue(layout.slots[s].name, layout.slots[s].type, 0);
					dynamicValues.emplace_back(layout.slots[s].name, *values.back());
				}
			}
			std::vector<std::array<uint32_t, 4>> record = ::org::materials::PackDynamicRecord(layout, values);
			// Poison the words no slot sets (1234.5f): a host that reads an absent slot instead of the default fails here.
			for (size_t row = 1; row < record.size(); ++row) {
				for (uint32_t k = 0; k < 4u; ++k) {
					const uint32_t w = static_cast<uint32_t>((row - 1u) * 4u + k);
					if (w >= ::org::materials::kDynamicRecordMaxWords || ((record[0][w >> 5u] >> (w & 31u)) & 1u) == 0u) {
						record[row][k] = 0x449A5000u;
					}
				}
			}
			dynamic.insert(dynamic.end(), record.begin(), record.end());
			dynamicRows[cls - 1] = static_cast<uint32_t>(record.size());
		}
		if (dynamic.empty()) {
			dynamic.push_back({});
		}
		// The per-instance record is found through the (object id, program) table (stage 3d2), among decoys: the same object
		// under other programs, other objects under the same program, and filler. Decoys name a record of NaN words that marks
		// every word present, so a wrong probe shows in the outputs.
		constexpr uint64_t kObjectId = 0x0123456789ABCDEFull;
		constexpr uint32_t kProgram = 7u;
		std::vector<::org::materials::InstanceRecordKey> keys;
		if (dynamicRows[1] != 0u) {
			const uint32_t decoy = static_cast<uint32_t>(dynamic.size());
			dynamic.push_back({0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu, 0xFFFFFFFFu});
			for (uint32_t r = 1; r < dynamicRows[1]; ++r) {
				dynamic.push_back({0x7FC00000u, 0x7FC00000u, 0x7FC00000u, 0x7FC00000u});
			}
			keys.push_back({kObjectId, kProgram, dynamicRows[0]});
			keys.push_back({kObjectId, kProgram + 1u, decoy});
			keys.push_back({kObjectId ^ 1u, kProgram, decoy});
			keys.push_back({kObjectId + (1ull << 32), kProgram, decoy});
			for (uint32_t k = 0; k < 24u; ++k) {
				keys.push_back({0x9E3779B97F4A7C15ull * (k + 1u), k, decoy});
			}
		}
		const auto table = ::org::materials::BuildInstanceRecordTable(keys);
		const uint32_t tableBase = static_cast<uint32_t>(dynamic.size());
		if (!keys.empty()) {
			const uint32_t found = ::org::materials::FindInstanceRecord(table, kObjectId, kProgram);
			if (found != dynamicRows[0]) {
				throw std::runtime_error("FindInstanceRecord returned " + std::to_string(found) + ", expected " + std::to_string(dynamicRows[0]));
			}
		}
		dynamic.insert(dynamic.end(), table.begin(), table.end());
		for (uint32_t p = 0; p < kPoints; ++p) {
			CaseInputs &ci = points[p];
			ci.reference = BaseReference();
			for (const auto &[name, value] : dynamicValues) {
				ci.reference.sample.values[name] = value;
			}
			for (uint32_t m = 0; m < g.matrices.size(); ++m) {
				ci.reference.sample.values[g.matrices[m].name] = TestMatrix(m);
			}
			for (uint32_t s = 0; s < g.inputs.size(); ++s) {
				const HlslInput &in = g.inputs[s];
				if (in.type == BaseType::Surface) {
					const SlabParameters f = TestFieldSurface(in.name);
					ci.reference.fieldSurfaces[in.name] = f;
					const auto u = [](uint32_t x) { return std::bit_cast<float>(x); };
					std::array<float, 4> *q = &fields[s * 9];
					q[0] = {u(static_cast<uint32_t>(f.kind)), u(f.hasMedium ? 1u : 0u), 1.0f, 0.0f};
					q[1] = {0.0f, 0.0f, 1.0f, 0.0f};
					q[2] = {float(f.diffuseAlbedo.x), float(f.diffuseAlbedo.y), float(f.diffuseAlbedo.z), 0.0f};
					q[3] = {float(f.f0.x), float(f.f0.y), float(f.f0.z), 0.0f};
					q[4] = {float(f.f90.x), float(f.f90.y), float(f.f90.z), 0.0f};
					q[5] = {float(f.roughness), float(f.diffuseRoughness), float(f.mediumDistance), 0.0f};
					q[6] = {float(f.emission.x), float(f.emission.y), float(f.emission.z), 0.0f};
					q[7] = {float(f.mediumTransmittance.x), float(f.mediumTransmittance.y), float(f.mediumTransmittance.z), 0.0f};
					q[8] = {0.0f, 0.0f, 0.0f, 0.0f};
					inputs.push_back({});
					inputs.push_back({});
					inputs.push_back({});
					inputs.push_back({1.0f, 0.0f, 0.0f, 0.0f});
					continue;
				}
				const Value v = TestValue(in.name, in.type, p);
				ci.reference.sample.values[in.name] = v;
				std::array<float, 4> dx{}, dy{};
				if (in.gradient && IsFloatValued(in.type)) {
					Value gx = Value::Of(in.type), gy = Value::Of(in.type);
					for (uint32_t k = 0; k < v.Components(); ++k) {
						gx.f[k] = 1.0e-3 * (1.0 + k) * (1.0 + 0.1 * p);
						gy.f[k] = -7.0e-4 * (1.0 + 0.5 * k);
						dx[k] = static_cast<float>(gx.f[k]);
						dy[k] = static_cast<float>(gy.f[k]);
					}
					ci.gradients.seeds[in.name] = {gx, gy};
				}
				inputs.push_back(Pad(v));
				inputs.push_back(dx);
				inputs.push_back(dy);
				inputs.push_back({1.0f, 0.0f, 0.0f, 0.0f});
			}
			ci.reference.footprint = ci.gradients.seeds; // heighttonormal's steps
			ci.reference.texels = [](const TextureQuery &q) -> std::optional<std::array<double, 4>> {
				return TestTexelDims(q);
			};
			ci.gradients.customFunctions["ND_fixture_brick"] = [](std::span<const Value>) {
				return std::vector<Value>{Value::Color3(0.55, 0.2, 0.12), Value::Float(0.25)};
			};
		}
		if (inputs.empty()) {
			inputs.push_back({});
		}
		points[0].inputs = std::move(inputs);
		points[0].matrices = std::move(matrices);
		points[0].fields = std::move(fields);
		points[0].dynamic = std::move(dynamic);
		points[0].params = {kPoints, static_cast<uint32_t>(g.inputs.size()), dynamicRows[0], dynamicRows[1]};
		points[0].instanceParams = {tableBase, static_cast<uint32_t>(kObjectId), static_cast<uint32_t>(kObjectId >> 32), kProgram};
		points[0].lists = BuildLists(g, c.listsUnavailable, points);
		return points;
	}

	struct Tolerance {
		double absolute;
		double relative;
	};
	constexpr Tolerance kValue{2.0e-4, 2.0e-4};
	constexpr Tolerance kResponse{2.0e-4, 1.0e-3};

	struct Checker {
		Case &c;
		uint32_t point = 0;
		std::vector<std::string> errors;
		double slack = 0.0; // added to every absolute tolerance
		void Compare(const std::string &slice, const std::string &what, double gpu, double ref, Tolerance t = kValue) {
			++c.comparisons;
			const double d = std::abs(gpu - ref);
			const double scale = std::max(std::abs(ref), 1.0);
			const double e = d / scale;
			double &w = c.worst[slice];
			w = std::max(w, std::isfinite(e) ? e : 1e30);
			if (!(d <= t.absolute + slack + t.relative * std::abs(ref)) && errors.size() < 12) {
				char buffer[256];
				std::snprintf(buffer, sizeof(buffer), "point %u %s %s: GPU %.7g reference %.7g", point, slice.c_str(), what.c_str(), gpu, ref);
				errors.push_back(buffer);
			}
		}
		void Compare(const std::string &slice, const std::string &what, Vec3 gpu, Vec3 ref, Tolerance t = kValue) {
			Compare(slice, what + ".x", gpu.x, ref.x, t);
			Compare(slice, what + ".y", gpu.y, ref.y, t);
			Compare(slice, what + ".z", gpu.z, ref.z, t);
		}
		void Params(const std::string &what, const SlabParameters &g, const SlabParameters &r) {
			if (g.kind != r.kind || g.hasMedium != r.hasMedium || g.kindRecord != r.kindRecord) {
				if (g.kind != r.kind || g.hasMedium != r.hasMedium) {
					errors.push_back(std::format("point {} {}: kind or medium differs", point, what));
				}
				if (IsRegisteredKindId(static_cast<uint32_t>(r.kind))) {
					for (int k = 0; k < 4; ++k) {
						Compare("surface", what + ".record", std::bit_cast<float>(g.kindRecord[k]), std::bit_cast<float>(r.kindRecord[k]));
					}
				}
			}
			Compare("surface", what + ".albedo", g.diffuseAlbedo, r.diffuseAlbedo);
			Compare("surface", what + ".f0", g.f0, r.f0);
			Compare("surface", what + ".f90", g.f90, r.f90);
			Compare("surface", what + ".roughness", g.roughness, r.roughness);
			Compare("surface", what + ".diffuseRoughness", g.diffuseRoughness, r.diffuseRoughness);
			Compare("surface", what + ".emission", g.emission, r.emission);
			if (r.hasMedium) {
				Compare("surface", what + ".mediumTransmittance", g.mediumTransmittance, r.mediumTransmittance);
				Compare("surface", what + ".mediumDistance", g.mediumDistance, r.mediumDistance);
			}
		}
	};

	std::string CanonicalName(const Program &p, const std::string &label) {
		// "c<node>", "f<node>", "c<a>|c<b>": the canonical nodes' names, as ReferenceClosure::node holds them.
		std::string out;
		size_t at = 0;
		while (at < label.size()) {
			const size_t bar = label.find('|', at);
			const std::string part = label.substr(at, bar == std::string::npos ? std::string::npos : bar - at);
			const NodeId n = static_cast<NodeId>(std::stoul(part.substr(1)));
			out += (out.empty() ? "" : "|") + p.canonical.body.nodes[n].name;
			if (bar == std::string::npos) {
				break;
			}
			at = bar + 1;
		}
		return out;
	}

	void CheckCase(Case &c, const std::vector<CaseInputs> &points) {
		const Program &program = *c.program;
		const GeneratedProgram &g = c.generated;
		const Layout layout = LayoutOf(g);
		const MaterialGraph graph = InstantiateProgram(program, c.instance, InstanceValues::Block);
		const LinkResult link = Link(graph, Providers());
		const SlabTables &tables = BakedSlabTables();
		std::vector<std::string> errors;
		for (uint32_t p = 0; p < kPoints; ++p) {
			Checker check{c, p};
			for (const Node &n : program.canonical.body.nodes) {
				if (n.cls == NodeClass::Value && GetNodeDef(n.def).op == Op::Heighttonormal) {
					check.slack = 1.0e-3; // a difference of two float32 heights a thousandth of the texture apart
				}
			}
			const float *rec = c.values.data() + static_cast<size_t>(p) * layout.Stride();
			// The generated surface before its merges: the test does those, and the Layers' blur follows them.
			ReferenceInputs at = points[p].reference;
			at.layerRoughening = g.surface.merges.empty();
			MaterialReference reference(graph, link, at, &tables);
			const ReferenceMaterial mat = reference.EvaluateMaterial();
			if (mat.proxy) {
				errors.push_back("the reference puts the material on its proxy:\n" + FormatDiagnostics(mat.diagnostics));
				break;
			}
			// Coverage, cutoff, occlusion, displacement, blends.
			check.Compare("coverage", "coverage", rec[0], mat.coverage);
			check.Compare("coverage", "alphaCutoff", rec[1], mat.alphaCutoff);
			check.Compare("occlusion", "occlusion", rec[2], mat.occlusion);
			check.Compare("surface", "occlusion", rec[7], mat.occlusion);
			if (mat.displacement) {
				for (uint32_t k = 0; k < mat.displacement->Components(); ++k) {
					check.Compare("displacement", "displacement[" + std::to_string(k) + "]", rec[8 + k], mat.displacement->f[k]);
				}
			}
			for (uint32_t b = 0; b < g.blends.size(); ++b) {
				const auto it = std::find_if(mat.blend.begin(), mat.blend.end(), [&](const auto &e) { return e.first == g.blends[b]; });
				if (it == mat.blend.end()) {
					continue;
				}
				const Value &v = it->second;
				const uint32_t n = v.type == BaseType::Integer || v.type == BaseType::Boolean ? 1 : v.Components();
				for (uint32_t k = 0; k < n && k < 4; ++k) {
					const double ref = v.type == BaseType::Integer ? v.i : v.type == BaseType::Boolean ? (v.b ? 1.0 : 0.0) : v.f[k];
					check.Compare("blend", g.blends[b] + "[" + std::to_string(k) + "]", rec[layout.Blend(b) + k], ref);
				}
			}
			// The surface: the GPU's normal form, its merges applied as the fit will (OP4), pruned as the reference's is.
			NormalForm form;
			std::vector<GpuClosure> closures;
			for (uint32_t i = 0; i < layout.closures; ++i) {
				const HlslClosureSlot &slot = g.surface.closures[i];
				const NodeId node = slot.node;
				GpuClosure gc = ReadClosure(rec + layout.Closure(i), slot.kind, RecordCount(program.canonical, node));
				closures.push_back(gc);
			}
			for (const HlslMerge &m : g.surface.merges) {
				const HlslClosureSlot &slot = g.surface.closures[m.target];
				const GpuClosure b = ReadClosure(rec + layout.Merge(m.source), slot.kind, 0);
				const double w = rec[layout.Merge(m.source) + kClosureFloats];
				GpuClosure &a = closures[m.target];
				if (w >= 1.0) {
					a.p = b.p;
				} else if (w > 0.0) {
					NormalFormClosure x, y;
					x.parameters = a.p;
					x.weight = 1.0 - w;
					x.crossing = a.crossing;
					y.parameters = b.p;
					y.weight = w;
					y.crossing = a.crossing;
					a.p = MergeClosures(tables, x, y).parameters;
				}
				ApplyFormRules(a.p);
			}
			for (uint32_t i = 0; i < layout.closures; ++i) {
				NormalFormClosure nc;
				nc.parameters = closures[i].p;
				nc.weight = closures[i].weight;
				nc.crossing = closures[i].crossing;
				for (const HlslPathStep &s : g.surface.closures[i].path) {
					nc.path.push_back({s.split, s.side});
				}
				form.closures.push_back(nc);
			}
			for (uint32_t s = 0; s < layout.splits; ++s) {
				form.splits.push_back({g.surface.splits[s], rec[layout.Split(s)]});
			}
			const NormalForm pruned = Prune(form);
			const CoverageStatistics gs = NormalFormStatistics(pruned);
			check.Compare("surface", "C (form)", gs.coverage, mat.rootStatistics.coverage);
			check.Compare("surface", "U (form)", gs.occupied, mat.rootStatistics.occupied);
			check.Compare("surface", "C (generated)", rec[3], mat.rootStatistics.coverage);
			check.Compare("surface", "U (generated)", Vec3{rec[4], rec[5], rec[6]}, mat.rootStatistics.occupied);
			if (!mat.form.closures.empty() || !pruned.closures.empty()) {
				const NormalFormModel gm(pruned), rm(mat.form);
				const Vec3 dirs[3][2] = {{{0.0, 0.0, 1.0}, {0.0, 0.0, 1.0}}, {{0.3, 0.1, 0.948683}, {-0.4, 0.2, 0.894427}}, {{0.7, -0.2, 0.684836}, {-0.1, 0.6, 0.793725}}};
				for (int d = 0; d < 3; ++d) {
					check.Compare("surface", "response " + std::to_string(d), gm.Evaluate(dirs[d][0], dirs[d][1]), rm.Evaluate(dirs[d][0], dirs[d][1]), kResponse);
					check.Compare("surface", "emission " + std::to_string(d), gm.Emission(dirs[d][1]), rm.Emission(dirs[d][1]), kResponse);
				}
			}
			// Closures by label: parameters, normal, glint.
			for (uint32_t i = 0; i < layout.closures; ++i) {
				if (closures[i].weight <= 0.0) {
					continue;
				}
				const std::string name = CanonicalName(program, g.surface.closures[i].label);
				// Closures of one name (one body's, called twice: an exact fold's elements) pair in lowering order.
				size_t ordinal = 0;
				for (uint32_t j = 0; j < i; ++j) {
					ordinal += CanonicalName(program, g.surface.closures[j].label) == name ? 1u : 0u;
				}
				const auto it = std::find_if(mat.closures.begin(), mat.closures.end(), [&](const ReferenceClosure &r) { return r.node == name && ordinal-- == 0; });
				if (it == mat.closures.end()) {
					check.errors.push_back(std::format("point {} closure {} ({}) is not in the reference", p, g.surface.closures[i].label, name));
					continue;
				}
				SlabParameters r = it->parameters;
				ApplyFormRules(r);
				SlabParameters gp = closures[i].p;
				ApplyFormRules(gp);
				const std::string what = "closure " + name;
				check.Params(what, gp, r);
				check.Compare("surface", what + ".normal", closures[i].normal, it->normal);
				check.Compare("surface", what + ".glintDensity", closures[i].glint[0], it->glintDensity);
				check.Compare("surface", what + ".glintMicroRoughness", closures[i].glint[1], it->glintMicroRoughness);
				check.Compare("surface", what + ".glintFilterWidth", closures[i].glint[2], it->glintFilterWidth);
			}
			// Texture samples: coordinates and gradients (MaterialX space) against the CPU derivative evaluator.
			if (!g.samples.empty()) {
				const GradientEvaluation ge = EvaluateGradients(graph, link, points[p].reference, points[p].gradients, &tables);
				for (const GradientEvaluation::ConsumerValue &cv : ge.consumers) {
					if (cv.consumer.kind != GradientConsumerKind::Sample) {
						continue;
					}
					const auto s = std::find_if(g.samples.begin(), g.samples.end(), [&](const HlslSample &x) { return x.node == cv.consumer.node; });
					if (s == g.samples.end()) {
						continue;
					}
					const float *tap = rec + layout.Tap(static_cast<uint32_t>(s - g.samples.begin()));
					if (tap[0] != 1.0f) {
						continue; // not sampled by the surface slice
					}
					const std::string what = "sample " + program.canonical.body.nodes[cv.consumer.node].name;
					const Dual &d = cv.coordinate;
					const Node &sampled = program.canonical.body.nodes[cv.consumer.node];
					if (const Op op = GetNodeDef(sampled.def).op; op == Op::Hextiledimage || op == Op::Hextilednormalmap) {
						// The tap is the node's last tile, read turned and scaled (its place shows in the surface's values): what
						// both leave of the gradients, for the fixtures' equal tilings, is their ratio and the angle between them.
						const double tx[2] = {tap[3], -tap[4]}, ty[2] = {tap[5], -tap[6]};
						const double cx[2] = {d.gradient[0].f[0], d.gradient[0].f[1]}, cy[2] = {d.gradient[1].f[0], d.gradient[1].f[1]};
						const auto dot = [](const double *a, const double *b) { return a[0] * b[0] + a[1] * b[1]; };
						const auto cross = [](const double *a, const double *b) { return a[0] * b[1] - a[1] * b[0]; };
						const Tolerance ratio{1.0e-4, 2.0e-3};
						check.Compare("gradients", what + " |dy|^2/|dx|^2", dot(ty, ty) / dot(tx, tx), dot(cy, cy) / dot(cx, cx), ratio);
						check.Compare("gradients", what + " dx.dy/|dx|^2", dot(tx, ty) / dot(tx, tx), dot(cx, cy) / dot(cx, cx), ratio);
						check.Compare("gradients", what + " dx^dy/|dx|^2", cross(tx, ty) / dot(tx, tx), cross(cx, cy) / dot(cx, cx), ratio);
						continue;
					}
					check.Compare("gradients", what + ".u", tap[1], d.value.f[0]);
					check.Compare("gradients", what + ".v", 1.0 - tap[2], d.value.f[1]);
					const Tolerance gt{1.0e-6, 2.0e-3};
					check.Compare("gradients", what + ".du/dx", tap[3], d.gradient[0].f[0], gt);
					check.Compare("gradients", what + ".dv/dx", -tap[4], d.gradient[0].f[1], gt);
					check.Compare("gradients", what + ".du/dy", tap[5], d.gradient[1].f[0], gt);
					check.Compare("gradients", what + ".dv/dy", -tap[6], d.gradient[1].f[1], gt);
				}
			}
			errors.insert(errors.end(), check.errors.begin(), check.errors.end());
		}
		if (!errors.empty()) {
			std::string text;
			for (size_t i = 0; i < errors.size() && i < 12; ++i) {
				text += "\n    " + errors[i];
			}
			c.failure = "differs from the reference:" + text;
		}
	}

	// --- Driver ---

	// The fixtures and the test suite run as separate tests, possibly concurrently: each has its own include root.
	std::filesystem::path OutputRoot() {
		return std::filesystem::path(MATERIALS_CODEGEN_OUTPUT_DIR) / (g_args.testsuite.empty() ? L"Fixtures" : L"TestSuite");
	}

	std::string Prepare(Case &c, org::materials::MaterialProgramSources &sources) {
		CompileOptions options;
		options.tables = &BakedSlabTables();
		const CompileResult r = CompileMaterial(c.source, Providers(), options);
		if (!r.Ok()) {
			return "does not compile:\n" + FormatDiagnostics(r.diagnostics);
		}
		c.program = r.program;
		c.instance = r.instance;
		if (c.closeGates) {
			const GeneratedProgram gated = GenerateProgramHlsl(*r.program, Providers());
			if (gated.gates.empty()) {
				return "no runtime gate to close";
			}
			for (const HlslGate &gate : gated.gates) {
				for (uint32_t offset : gate.offsets) {
					if (size_t{offset} + sizeof(float) <= c.instance.block.size()) {
						std::memset(c.instance.block.data() + offset, 0, sizeof(float));
					}
				}
			}
			if (ClosedGateMask(gated, c.instance.block) != (1u << gated.gates.size()) - 1u) {
				return "the zeroed block does not close every gate";
			}
		}
		HlslOptions hlsl;
		hlsl.runtimeGates = !c.ungated;
		c.generated = GenerateProgramHlsl(*r.program, Providers(), hlsl);
		if (!c.generated.ok) {
			return "no HLSL:\n" + FormatDiagnostics(c.generated.diagnostics);
		}
		if (c.ungated && !c.generated.gates.empty()) {
			return "the ungated program has gates";
		}
		const org::materials::MaterialProgramSources::Result written = sources.Ensure(c.generated);
		if (!written.ok) {
			return "source: " + written.error;
		}
		// Generation is a pure function of the program.
		if (GenerateProgramHlsl(*r.program, Providers(), hlsl).source != c.generated.source) {
			return "the generated source is not deterministic";
		}
		return {};
	}

	std::vector<uint8_t> CompileProgram(const GeneratedProgram &g) {
		const std::wstring file = L"MATERIAL_PROGRAM_FILE=\"" + std::wstring(g.includePath.begin(), g.includePath.end()) + L"\"";
		const std::wstring ns = L"MATERIAL_PROGRAM=" + std::wstring(g.ns.begin(), g.ns.end());
		const std::vector<std::wstring> includes = {SLAB_GPU_TEST_INCLUDE_DIR, MATERIALS_CODEGEN_DATA_DIR, OutputRoot().wstring()};
		// SM 6.6: the record lists load through ResourceDescriptorHeap, as in the renderer.
		return CompileComputeShader(MATERIALS_CODEGEN_TEST_SHADER, includes, {file, ns}, nullptr, L"cs_6_6");
	}

	void Run(Case &c, const std::vector<uint8_t> &shader) {
		const GeneratedProgram &g = c.generated;
		const std::vector<CaseInputs> points = BuildInputs(c);
		org::materials::MaterialInstancePool pool;
		const auto resolve = [](uint32_t, const RoleBinding &b) {
			org::materials::ProgramTextureBinding t;
			t.descriptorIndex = FileId(b.file);
			t.samplerIndex = AddressMode(b.uaddressmode) | (AddressMode(b.vaddressmode) << 4);
			return t;
		};
		pool.Add(0, *c.program, c.instance, g, resolve);
		// Row reuse (OP5 stage 3a): a removed row is taken by the next Add of its layout and packed in place, so the pools do not
		// grow and hold the same bytes.
		{
			const auto rows = pool.Rows();
			const auto constants = pool.Constants();
			const auto spans = pool.Spans();
			pool.Remove(0);
			const uint32_t again = pool.Add(0, *c.program, c.instance, g, resolve);
			if (again != 0u || pool.FreeRows() != 0u || pool.Rows().size() != rows.size() || pool.Constants() != constants ||
				Bytes(pool.Spans()) != Bytes(spans) || Bytes(pool.Rows()) != Bytes(rows)) {
				c.failure = "instance row reuse: a removed row was not taken back in place";
				return;
			}
		}
		std::vector<uint8_t> constants = pool.Constants();
		if (constants.empty()) {
			constants.resize(16, 0);
		}
		std::vector<org::materials::MaterialBindingSpanEntry> spans = pool.Spans();
		if (spans.empty()) {
			spans.push_back({});
		}
		const std::vector<std::array<uint32_t, 4>> params = {points[0].params, points[0].instanceParams};
		const std::vector<std::vector<uint8_t>> buffers = {constants,
															 Bytes(spans),
															 Bytes(pool.Rows()),
															 Bytes(points[0].inputs),
															 Bytes(points[0].matrices),
															 Bytes(points[0].fields),
															 Bytes(points[0].dynamic),
															 Bytes(params),
															 Bytes(BakedSlabTables().fuzz),
															 // t9: unused (the lists are served through the heap).
															 std::vector<uint8_t>(16u, 0u),
															 // The slab tables (t10..t12): a parameter fold merges in the program (materialFold.hlsli).
															 Bytes(BakedSlabTables().ggx),
															 Bytes(BakedSlabTables().fon),
															 Bytes(BakedSlabTables().average)};
		const Layout layout = LayoutOf(g);
		const size_t bytes = static_cast<size_t>(kPoints) * layout.Stride() * sizeof(float);
		// The heap: the state rows at [0], the export (its rows numbered from its own start) at [1].
		const auto &rows = points[0].lists;
		const size_t stateRows = std::min<size_t>(rows.size(), kListStateRows);
		const std::vector<std::vector<uint8_t>> lists = {
			Bytes(std::vector<std::array<uint32_t, 4>>(rows.begin(), rows.begin() + stateRows)),
			Bytes(std::vector<std::array<uint32_t, 4>>(rows.begin() + stateRows, rows.end()))};
		const std::vector<uint8_t> out = RunOnGpu(shader, buffers, bytes, kPoints, lists);
		c.values.resize(bytes / sizeof(float));
		std::memcpy(c.values.data(), out.data(), bytes);
		CheckCase(c, points);
	}

	int RunCases(std::vector<Case> &cases, const char *what, size_t runLimit) {
		const auto start = std::chrono::steady_clock::now();
		// The test owns its output tree. Files are named by their text, so an earlier build's cannot trip the written-once check;
		// the tree is cleared only so it holds this run's programs. Within one run that check still holds every program.
		std::error_code ignored;
		std::filesystem::remove_all(OutputRoot() / "MaterialsPrograms", ignored);
		org::materials::MaterialProgramSources sources(OutputRoot());
		for (Case &c : cases) {
			c.failure = Prepare(c, sources);
		}
		// One shader per program, compiled concurrently.
		std::map<uint64_t, size_t> first;
		for (size_t i = 0; i < cases.size(); ++i) {
			if (cases[i].failure.empty()) {
				first.emplace(cases[i].generated.key, i);
			}
		}
		std::map<uint64_t, std::vector<uint8_t>> shaders;
		std::map<uint64_t, std::string> compileErrors;
		{
			std::vector<std::pair<uint64_t, size_t>> work(first.begin(), first.end());
			std::atomic<size_t> next{0};
			std::mutex lock;
			const unsigned threads = std::max(1u, std::min(16u, std::thread::hardware_concurrency()));
			std::vector<std::future<void>> pool;
			for (unsigned t = 0; t < threads; ++t) {
				pool.push_back(std::async(std::launch::async, [&] {
					for (size_t k = next++; k < work.size(); k = next++) {
						std::vector<uint8_t> shader;
						std::string error;
						try {
							shader = CompileProgram(cases[work[k].second].generated);
						} catch (const std::exception &e) {
							error = e.what();
						}
						const std::lock_guard<std::mutex> guard(lock);
						if (error.empty()) {
							shaders[work[k].first] = std::move(shader);
						} else {
							compileErrors[work[k].first] = error;
						}
					}
				}));
			}
			for (auto &f : pool) {
				f.get();
			}
		}
		const double compileSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		size_t ran = 0, passed = 0;
		std::set<uint64_t> programs;
		std::vector<Case *> toRun;
		for (Case &c : cases) {
			if (!c.failure.empty()) {
				continue;
			}
			const auto e = compileErrors.find(c.generated.key);
			if (e != compileErrors.end()) {
				c.failure = "DXC: " + e->second;
				continue;
			}
			programs.insert(c.generated.key);
			if (toRun.size() >= runLimit) {
				continue;
			}
			toRun.push_back(&c);
		}
		// Each case on its own thread (org::materials::slab::ParallelFor): the references overlap, the dispatches serialize in RunOnGpu. A case
		// writes only its own fields.
		org::materials::slab::ParallelFor(toRun.size(), [&](size_t i) {
			Case &c = *toRun[i];
			try {
				Run(c, shaders.at(c.generated.key));
			} catch (const std::exception &ex) {
				c.failure = std::string("run: ") + ex.what();
			}
		});
		for (const Case *c : toRun) {
			++ran;
			passed += c->failure.empty() ? 1u : 0u;
		}
		size_t failures = 0;
		for (const Case &c : cases) {
			if (!c.failure.empty()) {
				++failures;
				std::printf("FAIL %s: %s\n", c.name.c_str(), c.failure.c_str());
				if (std::getenv("MATERIALS_CODEGEN_DUMP")) {
					std::printf("%s\n", c.generated.source.c_str());
				}
			} else if (!c.values.empty() && runLimit > 1000) {
				std::printf("  %-52s %s closures %u splits %zu merges %zu samples %zu inputs %zu |", c.name.c_str(), c.generated.fileName.c_str(),
							static_cast<uint32_t>(c.generated.surface.closures.size()), c.generated.surface.splits.size(), c.generated.surface.merges.size(),
							c.generated.samples.size(), c.generated.inputs.size());
				for (const auto &[slice, w] : c.worst) {
					std::printf(" %s %.1e", slice.c_str(), w);
				}
				std::printf("\n");
			}
		}
		// The largest error per slice over every case that ran (|GPU - reference| / max(|reference|, 1)): what the tolerances are
		// tuned against.
		std::map<std::string, double> worst;
		for (const Case &c : cases) {
			for (const auto &[slice, w] : c.worst) {
				worst[slice] = std::max(worst[slice], w);
			}
		}
		std::printf("%s: worst error per slice:", what);
		for (const auto &[slice, w] : worst) {
			std::printf(" %s %.1e", slice.c_str(), w);
		}
		std::printf("\n");
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		std::printf("%s: %zu cases, %zu programs compiled (%.1f s), %zu run on the GPU at %u points, %zu pass, %zu fail (%.1f s)\n", what, cases.size(), programs.size(),
					compileSeconds, ran, kPoints, passed, failures, seconds);
		return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
	}

	std::vector<Case> FixtureCases() {
		std::vector<Case> cases;
		for (const std::string &path : g_args.fixtures) {
			mtlx::LoadOptions options;
			options.hostAttributes["texturesRoot"] = "C:/textures";
			options.valueGraphs = true;
			const mtlx::LoadResult r = mtlx::LoadFile(Libs(), path, options);
			const std::string file = std::filesystem::path(path).filename().string();
			for (const mtlx::LoadedMaterial &m : r.materials) {
				Case c;
				c.name = file + " " + m.name;
				c.source = m.graph;
				const bool lists = std::any_of(m.graph.externals.begin(), m.graph.externals.end(), [](const ExternalDecl &e) { return e.read != ExternalRead::Value; });
				cases.push_back(c);
				if (lists) {
					// A material reading a record list runs again with its lists unavailable this frame (OP9.2's frame missing case).
					c.name += " (lists unavailable)";
					c.listsUnavailable = true;
					cases.push_back(std::move(c));
				}
			}
			for (const mtlx::LoadedValueGraph &v : r.valueGraphs) {
				if (v.outputs.empty() || HasErrors(v.diagnostics)) {
					continue;
				}
				Case c;
				c.name = file + " " + v.name + " (values)";
				c.source = ReadAll(v);
				cases.push_back(std::move(c));
			}
		}
		return cases;
	}

	// The material library's parallax: a height map under a rotating UV transform with the host's scale and step inputs, and
	// height from base alpha with masked coverage (the coverage reads the unmarched coordinate).
	std::vector<Case> LibraryCases() {
		std::vector<Case> cases;
		const auto slot = [](const char *file, org::materials::graph::ColorSpace space = org::materials::graph::ColorSpace::Data) {
			library::TextureSlot s;
			s.file = file;
			s.colorSpace = space;
			return s;
		};
		{
			library::OpenPBRSurfaceArguments a;
			a.name = "parallax";
			a.baseColorTexture = slot("C:/textures/cobble_albedo.png", org::materials::graph::ColorSpace::SrgbRec709);
			a.roughnessTexture = slot("C:/textures/cobble_orm.png");
			a.roughnessTexture.channels[0] = 1;
			a.normal.texture = slot("C:/textures/cobble_normal.png");
			a.heightTexture = slot("C:/textures/cobble_height.png");
			a.heightScale = 0.08;
			a.parallaxScaleInput = "test.parallax_scale";
			a.parallaxStepsInput = "test.parallax_steps";
			a.uvTransform.m = {0.8, 0.3, -0.2, 1.1};
			a.uvTransform.offset = {0.1, 0.25};
			Case c;
			c.name = "library orgm_openpbr_surface parallax";
			c.source = library::BuildOpenPBRSurface(a);
			cases.push_back(std::move(c));
		}
		{
			library::OpenPBRSurfaceArguments a;
			a.name = "parallax from alpha";
			a.baseColorTexture = slot("C:/textures/bark.png", org::materials::graph::ColorSpace::SrgbRec709);
			a.heightTexture = a.baseColorTexture;
			a.heightTexture.channels[0] = 3;
			a.heightScale = 0.05;
			a.alphaMode = org::materials::graph::AlphaMode::Mask;
			a.coverageFromBaseAlpha = true;
			a.alphaCutoff = 0.4;
			Case c;
			c.name = "library orgm_openpbr_surface parallax from base alpha, masked";
			c.source = library::BuildOpenPBRSurface(a);
			cases.push_back(std::move(c));
		}
		{
			library::OpenPBRSurfaceArguments a;
			a.name = "displacement atlas";
			a.baseColorTexture = slot("C:/textures/rock_albedo.png", org::materials::graph::ColorSpace::SrgbRec709);
			a.heightTexture = slot("C:/textures/rock_atlas_height.dds");
			a.heightTexture.uvSet = 1;
			a.displacement = true;
			a.displacementMin = -0.5;
			a.displacementMax = 0.5;
			a.heightUntransformed = true;
			a.uvTransform.m = {0.8, 0.3, -0.2, 1.1};
			Case c;
			c.name = "library orgm_openpbr_surface displacement, atlas in UV set 1";
			c.source = library::BuildOpenPBRSurface(a);
			cases.push_back(std::move(c));
			a.name = "displacement transformed";
			a.heightTexture.uvSet = 0;
			a.heightUntransformed = false;
			a.displacementMin = 0.0;
			a.displacementMax = 0.25;
			a.uvTransform.offset = {0.1, 0.25};
			Case t;
			t.name = "library orgm_openpbr_surface displacement, transformed height map";
			t.source = library::BuildOpenPBRSurface(a);
			cases.push_back(std::move(t));
		}
		{
			// Object triplanar (stage 4d): orgmlib's orgm_object_triplanar (a MaterialX node graph) with lazy taps, the tangent-space
			// normal by orgm_object_triplanar_normal, coverage from the base alpha; and with the Reyes atlas displacement.
			library::OpenPBRSurfaceArguments a;
			a.name = "triplanar";
			a.baseColorTexture = slot("C:/textures/rock_albedo.png", org::materials::graph::ColorSpace::SrgbRec709);
			a.roughnessTexture = slot("C:/textures/rock_orm.png");
			a.roughnessTexture.channels[0] = 1;
			a.metalnessTexture = slot("C:/textures/rock_orm.png");
			a.metalnessTexture.channels[0] = 2;
			a.occlusionTexture = slot("C:/textures/rock_orm.png");
			a.normal.texture = slot("C:/textures/rock_normal.png");
			a.normal.invertGreen = true;
			a.alphaMode = org::materials::graph::AlphaMode::Mask;
			a.coverageFromBaseAlpha = true;
			a.objectTriplanar = true;
			a.objectTexelDensity = 3.0;
			Case c;
			c.name = "library orgm_openpbr_surface object triplanar";
			c.source = library::BuildOpenPBRSurface(a);
			cases.push_back(std::move(c));
			a.name = "triplanar reyes";
			a.normal.reconstructZ = true;
			a.heightTexture = slot("C:/textures/rock_atlas_height.dds");
			a.heightTexture.uvSet = 1;
			a.displacement = true;
			a.displacementMin = -0.5;
			a.displacementMax = 0.5;
			a.heightUntransformed = true;
			Case t;
			t.name = "library orgm_openpbr_surface object triplanar, Reyes atlas displacement";
			t.source = library::BuildOpenPBRSurface(a);
			cases.push_back(std::move(t));
		}
		{
			// A registered kind as the base (stage 4e): CODEGEN_TINTED under a coat, its record parameters out of range (sigma 1.7,
			// tint 1.3) so the record matches the reference's only when it is encoded from the parameters; and one parameter only.
			library::OpenPBRSurfaceArguments a;
			a.name = "kind";
			a.baseColorTexture = slot("C:/textures/clay_albedo.png", org::materials::graph::ColorSpace::SrgbRec709);
			a.normal.texture = slot("C:/textures/clay_normal.png");
			a.roughness = 0.6;
			a.diffuseRoughness = 0.3;
			a.emission = {0.2, 0.1, 0.05};
			a.coat = true;
			a.coatWeight = 0.5;
			a.coatRoughness = 0.2;
			a.kindNode = "orgm_codegen_tinted";
			a.kindParameters = {1.7, 0.4, 1.3, 0.8};
			Case c;
			c.name = "library orgm_openpbr_surface registered kind under a coat";
			c.source = library::BuildOpenPBRSurface(a);
			cases.push_back(std::move(c));
			a.name = "kind one parameter";
			a.coat = false;
			a.kindParameters = {0.25};
			Case t;
			t.name = "library orgm_openpbr_surface registered kind, one record parameter";
			t.source = library::BuildOpenPBRSurface(a);
			cases.push_back(std::move(t));
		}
		// The Skyrim library's OP11.5a functions (multilayer parallax, snow, skin, hair, eye), each one orgm_openpbr_surface call.
		{
			namespace sk = org::materials::skyrim;
			const auto lit = [&](sk::ShaderType type, const char *name) {
				sk::SkyrimMaterialArguments a;
				a.name = name;
				a.surface.base = slot("C:/textures/skyrim_diffuse.png", org::materials::graph::ColorSpace::SrgbRec709);
				a.surface.normal.texture = slot("C:/textures/skyrim_normal.png");
				a.shader.property = sk::ShaderProperty::Lighting;
				a.shader.type = type;
				a.shader.flags1 = sk::kFlag1Specular;
				a.shader.lighting.glossiness = 120.0;
				return a;
			};
			std::vector<sk::SkyrimMaterialArguments> functions;
			sk::SkyrimMaterialArguments m = lit(sk::ShaderType::MultiLayerParallax, "skyrim multilayer parallax");
			m.surface.innerLayer = slot("C:/textures/skyrim_inner.png", org::materials::graph::ColorSpace::SrgbRec709);
			m.shader.lighting.parallaxInnerLayerThickness = 24.0;
			m.shader.lighting.parallaxRefractionScale = 0.5;
			m.shader.lighting.parallaxInnerLayerTextureScale = {2.0, 2.0};
			functions.push_back(m);
			functions.push_back(lit(sk::ShaderType::Snow, "skyrim snow"));
			sk::SkyrimMaterialArguments k = lit(sk::ShaderType::SkinTint, "skyrim skin");
			k.shader.lighting.skinTintColor = {1.0, 0.85, 0.75};
			k.surface.softLight = slot("C:/textures/skyrim_sk.png", org::materials::graph::ColorSpace::SrgbRec709);
			k.surface.backlight = slot("C:/textures/skyrim_s.png");
			functions.push_back(k);
			sk::SkyrimMaterialArguments h = lit(sk::ShaderType::HairTint, "skyrim hair");
			h.shader.lighting.hairTintColor = {0.6, 0.4, 0.25};
			functions.push_back(h);
			sk::SkyrimMaterialArguments e = lit(sk::ShaderType::Eye, "skyrim eye");
			e.surface.environmentMask = slot("C:/textures/skyrim_cornea.png");
			functions.push_back(e);
			for (const sk::SkyrimMaterialArguments &a : functions) {
				Case c;
				c.name = std::string("library ") + sk::SkyrimFunctionName(sk::SkyrimFunctionFor(a).built);
				c.source = sk::BuildSkyrimMaterial(a);
				cases.push_back(std::move(c));
			}
		}
		return cases;
	}

	// Runtime gates (D193 (b)): a layer under a constant weight (gated) over a base, open and closed, and closed without gates.
	// Each compares with the reference at the instance's block, so the gated and ungated programs match where the gate's weight
	// is 0; the closed layer's closure is weight 0 there (its parameters are not compared).
	std::vector<Case> GateCases() {
		const auto layered = [] {
			MaterialGraphBuilder b("runtime gate");
			const NodeId base = b.Closure("orgm_slab", {Arg("diffuse_albedo", Value::Color3(0.5, 0.4, 0.3)), Arg("roughness", 0.7)}, "base");
			const NodeId tex = b.Node("image", BaseType::Color3, {Arg("file", Value::Filename("C:/textures/gate_tint.png"))}, "tint");
			const NodeId top = b.Closure("orgm_slab", {Arg("f0", MaterialGraphBuilder::Out(tex)), Arg("roughness", 0.2)}, "top");
			const NodeId weighted = b.Weight(MaterialGraphBuilder::Out(top), 0.6, "gated");
			b.Outputs().surface = MaterialGraphBuilder::Out(b.Layer(MaterialGraphBuilder::Out(weighted), MaterialGraphBuilder::Out(base), 1.0e-3, 1.0, 1.0, "layer"));
			return b.Build();
		};
		std::vector<Case> cases(3);
		cases[0].name = "runtime gate open";
		cases[1].name = "runtime gate closed";
		cases[1].closeGates = true;
		cases[2].name = "runtime gate closed, ungated";
		cases[2].closeGates = true;
		cases[2].ungated = true;
		for (Case &c : cases) {
			c.source = layered();
		}
		return cases;
	}

	std::vector<Case> TestSuiteCases() {
		std::vector<std::filesystem::path> files;
		for (const auto &e : std::filesystem::recursive_directory_iterator(g_args.testsuite)) {
			if (e.path().extension() == ".mtlx") {
				files.push_back(e.path());
			}
		}
		std::sort(files.begin(), files.end());
		std::vector<Case> cases;
		for (const std::filesystem::path &file : files) {
			mtlx::LoadOptions options;
			options.valueGraphs = true;
			const mtlx::LoadResult r = mtlx::LoadFile(Libs(), file, options);
			for (const mtlx::LoadedValueGraph &v : r.valueGraphs) {
				if (v.outputs.empty() || HasErrors(v.diagnostics)) {
					continue;
				}
				Case c;
				c.name = file.filename().string() + " " + v.name;
				c.source = ReadAll(v);
				cases.push_back(std::move(c));
			}
		}
		return cases;
	}

} // namespace

int main(int argc, char **argv) {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	size_t testsuiteRuns = 64;
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--mtlx-libraries" && i + 1 < argc) {
			g_args.mtlxLibraries = argv[++i];
		} else if (a == "--orgmlib" && i + 1 < argc) {
			g_args.orgmlib = argv[++i];
		} else if (a == "--testsuite" && i + 1 < argc) {
			g_args.testsuite = argv[++i];
		} else if (a == "--testsuite-runs" && i + 1 < argc) {
			testsuiteRuns = std::stoul(argv[++i]);
		} else {
			g_args.fixtures.push_back(a);
		}
	}
	if (g_args.mtlxLibraries.empty() || g_args.orgmlib.empty()) {
		std::fprintf(stderr, "usage: MaterialsCodegenGpuTests --mtlx-libraries <dir> --orgmlib <dir> (<fixture.mtlx>... | --testsuite <dir>)\n");
		return 2;
	}
	try {
		RegisterTestKind();
		if (!g_args.testsuite.empty()) {
			std::vector<Case> cases = TestSuiteCases();
			return RunCases(cases, "MaterialX stdlib test suite", testsuiteRuns);
		}
		std::vector<Case> cases = FixtureCases();
		for (Case &c : LibraryCases()) {
			cases.push_back(std::move(c));
		}
		for (Case &c : GateCases()) {
			cases.push_back(std::move(c));
		}
		return RunCases(cases, "fixtures", static_cast<size_t>(-1));
	} catch (const std::exception &e) {
		std::printf("FAIL %s\n", e.what());
		return EXIT_FAILURE;
	}
}
