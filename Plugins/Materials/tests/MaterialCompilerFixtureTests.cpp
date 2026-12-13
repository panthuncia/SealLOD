// The material compiler on real documents (Materials_Overhaul_Plan.md §4.1, §17 OP2; docs/material/Materials_Compiler.md):
//   - every fixture material compiles; the program with its instance data evaluates as the source does, at f64 and at the
//     block's binary32 values; the material rebuilds its own instance; the distinct programs, coverage classes and shapes are
//     listed;
//   - every fixture value graph (its outputs as blend exports) compiles and evaluates as the source does.
// With --testsuite <MaterialX TestSuite/stdlib>, the same check over every value graph of MaterialX's stdlib test documents.
//
//   MaterialCompilerFixtureTests --mtlx-libraries <dir> --brlib <dir> <fixture.mtlx>...
//   MaterialCompilerFixtureTests --mtlx-libraries <dir> --brlib <dir> --testsuite <dir>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

#include "Materials/MaterialsMtlx.h"
#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialCoverage.h"
#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabTables.h"

using namespace slab;
using namespace slab::mg;
namespace mtlx = materials::mtlx;
using mg::Diagnostic;
using mg::Severity;
using mg::Value;

namespace {

	struct Arguments {
		std::string mtlxLibraries;
		std::string brlib;
		std::string testsuite;
		std::vector<std::string> fixtures;
	} g_args;

	const mtlx::Libraries &Libs() {
		static const std::shared_ptr<const mtlx::Libraries> libs = mtlx::Libraries::Load(g_args.mtlxLibraries, g_args.brlib);
		return *libs;
	}

	// EXTERNAL_DIFFUSE (kind id 16) as mix3_kinds.mtlx declares it, the stand-in MaterialsMtlxLoadTests registers.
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
		std::array<uint32_t, 4> EncodeRecord(std::span<const double> p) const override {
			return {std::bit_cast<uint32_t>(static_cast<float>(p.empty() ? 0.0 : p[0])), 0u, 0u, 0u};
		}
		SurfaceClosure FromBase(const SurfaceClosure &base, const std::array<uint32_t, 4> &) const override {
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

	void RegisterTestKind() {
		static const ExternalDiffuseStandIn kind;
		if (!FindClosureKind(kind.Name())) {
			RegisterClosureKind(kind);
		}
	}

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
			// USD's `st`: an alias of UV set 0 (a host vector2 that requires a texcoord, no stream of its own). The coverage
			// classifier reads it as UV set 0.
			ProviderRegistration st;
			st.name = "st";
			st.type = {BaseType::Vector2, Space::None};
			st.requirements.bits = kRequireTexcoord;
			r.Register(std::move(st));
			return r;
		}();
		return registry;
	}

	// Texels that depend on the file and the coordinate, so a role bound to the wrong texture or a wrong UV shows.
	ReferenceInputs Inputs() {
		ReferenceInputs in;
		in.sample.values["uv0"] = Value::Vector2(0.25, 0.8);
		in.sample.values["uv1"] = Value::Vector2(0.6, 0.15);
		in.sample.values["st"] = Value::Vector2(0.25, 0.8);
		in.sample.values["paint.color"] = Value::Color3(0.7, 0.2, 0.3);
		in.sample.values["terrain.height"] = Value::Float(0.35);
		in.sample.values["terrain.layerWeights"] = Value::Vector4(0.1, 0.5, 0.3, 0.1);
		in.sample.values["weather.wetness"] = Value::Float(0.6);
		in.texels = [](const TextureQuery &q) -> std::optional<std::array<double, 4>> {
			uint64_t h = 1469598103934665603ull;
			for (char c : q.file) {
				h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
			}
			const double k = static_cast<double>(h % 1000) / 1000.0;
			const auto frac = [](double x) { return x - std::floor(x); };
			return std::array<double, 4>{0.1 + 0.8 * frac(k + 0.37 * q.uv[0]), 0.1 + 0.8 * frac(0.5 * k + 0.61 * q.uv[1]),
										 0.2 + 0.6 * frac(0.3 * k + q.uv[0] * q.uv[1]), 0.15 + 0.8 * frac(0.7 * k + 0.4 * q.uv[0] + 0.2 * q.uv[1])};
		};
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
		return in;
	}

	// A value graph's outputs as blend exports, with a constant closure as its surface (a material needs one; the closure reads
	// nothing of the graph, so the check compares the outputs). Blend exports are float, vector2, vector3 or color3: outputs of
	// other types are not compared (counted in `unchecked`).
	size_t g_unchecked = 0;
	size_t g_respecialised = 0; // programs whose canonical graph recompiles with more slots (static numerics read as slots)
	MaterialGraph ReadAll(const mtlx::LoadedValueGraph &v) {
		MaterialGraph g = v.graph;
		for (const auto &[name, port] : v.outputs) {
			const BaseType t = g.OutputType(port).base;
			if (t == BaseType::Float || t == BaseType::Vector2 || t == BaseType::Vector3 || t == BaseType::Color3) {
				g.outputs.blend.push_back({"value." + name, port});
			} else {
				++g_unchecked;
			}
		}
		MaterialGraphBuilder b;
		const NodeId closure = b.Closure("br_slab", {Arg("normal", Value::Vector3(0.0, 0.0, 1.0))}, "value_graph_surface");
		const MaterialGraph c = b.Build();
		const uint32_t n0 = static_cast<uint32_t>(g.body.nodes.size()), i0 = static_cast<uint32_t>(g.body.inputs.size());
		const uint32_t o0 = static_cast<uint32_t>(g.body.outputTypes.size()), l0 = static_cast<uint32_t>(g.literals.size());
		if (!c.externals.empty() || !c.functions.empty()) {
			throw std::runtime_error("the stand-in surface reads a declaration");
		}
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

	// Compiles and checks one graph; returns an empty string when it passes, else the failure.
	std::string Check(const MaterialGraph &g, CompileResult &r, double &worstBlock) {
		CompileOptions options;
		options.tables = &BakedSlabTables();
		r = CompileMaterial(g, Providers(), options);
		if (!r.Ok()) {
			return "does not compile:\n" + FormatDiagnostics(r.diagnostics);
		}
		EquivalenceOptions exact;
		exact.tables = &BakedSlabTables();
		const EquivalenceReport e = CheckEquivalence(g, *r.program, r.instance, Providers(), Inputs(), exact);
		if (!e.equal) {
			return "exact: " + e.mismatch + "\n" + DescribeProgram(*r.program);
		}
		EquivalenceOptions block = exact;
		block.values = InstanceValues::Block;
		block.tolerance = 1e-4;
		const EquivalenceReport b = CheckEquivalence(g, *r.program, r.instance, Providers(), Inputs(), block);
		worstBlock = std::max(worstBlock, b.worst);
		if (!b.equal) {
			return "block: " + b.mismatch + "\n" + DescribeProgram(*r.program);
		}
		const std::optional<Instance> again = RebuildInstance(*r.program, g, Providers());
		if (!again || again->block != r.instance.block || again->bindings != r.instance.bindings) {
			return "does not rebuild its own instance";
		}
		// The budget fit: a plan per preset within its budget, SurfaceLite one closure, coverage and U kept at the instance.
		const Program &p = *r.program;
		if (p.canonical.outputs.surface.Valid()) {
			if (!p.fitted) {
				return "not fitted:\n" + FormatDiagnostics(r.diagnostics);
			}
			for (const ProgramFit &f : p.fits) {
				if (!f.plan.withinBudget || f.recordBytes > f.budget.recordBytes) {
					return "the " + f.preset + " fit is over budget: " + f.plan.Describe();
				}
			}
			if (!p.surfaceLite.plan.withinBudget || p.surfaceLite.plan.after.closures > 1 || p.surfaceLite.plan.after.covers > 0) {
				return "SurfaceLite is not one closure: " + p.surfaceLite.plan.Describe();
			}
			if (r.fitErrors.size() != p.fits.size() + 1) {
				return "the fit errors were not measured";
			}
			for (const FitError &e : r.fitErrors) {
				if (e.coverageError > 1e-9 || e.transmittanceError > 1e-9) {
					return "the " + e.preset + " fit changes coverage or U";
				}
			}
		}
		// Recompiling the canonical graph gives the same program. Static numeric values (a declaration's fallback, a fold of
		// uniform values) are marked in the canonical graph (MaterialGraph::staticLiterals), so the recompile keeps them static;
		// a program that recompiles with more slots is counted in g_respecialised, which must stay 0. Its canonical graph, with
		// its values or with every float slot moved (a value edit), compiles to it again, and each evaluates as its source.
		std::shared_ptr<const Program> fixed = r.program;
		Instance fixedInstance = r.instance;
		for (int round = 0; round < 3; ++round) {
			Instance inst = fixedInstance;
			if (round == 2) {
				for (Value &v : inst.values) {
					if (IsFloatValued(v.type)) {
						for (double &f : v.f) {
							f = f * 0.93 + (f == 0.0 ? 0.0 : 0.01);
						}
					}
				}
			}
			const MaterialGraph canonical = InstantiateProgram(*fixed, inst);
			const CompileResult rc = CompileMaterial(canonical, Providers());
			if (!rc.Ok()) {
				return "the canonical graph does not compile:\n" + FormatDiagnostics(rc.diagnostics);
			}
			if (rc.program->hash != fixed->hash) {
				if (round == 0 && rc.program->roles.size() == fixed->roles.size() && rc.program->Constants().slots.size() > fixed->Constants().slots.size()) {
					++g_respecialised;
					fixed = rc.program;
					fixedInstance = rc.instance;
				} else {
					return "the canonical graph" + std::string(round == 2 ? " with moved values" : "") + " compiles to another program\n" +
						   DescribeProgram(*fixed) + DescribeProgram(*rc.program) +
						   (std::getenv("MATERIAL_COMPILER_DUMP") ? DumpMaterialGraph(fixed->canonical) + DumpMaterialGraph(rc.program->canonical)
																  : std::string());
				}
			}
			const EquivalenceReport m = CheckEquivalence(canonical, *rc.program, rc.instance, Providers(), Inputs(), exact);
			if (!m.equal) {
				return "the recompiled canonical graph: " + m.mismatch;
			}
		}
		return {};
	}

	int RunFixtures() {
		const auto start = std::chrono::steady_clock::now();
		if (g_args.fixtures.size() != 30) {
			std::printf("FAIL expected the 30 fixtures, got %zu\n", g_args.fixtures.size());
			return EXIT_FAILURE;
		}
		std::vector<std::string> failures;
		std::map<uint64_t, std::vector<std::string>> programs;
		std::map<std::string, uint32_t> classes;
		size_t materials = 0, valueGraphs = 0;
		double worstBlock = 0.0;
		for (const std::string &path : g_args.fixtures) {
			mtlx::LoadOptions options;
			options.hostAttributes["texturesRoot"] = "C:/textures";
			options.valueGraphs = true;
			const mtlx::LoadResult r = mtlx::LoadFile(Libs(), path, options);
			const std::string file = std::filesystem::path(path).filename().string();
			for (const mtlx::LoadedMaterial &m : r.materials) {
				++materials;
				CompileResult c;
				const std::string failure = Check(m.graph, c, worstBlock);
				if (!failure.empty()) {
					failures.push_back(file + " " + m.name + ": " + failure);
					continue;
				}
				const Program &p = *c.program;
				programs[p.hash.value].push_back(m.name);
				// The fixture built for it: dissolve by world position against a cutoff.
				if (m.name == "M_programmable_coverage" && p.coverage.cls != CoverageClass::Programmable) {
					failures.push_back(m.name + ": coverage class " + CoverageClassName(p.coverage.cls) + ", expected 3");
				}
				// Two textures under two transforms of UV set 0: bakeable (OP6.2b).
				if (m.name == "M_baked_coverage" && p.coverage.cls != CoverageClass::Bakeable) {
					failures.push_back(m.name + ": coverage class " + CoverageClassName(p.coverage.cls) + ", expected 2: " + p.coverage.reason);
				}
				if (m.name == "M_baked_coverage") {
					// Its mask (MaterialCoverage.h; the within-one-texel check is MaterialCompilerTests' "coverage masks"): whole-number
					// scales of UV set 0, so periodic.
					const TexelFixture texels = [](const TextureQuery &q) -> std::optional<std::array<double, 4>> {
						return std::array<double, 4>{0.5 + 0.4 * std::sin(6.283185307179586 * q.uv[0]), 0.5 + 0.4 * std::cos(6.283185307179586 * q.uv[1]), 0.5, 1.0};
					};
					const CoverageMask mask = BakeCoverageMask(p, c.instance, Providers(), texels, {64u, 64u});
					if (!mask.ok || !mask.wrap || mask.row.uvSet != 0u || !mask.row.exact) {
						failures.push_back(m.name + ": its mask: " + (mask.ok ? std::string(mask.wrap ? "not exact" : "not periodic") : mask.reason));
					}
				}
				if (m.name == "M_usd_preview_surface" && p.coverage.cls == CoverageClass::Programmable) {
					failures.push_back(m.name + ": `st` is UV set 0, so its coverage is not programmable: " + p.coverage.reason);
				}
				classes[CoverageClassName(p.coverage.cls)]++;
				std::printf("  %-34s %s  nodes %3u  slots %2zu (%3u B)  roles %u  closures %u  record %3u B  coverage %s%s%s\n", m.name.c_str(),
							p.hash.Hex().c_str(), p.statistics.canonicalNodes, p.Constants().slots.size(), p.Constants().size,
							static_cast<uint32_t>(p.roles.size()), p.surface.closures, p.surface.recordBytes, CoverageClassName(p.coverage.cls),
							p.coverage.reason.empty() ? "" : ": ", p.coverage.reason.c_str());
				std::printf("  %-34s fit:", "");
				for (const FitError &e : c.fitErrors) {
					const ProgramFit *f = e.preset == "surfacelite" ? &p.surfaceLite : p.FindFit(e.preset);
					if (e.exact) {
						std::printf("  %s %u B exact", e.preset.c_str(), f ? f->recordBytes : 0u);
					} else {
						std::printf("  %s %u B err %.3f", e.preset.c_str(), f ? f->recordBytes : 0u, e.albedoError);
					}
				}
				std::printf("\n");
				if (std::getenv("MATERIAL_COMPILER_DESCRIBE")) {
					std::printf("%s", DescribeProgram(p).c_str());
				}
			}
			for (const mtlx::LoadedValueGraph &v : r.valueGraphs) {
				if (v.outputs.empty() || HasErrors(v.diagnostics)) {
					continue;
				}
				++valueGraphs;
				CompileResult c;
				const std::string failure = Check(ReadAll(v), c, worstBlock);
				if (!failure.empty()) {
					failures.push_back(file + " " + v.name + " (value graph): " + failure);
				}
			}
		}
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		std::printf("fixtures: %zu materials, %zu distinct programs; %zu value graphs (%zu outputs of other types not compared); %zu programs respecialised on "
					"recompiling; worst binary32 difference %.2e (%.1f s)\n",
					materials, programs.size(), valueGraphs, g_unchecked, g_respecialised, worstBlock, seconds);
		for (const auto &[cls, n] : classes) {
			std::printf("  coverage class %s: %u\n", cls.c_str(), n);
		}
		for (const auto &[hash, names] : programs) {
			if (names.size() > 1) {
				std::printf("  shared program %016llx:", static_cast<unsigned long long>(hash));
				for (const std::string &n : names) {
					std::printf(" %s", n.c_str());
				}
				std::printf("\n");
			}
		}
		if (g_respecialised != 0) {
			failures.push_back(std::to_string(g_respecialised) + " programs respecialised on recompiling (a static literal came back as a slot)");
		}
		for (const std::string &f : failures) {
			std::printf("FAIL %s\n", f.c_str());
		}
		return failures.empty() ? EXIT_SUCCESS : EXIT_FAILURE;
	}

	int RunTestSuite() {
		const auto start = std::chrono::steady_clock::now();
		std::vector<std::filesystem::path> files;
		for (const auto &e : std::filesystem::recursive_directory_iterator(g_args.testsuite)) {
			if (e.path().extension() == ".mtlx") {
				files.push_back(e.path());
			}
		}
		std::sort(files.begin(), files.end());
		size_t graphs = 0, compiled = 0, notCompiled = 0;
		double worstBlock = 0.0;
		std::set<uint64_t> programs;
		std::vector<std::string> failures;
		for (const std::filesystem::path &file : files) {
			mtlx::LoadOptions options;
			options.valueGraphs = true;
			const mtlx::LoadResult r = mtlx::LoadFile(Libs(), file, options);
			for (const mtlx::LoadedValueGraph &v : r.valueGraphs) {
				if (v.outputs.empty()) {
					continue;
				}
				++graphs;
				const MaterialGraph g = ReadAll(v);
				CompileResult c;
				const std::string failure = Check(g, c, worstBlock);
				if (!c.Ok() && HasErrors(v.diagnostics)) {
					++notCompiled; // the loader already reported it (MaterialsMtlxTestSuite counts these)
					continue;
				}
				if (!failure.empty()) {
					failures.push_back(file.filename().string() + " " + v.name + ": " + failure);
					continue;
				}
				++compiled;
				programs.insert(c.program->hash.value);
			}
		}
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		std::printf(
			"MaterialX stdlib test suite: %zu documents, %zu value graphs, %zu compiled and equivalent (%zu distinct programs), %zu with load "
			"errors skipped, %zu outputs of other types not compared, %zu programs respecialised on recompiling, worst binary32 difference %.2e (%.1f s)\n",
			files.size(), graphs, compiled, programs.size(), notCompiled, g_unchecked, g_respecialised, worstBlock, seconds);
		for (const std::string &f : failures) {
			std::printf("FAIL %s\n", f.c_str());
		}
		return failures.empty() ? EXIT_SUCCESS : EXIT_FAILURE;
	}

} // namespace

int main(int argc, char **argv) {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--mtlx-libraries" && i + 1 < argc) {
			g_args.mtlxLibraries = argv[++i];
		} else if (a == "--brlib" && i + 1 < argc) {
			g_args.brlib = argv[++i];
		} else if (a == "--testsuite" && i + 1 < argc) {
			g_args.testsuite = argv[++i];
		} else {
			g_args.fixtures.push_back(a);
		}
	}
	if (g_args.mtlxLibraries.empty() || g_args.brlib.empty()) {
		std::fprintf(stderr, "usage: MaterialCompilerFixtureTests --mtlx-libraries <dir> --brlib <dir> (<fixture.mtlx>... | --testsuite <dir>)\n");
		return 2;
	}
	try {
		RegisterTestKind();
		return g_args.testsuite.empty() ? RunFixtures() : RunTestSuite();
	} catch (const std::exception &e) {
		std::printf("FAIL %s\n", e.what());
		return EXIT_FAILURE;
	}
}
