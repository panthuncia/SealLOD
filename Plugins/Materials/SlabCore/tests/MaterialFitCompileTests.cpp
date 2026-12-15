// The compiler's budget fit (Materials_Overhaul_Plan.md §4.1 stage 7, §6.4; docs/material/Materials_Compiler.md §9): plans per
// OD5 preset, SurfaceLite, the fit error table per kind pair (directional albedo against the unfitted form; coverage and the
// occupied transmittance kept), plans that do not depend on weights, the last resorts (drop a glint variant, ToSlab a registered
// kind), overlay plans (OD19) with endpointExact, presets and overlays in program identity, and the report. CPU only.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReport.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabTables.h"

using namespace slab;
using namespace slab::mg;
using mg::NodeId;
using mg::Value;

namespace {

	void Require(bool condition, const std::string &message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	using B = MaterialGraphBuilder;

	ProviderRegistry &Host() {
		static ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			return r;
		}();
		return registry;
	}

	CompileResult Compile(const MaterialGraph &g, CompileOptions o = {}) {
		o.tables = &BakedSlabTables();
		CompileResult r = CompileMaterial(g, Host(), o);
		Require(r.Ok(), g.name + ": does not compile:\n" + FormatDiagnostics(r.diagnostics));
		Require(r.program->fitted, g.name + ": not fitted:\n" + FormatDiagnostics(r.diagnostics));
		return r;
	}

	const FitError &ErrorOf(const CompileResult &r, const std::string &preset) {
		for (const FitError &e : r.fitErrors) {
			if (e.preset == preset) {
				return e;
			}
		}
		throw std::runtime_error(r.program->canonical.name + ": no fit error for " + preset);
	}

	// Every fit within its budget, SurfaceLite one closure, coverage and U kept.
	void RequireFits(const CompileResult &r) {
		const Program &p = *r.program;
		Require(p.fits.size() == DefaultBudgetPresets().size(), "a fit per preset");
		for (const ProgramFit &f : p.fits) {
			Require(f.plan.withinBudget && f.plan.after.Within(f.budget), p.canonical.name + ": " + f.preset + " over budget: " + f.plan.Describe());
			Require(f.recordBytes <= f.budget.recordBytes, p.canonical.name + ": " + f.preset + " record bytes");
		}
		Require(p.surfaceLite.plan.withinBudget && p.surfaceLite.plan.after.closures <= 1 && p.surfaceLite.plan.after.covers == 0 &&
					p.surfaceLite.recordBytes <= kSurfaceLiteBudget.recordBytes,
				p.canonical.name + ": SurfaceLite: " + p.surfaceLite.plan.Describe());
		Require(r.fitErrors.size() == p.fits.size() + 1, "an error per fit");
		for (const FitError &e : r.fitErrors) {
			Require(e.measured, p.canonical.name + ": " + e.preset + " not measured");
			Require(e.coverageError < 1e-9 && e.transmittanceError < 1e-9,
					p.canonical.name + ": " + e.preset + " changes coverage or U: " + std::to_string(e.coverageError) + ", " + std::to_string(e.transmittanceError));
		}
	}

	// --- Closures ---

	enum class K { Dielectric, Metal, Coat, Fuzz };
	const char *KName(K k) {
		switch (k) {
		case K::Dielectric: return "dielectric";
		case K::Metal: return "metal";
		case K::Coat: return "coat";
		case K::Fuzz: return "fuzz";
		}
		return "?";
	}

	NodeId Make(B &b, K k, const std::string &name) {
		switch (k) {
		case K::Dielectric:
			return b.Closure("br_slab", {Arg("diffuse_albedo", Value::Color3(0.6, 0.45, 0.3)), Arg("f0", Value::Color3(0.04, 0.04, 0.04)), Arg("roughness", 0.55)},
							 name);
		case K::Metal:
			return b.Closure("br_slab", {Arg("diffuse_albedo", Value::Color3(0, 0, 0)), Arg("f0", Value::Color3(0.95, 0.64, 0.54)), Arg("roughness", 0.3)},
							 name);
		case K::Coat:
			return b.Closure("br_slab",
							 {Arg("diffuse_albedo", Value::Color3(0, 0, 0)), Arg("f0", Value::Color3(0.04, 0.04, 0.04)), Arg("roughness", 0.06),
							  Arg("medium", Value::Boolean(true)), Arg("medium_transmittance", Value::Color3(0.9, 0.7, 0.5)), Arg("medium_distance", 0.5)},
							 name);
		case K::Fuzz: return b.Closure("br_fuzz", {Arg("color", Value::Color3(0.7, 0.2, 0.2)), Arg("roughness", 0.6)}, name);
		}
		return kInvalid;
	}

	MaterialGraph Pair(K a, K bk, bool layer, double w) {
		B b(std::string(KName(a)) + (layer ? "/" : "|") + KName(bk));
		const NodeId x = Make(b, a, "a");
		const NodeId y = Make(b, bk, "b");
		b.Outputs().surface = layer ? B::Out(b.Layer(B::Out(x), B::Out(y), 1e-3)) : B::Out(b.Mix(B::Out(x), B::Out(y), w));
		return b.Build();
	}

	// Four closures with three cover levels: over every preset.
	MaterialGraph Busy(double w) {
		B b("busy");
		const NodeId d = Make(b, K::Dielectric, "d");
		const NodeId m = Make(b, K::Metal, "m");
		const NodeId f = Make(b, K::Fuzz, "f");
		const NodeId c = Make(b, K::Coat, "c");
		const NodeId c2 = Make(b, K::Coat, "c2");
		const NodeId base = b.Mix(B::Out(d), B::Out(m), w);
		const NodeId sheen = b.Layer(B::Out(f), B::Out(base), 1e-4);
		const NodeId coated = b.Layer(B::Out(c), B::Out(sheen), 1e-3);
		b.Outputs().surface = B::Out(b.Layer(B::Out(c2), B::Out(coated), 1e-3));
		return b.Build();
	}

	// --- Tests ---

	void TestKindPairTable() {
		const K kinds[] = {K::Dielectric, K::Metal, K::Coat, K::Fuzz};
		std::printf("  fit error table: max |directional albedo - reference| over mu and channels (gain), per preset\n");
		std::printf("  %-22s", "pair");
		for (const BudgetPreset &p : DefaultBudgetPresets()) {
			std::printf(" %-20s", p.name.c_str());
		}
		std::printf(" %-20s\n", "surfacelite");
		double worst = 0.0;
		for (const bool layer : {false, true}) {
			for (K a : kinds) {
				for (K bk : kinds) {
					if (!layer && bk < a) {
						continue; // a Mix is symmetric
					}
					const CompileResult r = Compile(Pair(a, bk, layer, 0.4));
					RequireFits(r);
					std::printf("  %-22s", r.program->canonical.name.c_str());
					for (const FitError &e : r.fitErrors) {
						char cell[64];
						if (e.exact) {
							std::snprintf(cell, sizeof cell, "exact");
						} else {
							std::snprintf(cell, sizeof cell, "%.4f (%+.4f)", e.albedoError, e.albedoGain);
						}
						std::printf(" %-20s", cell);
						worst = std::max(worst, e.albedoError);
					}
					std::printf("\n");
					// Two closures fit high and medium without operations (a Layer: one cover).
					Require(r.program->FindFit("high")->plan.ops.empty() && r.program->FindFit("medium")->plan.ops.empty(),
							r.program->canonical.name + ": two closures need no fit at high or medium");
					Require(!r.program->surfaceLite.plan.ops.empty(), r.program->canonical.name + ": SurfaceLite fits");
				}
			}
		}
		const CompileResult busy = Compile(Busy(0.4));
		RequireFits(busy);
		std::printf("  %-22s", "busy (4 closures, 3 covers)");
		for (const FitError &e : busy.fitErrors) {
			char cell[64];
			std::snprintf(cell, sizeof cell, e.exact ? "exact" : "%.4f (%+.4f)", e.albedoError, e.albedoGain);
			std::printf(" %-20s", cell);
		}
		std::printf("\n");
		Require(!busy.program->FindFit("high")->plan.ops.empty(), "busy: three covers exceed high's two");
		// SlabFitTests' own table reaches 0.68 (fuzz + coat at grazing): the fit matches albedo at normal incidence and on average,
		// not per direction. This is a sanity bound, not a quality target.
		Require(worst < 0.6, "a pair's fit error is implausibly large: " + std::to_string(worst));
	}

	void TestWeightIndependence() {
		const CompileResult a = Compile(Busy(0.4));
		const CompileResult b = Compile(Busy(0.85));
		Require(a.program->hash == b.program->hash, "a weight edit changes the program");
		for (size_t k = 0; k < a.program->fits.size(); ++k) {
			Require(a.program->fits[k].plan.Describe() == b.program->fits[k].plan.Describe(), "a weight edit changes a plan");
		}
		Require(a.program->surfaceLite.plan.Describe() == b.program->surfaceLite.plan.Describe(), "a weight edit changes SurfaceLite");
		RequireFits(b);
	}

	void TestIdentity() {
		const MaterialGraph g = Busy(0.4);
		const ProgramHash base = Compile(g).program->hash;
		CompileOptions presets;
		presets.budgets = {{"only", {2, 1, 64}}};
		Require(Compile(g, presets).program->hash != base, "the budget presets are not identity");
		CompileOptions overlays;
		NormalForm one;
		one.closures.push_back({});
		one.closures.back().weight = 1.0;
		overlays.overlays = {{"decal", OverlayOperator::MixOver, one}};
		Require(Compile(g, overlays).program->hash != base, "the overlay shapes are not identity");
		Require(Compile(g).program->hash == base, "the fit is not deterministic");
	}

	void TestGlintDrop() {
		// One glinting slab: 4 + 16 + 16 = 36 B. A 24 B cap leaves only the last resort: drop the variant.
		B b("glint");
		b.Outputs().surface = B::Out(b.Closure("br_slab", {Arg("f0", Value::Color3(0.9, 0.9, 0.9)), Arg("roughness", 0.2), Arg("glint", Value::Boolean(true))}));
		CompileOptions o;
		o.budgets = {{"tight", {1, 0, 24}}, {"low", {1, 0, 36}}};
		const CompileResult r = Compile(b.Build(), o);
		const ProgramFit &tight = *r.program->FindFit("tight");
		Require(r.program->fitShape.closures.size() == 1 && r.program->fitShape.closures[0].extensions.Has(ExtensionKind::Glint), "the glint variant is in the fit's shape");
		Require(tight.plan.before.recordBytes == 36, "a glinting slab's record: " + std::to_string(tight.plan.before.recordBytes));
		Require(tight.plan.ops.size() == 1 && tight.plan.ops[0].kind == FitOpKind::DropExtension && tight.plan.withinBudget, "drop extension: " + tight.plan.Describe());
		Require(r.program->FindFit("low")->plan.ops.empty(), "36 B holds the glint");
	}

	// A test-only two-unit Distribution extension (OP8.1, id 25); its payload is not read here.
	class WideExtension final : public ExtensionKindModel {
	public:
		ExtensionKind Id() const override { return static_cast<ExtensionKind>(25); }
		std::string_view Name() const override { return "TEST_WIDE"; }
		std::string_view HlslType() const override { return "SlabExtensionTestWide"; }
		std::string_view HlslInclude() const override { return "TestKinds/testWide.hlsli"; }
		uint32_t Units() const override { return 2; }
		KindWords Encode(std::span<const double>) const override { return {}; }
		KindPayload PayloadOf(const KindWords &) const override { return {}; }
		std::vector<SurfaceExtension> ExampleExtensions() const override { return {}; }
	};

	void TestExtensionDrop() {
		// One glinting slab with a two-unit extension: 4 + 16 + 16 (glint) + 32 + 4 (table) = 72 B. At 36 B the last resort drops
		// the closure's last extension (the registered one), keeping the glint; at 24 B both.
		static const WideExtension wide;
		RegisterExtensionKind(wide);
		RegisterExtensionSchema(RegisteredExtensionSchema(wide));
		B b("glint and wide");
		const NodeId slab = b.Closure("br_slab", {Arg("f0", Value::Color3(0.9, 0.9, 0.9)), Arg("roughness", 0.2), Arg("glint", Value::Boolean(true))});
		b.Outputs().surface = B::Out(b.Extension("br_ext_test_wide", B::Out(slab), {}));
		CompileOptions o;
		o.budgets = {{"mid", {1, 0, 36}}, {"tight", {1, 0, 24}}, {"open", {1, 0, 72}}};
		const CompileResult r = Compile(b.Build(), o);
		Require(r.program->fitShape.closures.size() == 1 && r.program->fitShape.closures[0].extensions.Size() == 2 &&
					r.program->fitShape.closures[0].extensions[0] == ExtensionKind::Glint && r.program->fitShape.closures[0].extensions[1] == wide.Id(),
				"the fit's shape: the glint, then the extension");
		const ProgramFit &mid = *r.program->FindFit("mid");
		Require(mid.plan.before.recordBytes == 72 && r.program->surface.recordBytes == 72, "the record: " + std::to_string(mid.plan.before.recordBytes));
		Require(mid.plan.ops.size() == 1 && mid.plan.ops[0].kind == FitOpKind::DropExtension && mid.plan.withinBudget && mid.plan.after.recordBytes == 36,
				"drop the registered extension: " + mid.plan.Describe());
		const ProgramFit &tight = *r.program->FindFit("tight");
		Require(tight.plan.ops.size() == 2 && tight.plan.withinBudget, "then the glint: " + tight.plan.Describe());
		Require(r.program->FindFit("open")->plan.ops.empty(), "72 B holds both");
	}

	class TintKind final : public ClosureKindModel {
	public:
		ClosureKind Id() const override { return static_cast<ClosureKind>(16); }
		std::string_view Name() const override { return "TEST_TINT"; }
		std::string_view HlslType() const override { return "TestTint"; }
		std::string_view HlslInclude() const override { return "testTint.hlsli"; }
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
			KindWords r{};
			for (size_t k = 0; k < 3; ++k) {
				r[k] = std::bit_cast<uint32_t>(static_cast<float>(k < p.size() ? p[k] : 1.0));
			}
			return r;
		}
		SurfaceClosure FromBase(const SurfaceClosure &base, const KindWords &record) const override {
			const Vec3 albedo =
				SlabClosureParameters(base).diffuseAlbedo * Vec3{std::bit_cast<float>(record[0]), std::bit_cast<float>(record[1]), std::bit_cast<float>(record[2])};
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

	void TestRegisteredToSlab() {
		static const TintKind kind;
		RegisterClosureKind(kind);
		KindSchema schema;
		schema.node = "br_test_tint";
		schema.nodedef = "ND_br_test_tint";
		schema.kind = kind.Id();
		KindSchemaInput albedo{"albedo", {BaseType::Color3, Space::None}, Value::Color3(0.8, 0.8, 0.8), false, false, KindInputRole::DiffuseAlbedo, 0};
		KindSchemaInput tint{"tint", {BaseType::Color3, Space::None}, Value::Color3(1, 1, 1), false, false, KindInputRole::Record, 0};
		KindSchemaInput normal{"normal", {BaseType::Vector3, Space::World}, Value::Vector3(0, 0, 1), false, true, KindInputRole::Normal, 0};
		schema.inputs = {albedo, tint, normal};
		RegisterKindSchema(schema);

		// One registered closure: 4 + 32 = 36 B. Under a 24 B cap the last resort projects it onto a Slab.
		B b("tinted");
		b.Outputs().surface = B::Out(b.Closure("br_test_tint", {Arg("albedo", Value::Color3(0.5, 0.5, 0.5)), Arg("tint", Value::Color3(1.0, 0.5, 0.25))}));
		CompileOptions o;
		o.budgets = {{"tight", {1, 0, 24}}, {"low", {1, 0, 36}}};
		const CompileResult r = Compile(b.Build(), o);
		const ProgramFit &tight = *r.program->FindFit("tight");
		Require(tight.plan.before.recordBytes == 36, "a registered kind's record: " + std::to_string(tight.plan.before.recordBytes));
		Require(tight.plan.ops.size() == 1 && tight.plan.ops[0].kind == FitOpKind::ToSlab && tight.plan.withinBudget, "ToSlab: " + tight.plan.Describe());
		const FitError &e = ErrorOf(r, "tight");
		std::printf("  registered kind to Slab: albedo error %.4f (%+.4f)\n", e.albedoError, e.albedoGain);
		Require(e.albedoError < 0.05 && e.coverageError < 1e-9, "ToSlab of a diffuse kind keeps its albedo");
		Require(r.program->FindFit("low")->plan.ops.empty(), "36 B holds the registered kind");
	}

	void TestOverlays() {
		NormalForm one;
		one.closures.push_back({});
		one.closures.back().weight = 1.0;
		CompileOptions o;
		o.overlays = {{"decal", OverlayOperator::MixOver, one}, {"snow", OverlayOperator::LayerOver, one}};
		const CompileResult r = Compile(Busy(0.4), o);
		const Program &p = *r.program;
		Require(p.overlayFits.size() == 2 * DefaultBudgetPresets().size(), "an overlay plan per source and preset");
		std::printf("  overlay plans (busy):\n");
		for (const ProgramOverlayFit &f : p.overlayFits) {
			std::printf("    %-6s %-7s %-40s endpointExact %s\n", f.source.c_str(), f.preset.c_str(), f.plan.Describe().c_str(), f.plan.endpointExact ? "yes" : "no");
			Require(f.plan.withinBudget, f.source + " " + f.preset + ": over budget");
		}
		// A one-closure source mixed over a two-closure program at high: one source-first merge, exact at both endpoints.
		const CompileResult pair = Compile(Pair(K::Dielectric, K::Metal, false, 0.4), o);
		for (const ProgramOverlayFit &f : pair.program->overlayFits) {
			if (f.source == "decal" && f.preset == "high") {
				Require(f.plan.ops.empty() && f.plan.endpointExact, "three closures fit high: " + f.plan.Describe());
			}
			if (f.source == "decal" && f.preset == "medium") {
				Require(f.plan.endpointExact && !f.plan.ops.empty(), "decal at medium: source-first and exact: " + f.plan.Describe());
			}
		}
	}

	void TestReport() {
		NormalForm one;
		one.closures.push_back({});
		one.closures.back().weight = 1.0;
		CompileOptions o;
		o.overlays = {{"decal", OverlayOperator::MixOver, one}};
		B b("reported");
		const NodeId tex = b.Node("image", BaseType::Color3, {Arg("file", Value::Filename("a \"quoted\" name.png"))});
		const NodeId d = b.Closure("br_slab", {Arg("diffuse_albedo", B::Out(tex))});
		const NodeId c = Make(b, K::Coat, "coat");
		b.Outputs().surface = B::Out(b.Layer(B::Out(c), B::Out(d), 1e-3));
		const CompileResult r = Compile(b.Build(), o);
		const std::string text = ProgramReportText(*r.program, &r);
		const std::string json = ProgramReportJson(*r.program, &r);
		for (const char *key : {"hash:", "slices:", "requirements:", "coverage:", "derivatives:", "fit:", "preset: high", "preset: surfacelite", "endpointExact:"}) {
			Require(text.find(key) != std::string::npos, std::string("the text report lacks ") + key + "\n" + text);
		}
		for (const char *key : {"\"program\"", "\"layouts\"", "\"recordBytes\"", "\"albedo\"", "\"endpointExact\"", "\"family\""}) {
			Require(json.find(key) != std::string::npos, std::string("the JSON report lacks ") + key);
		}
		// Balanced and quoted: the braces and brackets outside strings balance.
		int depth = 0;
		bool inString = false;
		for (size_t k = 0; k < json.size(); ++k) {
			const char ch = json[k];
			if (inString) {
				if (ch == '\\') {
					++k;
				} else if (ch == '"') {
					inString = false;
				}
				continue;
			}
			inString = ch == '"';
			depth += (ch == '{' || ch == '[') ? 1 : (ch == '}' || ch == ']') ? -1 : 0;
			Require(depth >= 0, "the JSON report closes too much");
		}
		Require(depth == 0 && !inString && json.front() == '{', "the JSON report does not balance");
		Require(RequirementNames(0) == "none", "RequirementNames(0)");
	}

	struct TestCase {
		const char *name;
		void (*fn)();
	};

} // namespace

int main() {
	const TestCase tests[] = {
		{"kind pair table", TestKindPairTable}, {"weight independence", TestWeightIndependence}, {"identity", TestIdentity},
		{"glint drop", TestGlintDrop},	{"extension drop", TestExtensionDrop},			{"registered ToSlab", TestRegisteredToSlab},		 {"overlays", TestOverlays},
		{"report", TestReport},
	};
	int failed = 0;
	for (const TestCase &t : tests) {
		try {
			t.fn();
			std::printf("[pass] %s\n", t.name);
		} catch (const std::exception &e) {
			++failed;
			std::printf("[FAIL] %s: %s\n", t.name, e.what());
		}
	}
	std::printf("%d failed\n", failed);
	return failed == 0 ? 0 : 1;
}
