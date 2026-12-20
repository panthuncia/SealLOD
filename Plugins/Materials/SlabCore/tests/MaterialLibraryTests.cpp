// The material library's br_openpbr_surface (docs/material/Materials_Cutover.md stage 1; MaterialLibrary.h): every structural
// variant builds, validates, compiles, evaluates as its source (the compile-evaluate check at f64 and at the block's binary32
// values) and generates HLSL; optional textures coalesce in one family; masked base-colour alpha at a UV transform is class 1
// coverage; the UV transform, the normal decode and the occlusion strength agree with formulas written out here; parallax
// (br_parallax_uv's CPU twin through the reference's per-sample hook) agrees with BasicRenderer's parallax.hlsli written out
// here in D3D texture space; the displacement output (stage 4c) agrees with reyesPatchCommon.hlsli's fixed formula written out
// here, and the generated program names the texture role and UV set it reads; object triplanar (stage 4d, brlib's
// br_object_triplanar written in MaterialX) agrees with the fixed path's ObjectSurfaceSampleTriplanar4 (materialInputs.hlsli until stage 14d) and its normal
// written out here, with the cell hash replaced by cellnoise3d and the cells in MaterialX texture space. CPU only.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <stdexcept>
#include <span>
#include <string>
#include <tuple>
#include <vector>

#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialCoverage.h"
#include "SlabCore/MaterialFeedback.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialGraphSerial.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialLibrary.h"
#include "SlabCore/MaterialNodeImport.h"
#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"
#include "SlabCore/MaterialRow.h"
#include "SlabCore/SlabKindIds.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabTables.h"

using namespace slab;
using namespace slab::mg;
using namespace slab::mg::library;
using mg::Value;

namespace {

	using AlphaMode = mg::AlphaMode;
	using ColorSpace = mg::ColorSpace;

	void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	ProviderRegistry& Host() {
		static ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			for (const char* name : { "test.parallax_scale", "test.parallax_steps" }) {
				ProviderRegistration p;
				p.name = name;
				p.type = { BaseType::Float, Space::None };
				r.Register(std::move(p));
			}
			return r;
		}();
		return registry;
	}

	CompileOptions Options() {
		CompileOptions o;
		o.families.push_back(OpenPBRSurfaceFamily());
		return o;
	}

	// A texel that depends on the file and the coordinate; an empty name is the neutral white.
	ReferenceInputs Inputs(double u = 0.31, double v = 0.72) {
		ReferenceInputs in;
		in.sample.values["uv0"] = Value::Vector2(u, v);
		in.sample.values["uv1"] = Value::Vector2(0.6, 0.15);
		in.sample.values["color0"] = Value::Color3(0.9, 0.7, 0.5);
		in.sample.values["Nworld"] = Value::Vector3(0.0, 0.0, 1.0);
		in.sample.values["Tworld"] = Value::Vector3(1.0, 0.0, 0.0);
		in.sample.values["Bworld"] = Value::Vector3(0.0, 1.0, 0.0);
		in.sample.values[kViewDirectionWorld] = Value::Vector3(0.3, -0.2, -0.932738);
		in.sample.values["test.parallax_scale"] = Value::Float(0.8);
		in.sample.values["test.parallax_steps"] = Value::Float(0.55);
		in.sample.values["Pobject"] = Value::Vector3(0.37 + u, -1.21, 2.05 * v);
		in.sample.values["Nobject"] = Value::Vector3(0.3, -0.5, 0.81);
		AddLibraryCustomTwins(in);
		in.texels = [](const TextureQuery& q) -> std::optional<std::array<double, 4>> {
			if (q.file.empty()) {
				return std::array<double, 4>{ 1.0, 1.0, 1.0, 1.0 };
			}
			const double k = 0.137 * static_cast<double>(q.file.size() % 7);
			const auto frac = [](double x) { return x - std::floor(x); };
			return std::array<double, 4>{ frac(0.3 + k + 0.5 * q.uv[0]), frac(0.6 + 0.7 * q.uv[1] + k), 0.25 + 0.5 * q.uv[0] * q.uv[1],
				frac(0.4 + 0.5 * q.uv[0] + k) };
		};
		return in;
	}

	CompileResult Compile(const MaterialGraph& g) {
		CompileResult r = CompileMaterial(g, Host(), Options());
		Require(r.Ok() && !HasErrors(r.diagnostics), g.name + ": does not compile:\n" + FormatDiagnostics(r.diagnostics) + DumpMaterialGraph(g));
		return r;
	}

	void RequireEquivalent(const MaterialGraph& g, const CompileResult& r, const std::string& what) {
		for (const auto& [u, v] : { std::pair{ 0.31, 0.72 }, std::pair{ 0.05, 0.4 }, std::pair{ 0.83, 0.97 } }) {
			EquivalenceOptions exact;
			exact.tables = &BakedSlabTables();
			const EquivalenceReport e = CheckEquivalence(g, *r.program, r.instance, Host(), Inputs(u, v), exact);
			Require(e.equal && e.compared > 0, what + ": the program does not evaluate as the source (exact): " + e.mismatch);
			EquivalenceOptions block = exact;
			block.values = InstanceValues::Block;
			block.tolerance = 2e-5;
			const EquivalenceReport b = CheckEquivalence(g, *r.program, r.instance, Host(), Inputs(u, v), block);
			Require(b.equal, what + ": the program does not evaluate as the source (block): " + b.mismatch);
		}
	}

	ReferenceMaterial Evaluate(const MaterialGraph& g, const ReferenceInputs& in) {
		const LinkResult link = Link(g, Host());
		MaterialReference reference(g, link, in, &BakedSlabTables());
		ReferenceMaterial m = reference.EvaluateMaterial();
		Require(!HasErrors(m.diagnostics), g.name + ": the reference reports errors:\n" + FormatDiagnostics(m.diagnostics));
		return m;
	}

	TextureSlot Slot(std::string file, ColorSpace space = ColorSpace::Data, uint32_t uvSet = 0) {
		TextureSlot s;
		s.file = std::move(file);
		s.colorSpace = space;
		s.uvSet = uvSet;
		return s;
	}

	OpenPBRSurfaceArguments Textured() {
		OpenPBRSurfaceArguments a;
		a.name = "textured";
		a.baseColor = { 0.9, 0.8, 0.7 };
		a.baseColorTexture = Slot("albedo.png", ColorSpace::SrgbRec709);
		a.metalness = 0.6;
		a.metalnessTexture = Slot("orm.png");
		a.metalnessTexture.channels[0] = 2;
		a.roughness = 0.7;
		a.roughnessTexture = Slot("orm.png");
		a.roughnessTexture.channels[0] = 1;
		a.occlusionTexture = Slot("orm.png");
		a.occlusionStrength = 0.8;
		a.normal.texture = Slot("normal.png");
		a.normal.scale = 0.75;
		a.emission = { 2.0, 1.5, 0.5 };
		a.emissionTexture = Slot("emissive.png", ColorSpace::SrgbRec709);
		a.dielectricF0 = { 0.05, 0.04, 0.03 };
		a.metalF0Scale = 0.9;
		return a;
	}

	// The structural variants a MaterialDescription can produce.
	std::vector<std::pair<std::string, OpenPBRSurfaceArguments>> Variants() {
		std::vector<std::pair<std::string, OpenPBRSurfaceArguments>> v;
		OpenPBRSurfaceArguments plain;
		plain.name = "plain";
		v.emplace_back("plain", plain);
		v.emplace_back("textured", Textured());
		{
			OpenPBRSurfaceArguments a = Textured();
			a.name = "layered";
			a.coat = true;
			a.coatWeight = 0.7;
			a.coatColor = { 0.9, 0.8, 0.6 };
			a.coatRoughness = 0.15;
			a.coatIor = 1.5;
			a.coatWeightTexture = Slot("coatmask.png");
			a.fuzz = true;
			a.fuzzWeight = 0.5;
			a.fuzzColor = { 0.8, 0.3, 0.3 };
			a.fuzzRoughness = 0.6;
			a.fuzzColorTexture = Slot("fuzz.png", ColorSpace::SrgbRec709);
			v.emplace_back("coat and fuzz", a);
		}
		{
			OpenPBRSurfaceArguments a = Textured();
			a.name = "fuzz";
			a.fuzz = true;
			a.fuzzWeight = 0.4;
			v.emplace_back("fuzz without coat", a);
		}
		{
			OpenPBRSurfaceArguments a;
			a.name = "masked";
			a.baseColorTexture = Slot("leaf.png", ColorSpace::SrgbRec709);
			a.alphaMode = AlphaMode::Mask;
			a.coverageFromBaseAlpha = true;
			a.alphaCutoff = 0.33;
			a.uvTransform.m = { 0.5, 0.1, -0.1, 0.5 };
			a.uvTransform.offset = { 0.2, 0.25 };
			v.emplace_back("masked", a);
		}
		{
			OpenPBRSurfaceArguments a = Textured();
			a.name = "blend";
			a.alphaMode = AlphaMode::Blend;
			a.opacity = 0.6;
			a.coverageFromBaseAlpha = true;
			a.opacityTexture = Slot("opacity.png");
			a.opacityTexture.channels[0] = 3;
			v.emplace_back("blend", a);
		}
		{
			OpenPBRSurfaceArguments a = Textured();
			a.name = "glint";
			a.glint = true;
			a.glintDensity = 2.0e5;
			a.glintMicroRoughness = 0.05;
			a.glintFilterWidth = 1.5;
			v.emplace_back("glint", a);
		}
		{
			OpenPBRSurfaceArguments a = Textured();
			a.name = "object space";
			a.normal.objectSpace = true;
			a.normal.negate = true;
			v.emplace_back("object-space normals", a);
		}
		{
			OpenPBRSurfaceArguments a = Textured();
			a.name = "bc5";
			a.normal.reconstructZ = true;
			a.normal.invertGreen = true;
			a.vertexColor = false;
			v.emplace_back("two-channel normals", a);
		}
		{
			OpenPBRSurfaceArguments a = Textured();
			a.name = "two sets";
			a.emissionTexture.uvSet = 1;
			a.occlusionTexture = Slot("lightmap.png", ColorSpace::Data, 1);
			v.emplace_back("two UV sets", a);
		}
		{
			OpenPBRSurfaceArguments a = Textured();
			a.name = "parallax";
			a.heightTexture = Slot("height.png");
			a.heightScale = 0.04;
			a.emissionTexture.uvSet = 1; // not marched
			a.parallaxScaleInput = "test.parallax_scale";
			a.parallaxStepsInput = "test.parallax_steps";
			a.uvTransform.m = { 0.7, 0.2, -0.15, 0.9 };
			v.emplace_back("parallax", a);
		}
		{
			OpenPBRSurfaceArguments a;
			a.name = "parallax from alpha";
			a.baseColorTexture = Slot("leaf.png", ColorSpace::SrgbRec709);
			a.heightTexture = a.baseColorTexture;
			a.heightTexture.channels[0] = 3;
			a.alphaMode = AlphaMode::Mask;
			a.coverageFromBaseAlpha = true;
			v.emplace_back("parallax, height from base alpha, masked", a);
		}
		{
			OpenPBRSurfaceArguments a = Textured();
			a.name = "displaced";
			a.heightTexture = Slot("height.png");
			a.displacement = true;
			a.displacementMin = -0.2;
			a.displacementMax = 0.6;
			a.uvTransform.m = { 0.7, 0.2, -0.15, 0.9 };
			v.emplace_back("displacement", a);
			a.name = "displaced atlas";
			a.heightTexture = Slot("atlas_height.dds", ColorSpace::Data, 1);
			a.heightUntransformed = true;
			v.emplace_back("displacement, atlas in UV set 1", a);
		}
		return v;
	}

	void TestVariants() {
		for (const auto& [what, arguments] : Variants()) {
			const MaterialGraph g = BuildOpenPBRSurface(arguments);
			const CompileResult r = Compile(g);
			RequireEquivalent(g, r, what);
			Require(r.program->family.valid, what + ": not in br_openpbr_surface's family");
			const GeneratedProgram hlsl = GenerateProgramHlsl(*r.program, Host());
			Require(hlsl.ok, what + ": no HLSL:\n" + FormatDiagnostics(hlsl.diagnostics));
			Require(!r.functions.empty() && r.functions.front().find(kOpenPBRSurfaceNode) != std::string::npos ||
						!r.functions.empty() && r.functions.front().find(kOpenPBRSurfaceFunction) != std::string::npos,
				what + ": the inlined function is not recorded");
			std::printf("  %-22s closures %u, slots %zu, roles %zu, coverage class %s, simple %s\n", what.c_str(), r.program->surface.closures,
				r.instance.values.size(), r.program->roles.size(), CoverageClassName(r.program->coverage.cls), r.program->surface.maySimple ? "yes" : "no");
		}
	}

	void TestFamily() {
		// Distinct files: a member that reads one file through two slots shares a role, which is structure, so it is a member
		// whose layout need not nest in the maximal program's (Materials_Compiler.md §6).
		OpenPBRSurfaceArguments full = Textured();
		full.metalnessTexture.file = "metal.png";
		full.roughnessTexture.file = "rough.png";
		OpenPBRSurfaceArguments noMetal = full;
		noMetal.metalnessTexture = {};
		noMetal.roughnessTexture = {};
		OpenPBRSurfaceArguments bare = full;
		bare.baseColorTexture = {};
		bare.metalnessTexture = {};
		bare.roughnessTexture = {};
		bare.emissionTexture = {};
		const CompileResult rf = Compile(BuildOpenPBRSurface(full));
		const CompileResult rm = Compile(BuildOpenPBRSurface(noMetal));
		const CompileResult rb = Compile(BuildOpenPBRSurface(bare));
		for (const CompileResult* r : { &rf, &rm, &rb }) {
			Require(r->program->family.valid && r->program->family.id == rf.program->family.id,
				"one family (valid " + std::to_string(r->program->family.valid) + ")\n" + FormatDiagnostics(r->diagnostics));
			Require(r->program->family.maximal == rf.program->hash, "the full member is the maximal program");
			RequireEquivalent(BuildOpenPBRSurface(r == &rf ? full : r == &rm ? noMetal : bare), *r, "family member");
		}
		Require(rm.program->hash != rf.program->hash && rb.program->hash != rm.program->hash, "absent textures specialise");
		Require(rb.program->roles.size() < rm.program->roles.size() && rm.program->roles.size() < rf.program->roles.size(),
			"absent textures drop their roles");
		// Value edits share a program.
		OpenPBRSurfaceArguments edited = full;
		edited.baseColor = { 0.1, 0.2, 0.3 };
		edited.metalness = 0.1;
		edited.uvTransform.offset = { 0.5, 0.5 };
		edited.normal.scale = 2.0;
		edited.baseColorTexture.file = "other.png";
		Require(Compile(BuildOpenPBRSurface(edited)).program->hash == rf.program->hash, "a value or texture edit changes the program");
		// CompileOptions::familyMaximal (D182): a member compiled as its family's maximal program, each absent texture a neutral
		// placeholder, is the full member's program, its instance the member's family data, and it evaluates as the member does
		// (an empty file samples white, as a host's absent binding does).
		CompileOptions maximal = Options();
		maximal.familyMaximal = true;
		for (const auto& [arguments, member] : { std::pair{ &noMetal, &rm }, std::pair{ &bare, &rb }, std::pair{ &full, &rf } }) {
			const MaterialGraph g = BuildOpenPBRSurface(*arguments);
			const CompileResult rx = CompileMaterial(g, Host(), maximal);
			Require(rx.Ok() && !HasErrors(rx.diagnostics), "familyMaximal does not compile:\n" + FormatDiagnostics(rx.diagnostics));
			Require(rx.program->hash == rf.program->hash && rx.program->family.maximal == rf.program->hash, "familyMaximal gives the maximal program");
			Require(rx.instance.block == member->instance.familyBlock, "the maximal instance's block is the member's family block");
			Require(rx.instance.bindings.size() == rf.instance.bindings.size(), "the maximal instance binds every role");
			RequireEquivalent(g, rx, "familyMaximal");
		}
		// A masked member keeps its coverage reads absent (FamilyOptionalInput::coverage): its coverage class is the member's (one
		// read, class 1), not the maximal program's, and it is a superset of the member in the family below the maximal.
		OpenPBRSurfaceArguments masked = noMetal;
		masked.alphaMode = AlphaMode::Mask;
		masked.coverageFromBaseAlpha = true;
		masked.alphaCutoff = 0.4;
		const MaterialGraph gm = BuildOpenPBRSurface(masked);
		const CompileResult member = Compile(gm);
		const CompileResult rx = CompileMaterial(gm, Host(), maximal);
		Require(rx.Ok() && !HasErrors(rx.diagnostics), "familyMaximal (masked) does not compile:\n" + FormatDiagnostics(rx.diagnostics));
		Require(rx.program->coverage.cls == member.program->coverage.cls && member.program->coverage.cls == CoverageClass::Canonical,
			"familyMaximal (masked) keeps the member's coverage class");
		Require(rx.program->family.id == member.program->family.id && !(rx.program->hash == member.program->hash) &&
					(member.program->family.presentMask & ~rx.program->family.presentMask) == 0u,
			"familyMaximal (masked) is a larger member of the family");
		RequireEquivalent(gm, rx, "familyMaximal (masked)");
	}

	void TestCoverageClass() {
		for (const auto& [what, arguments] : Variants()) {
			const CompileResult r = Compile(BuildOpenPBRSurface(arguments));
			if (arguments.alphaMode == AlphaMode::Opaque) {
				Require(r.program->coverage.cls == CoverageClass::Opaque, what + ": an opaque material has coverage");
			}
			if (what == "masked") {
				const CoverageInfo& c = r.program->coverage;
				Require(c.cls == CoverageClass::Canonical, "masked: class " + std::string(CoverageClassName(c.cls)) + ": " + c.reason);
				Require(c.channel == 3 && c.uvSet == 0 && c.transformed, "masked: the class 1 record");
			}
			// The coverage row (MaterialCoverage.h): the reference's coverage at other coordinates, from the row's reads.
			const MaterialGraph g = BuildOpenPBRSurface(arguments);
			const CoverageRow row = DeriveCoverageRow(*r.program, r.instance, Host());
			Require(row.test == (arguments.alphaMode != AlphaMode::Opaque), what + ": the row's test");
			if (!row.test) {
				continue;
			}
			// Class 1 is exact; the others take the projection (counted by the host), which here still reproduces the coverage.
			Require(row.exact == (r.program->coverage.cls == CoverageClass::Canonical), what + ": exact " + std::to_string(row.exact) + ": " + row.reason);
			Require(std::abs(row.cutoff - (arguments.alphaMode == AlphaMode::Mask ? arguments.alphaCutoff : 0.5)) < 1e-9 || arguments.alphaMode != AlphaMode::Mask,
				what + ": the row's cutoff " + std::to_string(row.cutoff));
			const ReferenceInputs fixture = Inputs();
			for (const auto& [u, v] : { std::pair{ 0.31, 0.72 }, std::pair{ 0.05, 0.4 }, std::pair{ 0.83, 0.97 }, std::pair{ 0.6, 0.1 } }) {
				const double expected = Evaluate(g, Inputs(u, v)).coverage;
				const double got = EvaluateCoverageRow(row, { u, 1.0 - v }, [&](uint32_t role, std::array<double, 2> t) {
					TextureQuery q;
					q.file = r.instance.bindings[role].file;
					q.uv = { t[0] - std::floor(t[0]), t[1] - std::floor(t[1]) }; // repeat
					return *fixture.texels(q);
				});
				Require(std::abs(got - expected) < 1e-6, what + ": the row's coverage " + std::to_string(got) + ", the reference's " + std::to_string(expected));
			}
			std::printf("  %-22s row: factor %.4f, cutoff %.3f, uv%u, reads %zu\n", what.c_str(), row.factor, row.cutoff, row.uvSet, row.reads.size());
		}
	}

	// The UV transform in D3D space: the probe texture returns the coordinate it was sampled at as its colour.
	// Footprint feedback (MaterialFeedback.h): every textured role samples against UV set 0's base, offset by log2 of the UV
	// transform's largest stretch, evaluated per instance (the transform is material constants).
	void TestFeedback() {
		struct Case {
			std::array<double, 4> m;
			double expected; // log2 of the largest singular value of m
		};
		const Case cases[] = {
			{ { 1.0, 0.0, 0.0, 1.0 }, 0.0 },
			{ { 4.0, 0.0, 0.0, 4.0 }, 2.0 },
			{ { 8.0, 0.0, 0.0, 0.5 }, 3.0 },
			{ { 0.5, 0.1, -0.1, 0.5 }, std::log2(std::sqrt(0.26)) },
		};
		const slab::mg::ProgramHash* first = nullptr;
		slab::mg::ProgramHash hash;
		for (const Case& c : cases) {
			OpenPBRSurfaceArguments a = Textured();
			a.uvTransform.m = c.m;
			a.uvTransform.offset = { 0.25, 0.5 };
			const CompileResult r = Compile(BuildOpenPBRSurface(a));
			if (!first) {
				hash = r.program->hash;
				first = &hash;
			}
			Require(r.program->hash == hash, "a UV transform edit changes the program");
			const GeneratedProgram source = GenerateProgramHlsl(*r.program, Host());
			Require(source.ok, "the program does not generate");
			const FeedbackPlan& plan = source.feedback;
			Require(plan.bases.size() == 1 && plan.bases[0].declaration == "uv0" && plan.bases[0].components == 2,
				"one base, UV set 0 (got " + std::to_string(plan.bases.size()) + ")");
			Require(source.source.find("kFeedbackBaseCount = 0x1u") != std::string::npos && source.source.find("FeedbackFootprint") != std::string::npos,
				"the file reports one base");
			const std::vector<float> offsets = FeedbackOffsets(*r.program, r.instance, plan);
			uint32_t sampled = 0;
			for (uint32_t role = 0; role < plan.roles.size(); ++role) {
				const RoleFeedback& f = plan.roles[role];
				if (f.reason == "not sampled") continue;
				++sampled;
				Require(f.base == 0 && f.offsetKnown && !f.offsetStatic, "role " + std::to_string(role) + " has no base or offset: " + f.reason);
				Require(std::abs(offsets[role] - c.expected) < 1e-4, "role " + std::to_string(role) + " offset " + std::to_string(offsets[role]) +
					", expected " + std::to_string(c.expected));
			}
			Require(sampled >= 4, "the textured material samples its textures");
		}
	}

	void TestUvTransform() {
		OpenPBRSurfaceArguments a;
		a.name = "uv";
		a.baseColor = { 1.0, 1.0, 1.0 };
		a.vertexColor = false;
		a.baseColorTexture = Slot("probe");
		a.uvTransform.m = { 0.4, 0.15, -0.1, 0.35 };
		a.uvTransform.offset = { 0.3, 0.2 };
		const MaterialGraph g = BuildOpenPBRSurface(a);
		for (const auto& [x, y] : { std::pair{ 0.2, 0.3 }, std::pair{ 0.7, 0.9 }, std::pair{ 0.5, 0.1 } }) {
			ReferenceInputs in = Inputs(x, y);
			in.texels = [](const TextureQuery& q) -> std::optional<std::array<double, 4>> { return std::array<double, 4>{ q.uv[0], q.uv[1], 0.0, 1.0 }; };
			const ReferenceMaterial m = Evaluate(g, in);
			// MaterialX's (x, y) is D3D's (x, 1 - y); the transform applies in D3D space.
			const double du = x, dv = 1.0 - y;
			const double eu = a.uvTransform.m[0] * du + a.uvTransform.m[1] * dv + a.uvTransform.offset[0];
			const double ev = a.uvTransform.m[2] * du + a.uvTransform.m[3] * dv + a.uvTransform.offset[1];
			const Vec3 got = m.closures.at(0).parameters.diffuseAlbedo;
			char buffer[256];
			std::snprintf(buffer, sizeof(buffer), "uv transform at (%g, %g): (%.9f, %.9f), expected (%.9f, %.9f)", x, y, got.x, got.y, eu, ev);
			Require(std::abs(got.x - eu) < 1e-12 && std::abs(got.y - ev) < 1e-12, buffer);
		}
	}

	Vec3 Normalized(Vec3 v) {
		const double l = std::sqrt(Dot(v, v));
		return v * Splat(1.0 / l);
	}

	// The normal decode, as the fixed path's DecodeMaterialNormalSample and its TBN did, plus the scale on x and y
	// (MaterialX normalmap, glTF's normal scale; Materials_Cutover.md C3).
	void TestNormals() {
		const std::array<double, 4> texel{ 0.7, 0.35, 0.8, 1.0 };
		const Vec3 t = Normalized({ 0.9, 0.1, 0.2 });
		const Vec3 n = Normalized(Cross(t, Normalized({ 0.1, 1.0, -0.2 })));
		const Vec3 b = Cross(n, t);
		struct Case {
			const char* what;
			bool invertGreen, negate, reconstructZ, objectSpace;
			double scale;
		};
		for (const Case& c : { Case{ "plain", false, false, false, false, 1.0 }, Case{ "scaled", false, false, false, false, 0.5 },
				 Case{ "inverted green", true, false, false, false, 1.0 }, Case{ "negated", false, true, false, false, 1.0 },
				 Case{ "two channels", true, false, true, false, 1.3 }, Case{ "object space", false, false, false, true, 1.0 },
				 Case{ "object space, negated", true, true, false, true, 1.0 } }) {
			OpenPBRSurfaceArguments a;
			a.name = c.what;
			a.normal.texture = Slot("n.png");
			a.normal.invertGreen = c.invertGreen;
			a.normal.negate = c.negate;
			a.normal.reconstructZ = c.reconstructZ;
			a.normal.objectSpace = c.objectSpace;
			a.normal.scale = c.scale;
			const MaterialGraph g = BuildOpenPBRSurface(a);
			ReferenceInputs in = Inputs();
			in.sample.values["Nworld"] = Value::Vector3(n.x, n.y, n.z);
			in.sample.values["Tworld"] = Value::Vector3(t.x, t.y, t.z);
			in.sample.values["Bworld"] = Value::Vector3(b.x, b.y, b.z);
			Value model = Value::Identity(BaseType::Matrix44);
			model.f[0] = 2.0;
			model.f[10] = 0.5;
			in.sample.values["matrix.object_to_world"] = model;
			in.texels = [texel](const TextureQuery&) -> std::optional<std::array<double, 4>> { return texel; };
			const ReferenceMaterial m = Evaluate(g, in);

			Vec3 d{ 2.0 * texel[0] - 1.0, 2.0 * texel[1] - 1.0, 2.0 * texel[2] - 1.0 };
			if (c.reconstructZ) {
				d.z = std::sqrt(std::max(1.0 - d.x * d.x - d.y * d.y, 0.0));
			}
			d = Normalized(d);
			if (c.negate) {
				d = d * Splat(-1.0);
			}
			if (c.invertGreen) {
				d.y = -d.y;
			}
			Vec3 expected;
			if (c.objectSpace) {
				expected = Normalized({ d.x * 0.5, d.y * 1.0, d.z * 2.0 }); // the inverse transpose of diag(2, 1, 0.5)
			} else {
				expected = Normalized(t * Splat(d.x * c.scale) + b * Splat(d.y * c.scale) + n * Splat(d.z));
			}
			const Vec3 got = m.closures.at(0).normal;
			char buffer[256];
			std::snprintf(buffer, sizeof(buffer), "normal (%s): (%.9f, %.9f, %.9f), expected (%.9f, %.9f, %.9f)", c.what, got.x, got.y, got.z, expected.x,
				expected.y, expected.z);
			Require(std::abs(got.x - expected.x) < 1e-6 && std::abs(got.y - expected.y) < 1e-6 && std::abs(got.z - expected.z) < 1e-6, buffer);
		}
	}

	void TestOcclusion() {
		OpenPBRSurfaceArguments a;
		a.name = "occlusion";
		a.occlusionTexture = Slot("ao.png");
		a.occlusionTexture.channels[0] = 1;
		a.occlusionStrength = 0.6;
		ReferenceInputs in = Inputs();
		in.texels = [](const TextureQuery&) -> std::optional<std::array<double, 4>> { return std::array<double, 4>{ 0.9, 0.25, 0.5, 1.0 }; };
		const ReferenceMaterial m = Evaluate(BuildOpenPBRSurface(a), in);
		const double expected = 1.0 + 0.6 * (0.25 - 1.0);
		Require(std::abs(m.occlusion - expected) < 1e-12, "occlusion " + std::to_string(m.occlusion) + ", expected " + std::to_string(expected));
	}

	// BasicRenderer's parallax.hlsli ParallaxOcclusionUv in D3D texture space (v down), in double, with no screen gradients (so
	// the step count is the cap): the fixed path the library's march must reproduce. t and b are the frame of the transformed
	// coordinate in D3D orientation (b along +v, down); `toViewer` points from the sample to the camera.
	std::array<double, 2> FixedParallax(const std::function<double(double, double)>& height, std::array<double, 2> uv, Vec3 t, Vec3 b, Vec3 n,
		Vec3 toViewer, double scale, uint32_t maxSteps) {
		const double invmax = 1.0 / std::sqrt(std::max(Dot(t, t), Dot(b, b)));
		const Vec3 ts = Normalized({ Dot(t, toViewer) * invmax, Dot(b, toViewer) * invmax, Dot(n, toViewer) });
		double denominator = ts.z * 0.7 + 0.3;
		denominator = denominator >= 0.0 ? std::max(denominator, 0.15) : std::min(denominator, -0.15);
		const std::array<double, 2> ray{ -ts.x / denominator * scale, -ts.y / denominator * scale };
		const double minStep = 1.0 / static_cast<double>(maxSteps);
		double bound = 1.0, hitBound = 1.0, hitF = 0.0, missBound = 1.0, missF = 0.0;
		uint32_t refine = 1;
		bool bracketed = false;
		const auto secant = [](double a, double fa, double bb, double fb) {
			const double d = fb - fa;
			const double root = std::abs(d) > 1e-5 ? (a * fb - bb * fa) / d : 0.5 * (a + bb);
			return std::clamp(root, std::min(a, bb), std::max(a, bb));
		};
		for (int guard = 0; guard < 1000; ++guard) {
			const double f = bound - height(uv[0] + ray[0] * (bound - 0.5), uv[1] + ray[1] * (bound - 0.5));
			if (!bracketed && f > 0.0) {
				missBound = bound;
				missF = f;
				if (bound <= 0.0) {
					hitBound = 0.0;
					hitF = 0.0;
					break;
				}
				bound = std::max(bound - std::max(minStep, 0.5 * f), 0.0);
				continue;
			}
			if (bracketed) {
				--refine;
			} else if (missF <= 0.0) {
				refine = 0;
			}
			bracketed = true;
			if (f <= 0.0) {
				hitBound = bound;
				hitF = f;
			} else {
				missBound = bound;
				missF = f;
			}
			if (refine == 0) {
				break;
			}
			bound = secant(hitBound, hitF, missBound, missF);
		}
		const double r = secant(hitBound, hitF, missBound, missF) - 0.5;
		return { uv[0] + ray[0] * r, uv[1] + ray[1] * r };
	}

	// Parallax (Materials_Cutover.md stage 4b): the base colour reads its coordinate, so the closure's albedo is the marched
	// coordinate in D3D space. Under a rotating, non-uniform UV transform the march must equal the fixed path's, whose frame is
	// the transformed UVs' cotangent frame. The host's scale and steps inputs fold in; the coverage reads the unmarched alpha.
	void TestParallax() {
		const auto heightAt = [](double u, double v) { return 0.5 + 0.3 * std::sin(6.28318530718 * 1.3 * u) * std::cos(6.28318530718 * 0.7 * v); };
		const Vec3 t0 = Normalized({ 0.9, 0.15, -0.1 });
		const Vec3 n = Normalized(Cross(t0, Normalized({ 0.1, 1.0, 0.2 })));
		const Vec3 b0 = Cross(n, t0) * Splat(1.3); // MaterialX orientation (+v up); longer than t, so the frame's normalisation counts
		double moved = 0.0;
		for (const auto& [x, y, viewSeed] : { std::tuple{ 0.2, 0.3, 0.0 }, std::tuple{ 0.71, 0.88, 1.0 }, std::tuple{ 0.45, 0.12, 2.0 } }) {
			OpenPBRSurfaceArguments a;
			a.name = "parallax probe";
			a.baseColor = { 1.0, 1.0, 1.0 };
			a.vertexColor = false;
			a.baseColorTexture = Slot("probe");
			a.heightTexture = Slot("h.png");
			a.heightScale = 0.06;
			a.parallaxScaleInput = "test.parallax_scale";
			a.parallaxStepsInput = "test.parallax_steps";
			a.uvTransform.m = { 0.8, 0.3, -0.2, 1.1 };
			a.uvTransform.offset = { 0.1, 0.25 };
			a.alphaMode = AlphaMode::Mask;
			a.coverageFromBaseAlpha = true;
			const MaterialGraph g = BuildOpenPBRSurface(a);
			Require(g.outputs.coverage.Valid(), "parallax: the function exports its coverage");
			ReferenceInputs in = Inputs(x, y);
			in.sample.values["Nworld"] = Value::Vector3(n.x, n.y, n.z);
			in.sample.values["Tworld"] = Value::Vector3(t0.x, t0.y, t0.z);
			in.sample.values["Bworld"] = Value::Vector3(b0.x, b0.y, b0.z);
			const Vec3 toViewer = Normalized(n * Splat(0.8) + t0 * Splat(0.4 - 0.3 * viewSeed) + b0 * Splat(0.2 * viewSeed - 0.25));
			in.sample.values[kViewDirectionWorld] = Value::Vector3(-toViewer.x, -toViewer.y, -toViewer.z);
			in.texels = [&](const TextureQuery& q) -> std::optional<std::array<double, 4>> {
				if (q.file.empty()) {
					return std::array<double, 4>{ 1.0, 1.0, 1.0, 1.0 }; // the absent opacity texture
				}
				if (q.file == "h.png") {
					return std::array<double, 4>{ heightAt(q.uv[0], q.uv[1]), 0.0, 0.0, 1.0 };
				}
				return std::array<double, 4>{ q.uv[0], q.uv[1], 0.0, 0.25 + 0.5 * q.uv[0] };
			};
			const ReferenceMaterial m = Evaluate(g, in);

			// The fixed path: the transformed D3D coordinate, the transformed frame (D3D's b is -B), the host's values folded in.
			const auto& M = a.uvTransform.m;
			const std::array<double, 2> uv{ M[0] * x + M[1] * (1.0 - y) + a.uvTransform.offset[0], M[2] * x + M[3] * (1.0 - y) + a.uvTransform.offset[1] };
			const Vec3 bd = b0 * Splat(-1.0);
			const Vec3 t = t0 * Splat(M[0]) + bd * Splat(M[1]);
			const Vec3 b = t0 * Splat(M[2]) + bd * Splat(M[3]);
			const double scale = a.heightScale * 0.8;
			const uint32_t steps = static_cast<uint32_t>(std::max(4.0, std::ceil(16.0 * 0.55)));
			std::array<double, 2> expected = FixedParallax(heightAt, uv, t, b, n, toViewer, scale, steps);
			const auto wrap = [](double x) { return x - std::floor(x); }; // the probe's address mode is periodic
			moved = std::max(moved, std::abs(expected[0] - uv[0]) + std::abs(expected[1] - uv[1]));
			expected = { wrap(expected[0]), wrap(expected[1]) };
			const Vec3 got = m.closures.at(0).parameters.diffuseAlbedo;
			char buffer[256];
			std::snprintf(buffer, sizeof(buffer), "parallax at (%g, %g): (%.7f, %.7f), expected (%.7f, %.7f), unmarched (%.7f, %.7f)", x, y, got.x, got.y,
				expected[0], expected[1], uv[0], uv[1]);
			Require(std::abs(got.x - expected[0]) < 2e-5 && std::abs(got.y - expected[1]) < 2e-5, buffer);
			const double coverage = 0.25 + 0.5 * wrap(uv[0]);
			Require(std::abs(m.coverage - coverage) < 1e-9,
				"parallax: the coverage reads the unmarched alpha (" + std::to_string(m.coverage) + ", expected " + std::to_string(coverage) + ")");
		}
		Require(moved > 1e-3, "parallax does not move the coordinate");
		// No view, no frame or a zero scale: the coordinate is unchanged.
		OpenPBRSurfaceArguments a;
		a.name = "parallax off";
		a.baseColor = { 1.0, 1.0, 1.0 };
		a.vertexColor = false;
		a.baseColorTexture = Slot("probe");
		a.heightTexture = Slot("h.png");
		a.parallaxScaleInput = "test.parallax_scale";
		for (int c = 0; c < 3; ++c) {
			ReferenceInputs in = Inputs(0.3, 0.6);
			if (c == 0) {
				in.sample.values.erase(kViewDirectionWorld);
			} else if (c == 1) {
				in.sample.values["Tworld"] = Value::Vector3(0.0, 0.0, 0.0);
				in.sample.values["Bworld"] = Value::Vector3(0.0, 0.0, 0.0);
			} else {
				in.sample.values["test.parallax_scale"] = Value::Float(0.0);
			}
			in.texels = [](const TextureQuery& q) -> std::optional<std::array<double, 4>> { return std::array<double, 4>{ q.uv[0], q.uv[1], 0.0, 1.0 }; };
			const Vec3 got = Evaluate(BuildOpenPBRSurface(a), in).closures.at(0).parameters.diffuseAlbedo;
			Require(std::abs(got.x - 0.3) < 1e-6 && std::abs(got.y - 0.4) < 1e-6, "parallax off case " + std::to_string(c) + " moved the coordinate");
		}
	}

	// Displacement (Materials_Cutover.md stage 4c) against reyesPatchCommon.hlsli's fixed formula, in D3D texture space:
	// lerp(min, max, saturate(h)), h the height texel's red, read at saturate(uv) for the object atlas (no UV transform) and at the
	// transformed coordinate otherwise. The probe's heights leave [0, 1] so the saturate counts; the atlas samples leave [0, 1]
	// so the clamp counts. The generated program names the role and UV set the displacement stage reads.
	void TestDisplacement() {
		// Periodic, as the reference's default address mode wraps a clamped coordinate of exactly 1 to 0.
		const auto heightAt = [](double u, double v) { return 0.5 + 0.7 * std::sin(6.28318530718 * (u + 0.1)) * std::cos(6.28318530718 * 2.0 * v); };
		const auto wrap = [](double x) { return x - std::floor(x); };
		const auto saturate = [](double x) { return std::clamp(x, 0.0, 1.0); };
		struct Case {
			bool untransformed;
			std::array<double, 4> m;
			std::array<double, 2> offset;
			double lo, hi;
		};
		const Case cases[] = {
			{ true, { 1.0, 0.0, 0.0, 1.0 }, { 0.0, 0.0 }, -0.5, 0.5 },
			{ true, { 0.8, 0.3, -0.2, 1.1 }, { 0.1, 0.25 }, 0.0, 2.0 }, // the material's transform does not reach the atlas
			{ false, { 1.0, 0.0, 0.0, 1.0 }, { 0.0, 0.0 }, -0.25, 0.0 },
			{ false, { 0.8, 0.3, -0.2, 1.1 }, { 0.1, 0.25 }, -0.1, 0.4 },
			{ false, { 1.5, 0.0, 0.0, 2.5 }, { 0.05, 0.1 }, 0.3, -0.3 }, // min above max: lerp, as the fixed path
		};
		uint32_t saturated = 0, clamped = 0;
		for (const Case& c : cases) {
			OpenPBRSurfaceArguments a = Textured();
			a.name = "displacement probe";
			a.heightTexture = Slot("h.dds", ColorSpace::Data, 1);
			a.displacement = true;
			a.displacementMin = c.lo;
			a.displacementMax = c.hi;
			a.heightUntransformed = c.untransformed;
			a.uvTransform.m = c.m;
			a.uvTransform.offset = c.offset;
			const MaterialGraph g = BuildOpenPBRSurface(a);
			Require(g.outputs.displacement.Valid() && !g.outputs.coverage.Valid(), "displacement: the function exports its displacement");
			for (const auto& [x, y] : { std::pair{ 0.2, 0.3 }, std::pair{ 0.71, 0.88 }, std::pair{ 0.45, 0.12 }, std::pair{ -0.15, 0.6 }, std::pair{ 0.9, 1.3 },
					 std::pair{ 1.02, -0.04 } }) {
				ReferenceInputs in = Inputs();
				in.sample.values["uv1"] = Value::Vector2(x, y);
				in.texels = [&](const TextureQuery& q) -> std::optional<std::array<double, 4>> {
					if (q.file == "h.dds") {
						return std::array<double, 4>{ heightAt(q.uv[0], q.uv[1]), 0.9, 0.9, 0.9 };
					}
					return std::array<double, 4>{ 0.5, 0.5, 0.5, 1.0 };
				};
				const ReferenceMaterial m = Evaluate(g, in);
				Require(m.displacement.has_value(), "displacement: the reference has no displacement");
				// The fixed path: D3D texture space is MaterialX's (x, 1 - y).
				std::array<double, 2> uv{ x, 1.0 - y };
				if (c.untransformed) {
					clamped += uv[0] != saturate(uv[0]) || uv[1] != saturate(uv[1]) ? 1u : 0u;
					uv = { saturate(uv[0]), saturate(uv[1]) };
				} else {
					uv = { wrap(c.m[0] * uv[0] + c.m[1] * uv[1] + c.offset[0]), wrap(c.m[2] * uv[0] + c.m[3] * uv[1] + c.offset[1]) }; // periodic probe
				}
				const double h = heightAt(uv[0], uv[1]);
				saturated += h != saturate(h) ? 1u : 0u;
				const double expected = c.lo + (c.hi - c.lo) * saturate(h);
				const double got = m.displacement->f[0];
				char buffer[256];
				std::snprintf(buffer, sizeof(buffer), "displacement at (%g, %g)%s: %.9f, expected %.9f", x, y, c.untransformed ? " untransformed" : "", got, expected);
				Require(std::abs(got - expected) < 1e-9, buffer);
			}
			// The program's metadata: the height role and UV set 1 are what the displacement stage reads.
			const CompileResult r = Compile(g);
			RequireEquivalent(g, r, "displacement probe");
			const GeneratedProgram hlsl = GenerateProgramHlsl(*r.program, Host());
			Require(hlsl.ok, "displacement: no HLSL:\n" + FormatDiagnostics(hlsl.diagnostics));
			Require(hlsl.displacementRoles.size() == 1 && r.instance.bindings.at(hlsl.displacementRoles[0]).file == "h.dds",
				"displacement: the stage reads the height role alone (" + std::to_string(hlsl.displacementRoles.size()) + " roles)");
			Require(hlsl.displacementUvSet == 1u, "displacement: the stage reads UV set 1 (" + std::to_string(hlsl.displacementUvSet) + ")");
			Require(std::find(hlsl.displacementInputs.begin(), hlsl.displacementInputs.end(), "uv1") != hlsl.displacementInputs.end(),
				"displacement: uv1 among the stage's inputs");
			Require(hlsl.source.find("EvaluateDisplacement") != std::string::npos, "displacement: no EvaluateDisplacement");
		}
		Require(saturated > 0 && clamped > 0, "displacement: the probe never left [0, 1] (" + std::to_string(saturated) + ", " + std::to_string(clamped) + ")");
		// Without the flag the height is parallax, and nothing is displaced.
		OpenPBRSurfaceArguments a = Textured();
		a.heightTexture = Slot("h.dds");
		const MaterialGraph g = BuildOpenPBRSurface(a);
		Require(!g.outputs.displacement.Valid(), "parallax has no displacement output");
		const GeneratedProgram hlsl = GenerateProgramHlsl(*Compile(g).program, Host());
		Require(hlsl.displacementRoles.empty() && hlsl.displacementUvSet == kInvalid, "parallax: no displacement metadata");
	}

	// cellnoise3d's float32 twin (the same source as the HLSL), as the reference evaluates it.
	double Cellnoise3(double x, double y, double z) {
		static const ImportedFunction* f = FindImportedFunction("ND_cellnoise3d_float");
		Require(f != nullptr, "no cellnoise3d twin");
		std::array<uint32_t, 16> in{};
		std::array<uint32_t, 16> out{};
		const float p[3] = { static_cast<float>(x), static_cast<float>(y), static_cast<float>(z) };
		std::memcpy(in.data(), p, sizeof(p));
		Require(EvaluateImported(ImportedFunctionIndex(*f), std::span(in).first(f->inWords), std::span(out).first(f->outWords)), "cellnoise3d");
		float r;
		std::memcpy(&r, out.data(), sizeof(r));
		return r;
	}

	using Texel = std::array<double, 4>;
	using TexelAt = std::function<Texel(double u, double v)>; // at D3D texture coordinates

	// ObjectSurfaceBuildStochasticContext + ObjectSurfaceSampleStochastic4NoFeedback, with ObjectSurfaceHash22 replaced by
	// (cellnoise3d(cell, 0), cellnoise3d(cell, 1)) - 0.5 and the cells laid in MaterialX space t = (u, -v) (D3D (u, v)).
	Texel Stochastic(const TexelAt& texel, double tx, double ty) {
		const auto frac = [](double x) { return x - std::floor(x); };
		const double fx = frac(tx), fy = frac(ty);
		std::array<double, 3> w{ std::clamp(1.0 - fx - fy, 0.0, 1.0), std::clamp(fx, 0.0, 1.0), std::clamp(fy, 0.0, 1.0) };
		const double sum = (std::max)(w[0] + w[1] + w[2], 1e-5);
		const std::array<std::pair<double, double>, 3> e{ std::pair{ 0.0, 0.0 }, std::pair{ 1.0, 0.0 }, std::pair{ 0.0, 1.0 } };
		Texel r{};
		for (size_t k = 0; k < 3; ++k) {
			const double cx = tx + e[k].first, cy = ty + e[k].second;
			const double u = frac(tx + (Cellnoise3(cx, cy, 0.0) - 0.5));
			const double v = frac(ty + (Cellnoise3(cx, cy, 1.0) - 0.5));
			const Texel t = texel(u, 1.0 - v);
			for (size_t c = 0; c < 4; ++c) {
				r[c] += t[c] * (w[k] / sum);
			}
		}
		return r;
	}

	// ObjectSurfaceTriplanarWeights.
	std::array<double, 3> PlaneWeights(Vec3 n) {
		n = n * Splat(1.0 / std::sqrt(Dot(n, n)));
		std::array<double, 3> w{ std::pow(std::abs(n.x), 4.0), std::pow(std::abs(n.y), 4.0), std::pow(std::abs(n.z), 4.0) };
		const double sum = (std::max)(w[0] + w[1] + w[2], 1e-5);
		for (double& x : w) {
			x /= sum;
		}
		return w;
	}

	// ObjectSurfaceProjection's D3D (yz, zx, xy) times density, in MaterialX space.
	std::array<std::pair<double, double>, 3> PlaneCoordinates(Vec3 p, double d) {
		return { std::pair{ p.y * d, -(p.z * d) }, std::pair{ p.z * d, -(p.x * d) }, std::pair{ p.x * d, -(p.y * d) } };
	}

	// Object triplanar (stage 4d): the base colour and the tangent-space normal of br_openpbr_surface with objectTriplanar
	// against ObjectSurfaceSampleTriplanar4 and ObjectSurfaceSampleTriplanarNormalWSFromTexture written out here.
	void TestTriplanar() {
		const TexelAt albedo = [](double u, double v) {
			return Texel{ 0.2 + 0.6 * u, 0.1 + 0.8 * v * v, 0.5 + 0.4 * std::sin(6.0 * u * v), 1.0 };
		};
		const TexelAt normalMap = [](double u, double v) {
			return Texel{ 0.5 + 0.35 * std::sin(6.28318530718 * u), 0.5 + 0.3 * std::cos(6.28318530718 * v), 0.75 + 0.2 * u * v, 1.0 };
		};
		struct Case {
			const char* what;
			bool invertGreen, negate, reconstructZ;
			double density;
		};
		const Vec3 positions[] = { { 0.37, -1.21, 2.05 }, { 3.4, 0.25, -0.6 }, { -2.2, 4.7, 1.3 }, { 0.0, 0.0, 0.0 }, { 10.5, -7.25, 0.125 } };
		const Vec3 normals[] = { { 0.3, -0.5, 0.81 }, { 0.0, 0.0, -1.0 }, { 1.0, 0.0, 0.0 }, { -0.6, 0.7, 0.2 }, { 0.2, -0.95, 0.1 } };
		uint32_t skipped = 0;
		for (const Case& c : { Case{ "plain", false, false, false, 0.5 }, Case{ "inverted green, negated", true, true, false, 1.7 },
				 Case{ "two channels", false, false, true, 0.25 } }) {
			OpenPBRSurfaceArguments a;
			a.name = std::string("triplanar ") + c.what;
			a.baseColor = { 1.0, 1.0, 1.0 };
			a.vertexColor = false;
			a.baseColorTexture = Slot("albedo.png");
			a.normal.texture = Slot("n.png");
			a.normal.invertGreen = c.invertGreen;
			a.normal.negate = c.negate;
			a.normal.reconstructZ = c.reconstructZ;
			a.objectTriplanar = true;
			a.objectTexelDensity = c.density;
			a.uvTransform.m = { 3.0, 0.5, -0.2, 2.0 }; // ignored under triplanar, as the fixed path ignores it
			const MaterialGraph g = BuildOpenPBRSurface(a);
			for (const Vec3& p : positions) {
				for (const Vec3& nOS : normals) {
					ReferenceInputs in = Inputs();
					in.sample.values["Pobject"] = Value::Vector3(p.x, p.y, p.z);
					in.sample.values["Nobject"] = Value::Vector3(nOS.x, nOS.y, nOS.z);
					Value model = Value::Identity(BaseType::Matrix44);
					model.f[0] = 2.0;
					model.f[10] = 0.5;
					in.sample.values["matrix.object_to_world"] = model;
					in.texels = [&](const TextureQuery& q) -> std::optional<Texel> {
						return q.file == "n.png" ? normalMap(q.uv[0], q.uv[1]) : albedo(q.uv[0], q.uv[1]);
					};
					const ReferenceMaterial m = Evaluate(g, in);

					const std::array<double, 3> w = PlaneWeights(nOS);
					const auto planes = PlaneCoordinates(p, c.density);
					Vec3 colour{ 0.0, 0.0, 0.0 };
					Vec3 blended{ 0.0, 0.0, 0.0 };
					for (size_t k = 0; k < 3; ++k) {
						skipped += w[k] == 0.0 ? 1u : 0u;
						const Texel t = Stochastic(albedo, planes[k].first, planes[k].second);
						colour = colour + Vec3{ t[0], t[1], t[2] } * Splat(w[k]);
						// DecodeMaterialNormalSample: *2 - 1 (or z rebuilt), normalised, negated, green inverted.
						const Texel nt = Stochastic(normalMap, planes[k].first, planes[k].second);
						Vec3 d{ 2.0 * nt[0] - 1.0, 2.0 * nt[1] - 1.0, 2.0 * nt[2] - 1.0 };
						if (c.reconstructZ) {
							d.z = std::sqrt(std::clamp(1.0 - d.x * d.x - d.y * d.y, 0.0, 1.0));
						}
						d = Normalized(d);
						if (c.negate) {
							d = d * Splat(-1.0);
						}
						if (c.invertGreen) {
							d.y = -d.y;
						}
						// ObjectSurfaceProjectionNormalOS.
						Vec3 o;
						if (k == 0) {
							o = { (nOS.x < 0.0 ? -1.0 : 1.0) * d.z, d.x, d.y };
						} else if (k == 1) {
							o = { d.y, (nOS.y < 0.0 ? -1.0 : 1.0) * d.z, d.x };
						} else {
							o = { d.x, d.y, (nOS.z < 0.0 ? -1.0 : 1.0) * d.z };
						}
						blended = blended + Normalized(o) * Splat(w[k]);
					}
					blended = Normalized(blended);
					const Vec3 expectedNormal = Normalized({ blended.x * 0.5, blended.y * 1.0, blended.z * 2.0 }); // inverse transpose of diag(2, 1, 0.5)
					const Vec3 gotColour = m.closures.at(0).parameters.diffuseAlbedo;
					const Vec3 gotNormal = m.closures.at(0).normal;
					char buffer[512];
					std::snprintf(buffer, sizeof(buffer),
						"triplanar (%s) at P (%g, %g, %g), N (%g, %g, %g): colour (%.9f, %.9f, %.9f) expected (%.9f, %.9f, %.9f); normal (%.9f, %.9f, "
						"%.9f) expected (%.9f, %.9f, %.9f)",
						c.what, p.x, p.y, p.z, nOS.x, nOS.y, nOS.z, gotColour.x, gotColour.y, gotColour.z, colour.x, colour.y, colour.z, gotNormal.x,
						gotNormal.y, gotNormal.z, expectedNormal.x, expectedNormal.y, expectedNormal.z);
					const auto near = [](Vec3 x, Vec3 y) { return std::abs(x.x - y.x) < 1e-9 && std::abs(x.y - y.y) < 1e-9 && std::abs(x.z - y.z) < 1e-9; };
					Require(near(gotColour, colour) && near(gotNormal, expectedNormal), buffer);
				}
			}
			// The program: equivalent at f64 and binary32, lazy taps, one triplanar footprint on Pobject at log2(density).
			const CompileResult r = Compile(g);
			RequireEquivalent(g, r, a.name);
			const GeneratedProgram hlsl = GenerateProgramHlsl(*r.program, Host());
			Require(hlsl.ok, "triplanar: no HLSL:\n" + FormatDiagnostics(hlsl.diagnostics));
			// Fused branches: the two files share each plane's and each tap's branch, so 3 planes of 3 taps make 12, and no
			// condition is tested twice.
			std::vector<std::string> conditions;
			for (size_t at = hlsl.source.find("[branch] if"); at != std::string::npos; at = hlsl.source.find("[branch] if", at + 1)) {
				conditions.push_back(hlsl.source.substr(at, hlsl.source.find('\n', at) - at));
			}
			Require(conditions.size() == 12, "triplanar: one branch per plane and per tap for both files (" + std::to_string(conditions.size()) + ")");
			std::sort(conditions.begin(), conditions.end());
			Require(std::adjacent_find(conditions.begin(), conditions.end()) == conditions.end(), "triplanar: a condition is tested twice");
			const FeedbackPlan& plan = hlsl.feedback;
			Require(plan.bases.size() == 1 && plan.bases[0].declaration == "Pobject", "triplanar: one footprint base, Pobject");
			const std::vector<float> offsets = FeedbackOffsets(*r.program, r.instance, plan);
			uint32_t sampled = 0;
			for (uint32_t role = 0; role < plan.roles.size(); ++role) {
				const RoleFeedback& f = plan.roles[role];
				if (f.reason == "not sampled") continue;
				++sampled;
				Require(f.base == 0 && f.offsetKnown, "triplanar role " + std::to_string(role) + " has no base or offset: " + f.reason);
				Require(std::abs(offsets[role] - std::log2(c.density)) < 1e-4,
					"triplanar role " + std::to_string(role) + " offset " + std::to_string(offsets[role]) + ", expected log2 density");
			}
			Require(sampled == 2, "triplanar: two roles sampled (" + std::to_string(sampled) + ")");
		}
		Require(skipped > 0, "triplanar: no plane had weight 0");
	}

	struct TestCase {
		const char* name;
		void (*run)();
	};

} // namespace

namespace {

	// --- glTF through the library (OP9.5) ---

	// One KHR_texture_transform on every present slot: one coordinate group, as a material with a single transform.
	void ShareTransform(GltfMaterialArguments& g) {
		GltfTextureTransform t;
		t.scale = { 0.8, 1.2 };
		t.rotation = 0.3;
		t.offset = { 0.25, -0.1 };
		for (TextureSlot* slot : GltfTextureSlots(g))
			if (slot->Present()) slot->transform = t;
	}

	GltfMaterialArguments GltfTextured() {
		GltfMaterialArguments g;
		g.name = "gltf textured";
		g.baseColorFactor = { 0.9, 0.7, 0.5, 0.8 };
		g.baseColorTexture = Slot("albedo.png", ColorSpace::SrgbRec709);
		g.metallicFactor = 0.6;
		g.metallicTexture = Slot("mr.png");
		g.metallicTexture.channels[0] = 2;
		g.roughnessFactor = 0.45;
		g.roughnessTexture = Slot("mr.png");
		g.roughnessTexture.channels[0] = 1;
		g.emissiveFactor = { 0.2, 0.1, 0.05 };
		g.emissiveTexture = Slot("glow.png", ColorSpace::SrgbRec709);
		g.emissiveStrength = 3.0;
		g.normal.texture = Slot("normal.png");
		g.normal.scale = 0.7;
		g.occlusionTexture = Slot("ao.png");
		g.occlusionStrength = 0.6;
		g.ior = 1.8;
		g.specularFactor = 0.7;
		g.specularColorFactor = { 1.4, 0.9, 0.6 };
		ShareTransform(g);
		return g;
	}

	std::vector<std::pair<std::string, GltfMaterialArguments>> GltfVariants() {
		std::vector<std::pair<std::string, GltfMaterialArguments>> v;
		GltfMaterialArguments plain;
		plain.name = "gltf plain";
		plain.baseColorFactor = { 0.5, 0.6, 0.7, 1.0 };
		plain.metallicFactor = 0.0;
		plain.roughnessFactor = 0.3;
		v.emplace_back("plain", plain);
		v.emplace_back("textured", GltfTextured());
		GltfMaterialArguments coat = GltfTextured();
		coat.clearcoat = true;
		coat.clearcoatFactor = 0.8;
		coat.clearcoatTexture = Slot("cc.png");
		coat.clearcoatRoughnessFactor = 0.2;
		coat.clearcoatRoughnessTexture = Slot("ccr.png");
		coat.clearcoatRoughnessTexture.channels[0] = 1;
		v.emplace_back("clearcoat", coat);
		GltfMaterialArguments sheen = GltfTextured();
		sheen.sheen = true;
		sheen.sheenColorFactor = { 0.9, 0.3, 0.2 };
		sheen.sheenColorTexture = Slot("sheen.png", ColorSpace::SrgbRec709);
		sheen.sheenRoughnessFactor = 0.6;
		sheen.sheenRoughnessTexture = Slot("sheenr.png");
		sheen.sheenRoughnessTexture.channels[0] = 3;
		v.emplace_back("sheen", sheen);
		GltfMaterialArguments both = coat;
		both.sheen = true;
		both.sheenColorFactor = { 0.4, 0.5, 0.6 };
		both.sheenRoughnessFactor = 0.3;
		v.emplace_back("clearcoat and sheen", both);
		GltfMaterialArguments mask = GltfTextured();
		mask.alphaMode = AlphaMode::Mask;
		mask.alphaCutoff = 0.4;
		mask.twoSided = true;
		v.emplace_back("mask", mask);
		GltfMaterialArguments blend = sheen;
		blend.alphaMode = AlphaMode::Blend;
		v.emplace_back("blend", blend);
		GltfMaterialArguments unlit = GltfTextured();
		unlit.unlit = true;
		unlit.vertexColor = false; // br_openpbr_surface's emission takes no vertex colour; glTF's unlit colour does
		unlit.alphaMode = AlphaMode::Blend;
		v.emplace_back("unlit", unlit);
		GltfMaterialArguments glint = GltfTextured();
		glint.glint = true;
		glint.glintDensity = 2.0e5;
		v.emplace_back("glint", glint);
		for (auto& [what, g] : v)
			if (what != "plain") ShareTransform(g);
		return v;
	}

	// The row traits (MaterialRow.h; CS1b): what a host's row states agrees with the program the graph compiles to: its alpha
	// mode and sides, every texture the program binds among the graph's images (the streaming set), each image once per colour
	// space, and the micromap rule (a mask not of programmable coverage).
	void TestRowTraits() {
		CompileOptions options = Options();
		options.families.push_back(GltfMaterialFamily());
		for (const auto& [what, g] : GltfVariants()) {
			const MaterialGraph graph = BuildGltfMaterial(g);
			const MaterialRowTraits traits = DeriveMaterialRowTraits(graph);
			const CompileResult r = CompileMaterial(graph, Host(), options);
			Require(r.Ok() && !HasErrors(r.diagnostics), what + ": does not compile");
			Require(traits.alphaMode == r.program->alphaMode && traits.alphaMode == g.alphaMode, what + ": the row's alpha mode is not the program's");
			Require(traits.twoSided == r.program->twoSided && traits.twoSided == g.twoSided, what + ": the row's sides are not the program's");
			Require(!traits.displacement, what + ": a glTF material does not displace");
			for (const RoleBinding& binding : r.instance.bindings) {
				Require(std::any_of(traits.images.begin(), traits.images.end(), [&](const MaterialRowImage& i) { return i.file == binding.file; }),
					what + ": the program binds " + binding.file + ", which is not among the row's images");
			}
			for (size_t i = 0; i < traits.images.size(); ++i)
				for (size_t j = i + 1; j < traits.images.size(); ++j)
					Require(!(traits.images[i] == traits.images[j]), what + ": an image is listed twice: " + traits.images[i].file);
			if (g.baseColorTexture.Present()) {
				Require(std::any_of(traits.images.begin(), traits.images.end(), [&](const MaterialRowImage& i) { return i.file == g.baseColorTexture.file; }),
					what + ": the base colour image is not listed");
			}
			const CoverageRow row = DeriveCoverageRow(*r.program, r.instance, Host());
			const bool eligible = g.alphaMode == AlphaMode::Mask && r.program->coverage.cls != CoverageClass::Programmable;
			Require(CoverageRowMicromapEligible(*r.program, row) == eligible, what + ": the micromap rule");
		}
		// A blended graph is no micromap candidate, whatever its row.
		GltfMaterialArguments blend = GltfTextured();
		blend.alphaMode = AlphaMode::Blend;
		const CompileResult b = Compile(BuildGltfMaterial(blend));
		Require(!CoverageRowMicromapEligible(*b.program, DeriveCoverageRow(*b.program, b.instance, Host())), "blend: no micromaps");
	}

	// Each glTF variant builds, compiles, evaluates as its source and generates HLSL in br_gltf_material's family; and the brlib
	// functions it calls (written in MaterialX) give the closures, coverage and occlusion of br_openpbr_surface built from the
	// same material (GltfProxyArguments, whose F0 and emission are stated in C++ from the glTF formulas) at the fixture's values.
	void TestGltf() {
		CompileOptions options = Options();
		options.families.push_back(GltfMaterialFamily());
		for (const auto& [what, g] : GltfVariants()) {
			const MaterialGraph graph = BuildGltfMaterial(g);
			const CompileResult r = CompileMaterial(graph, Host(), options);
			Require(r.Ok() && !HasErrors(r.diagnostics), what + ": does not compile:\n" + FormatDiagnostics(r.diagnostics) + DumpMaterialGraph(graph));
			RequireEquivalent(graph, r, "gltf " + what);
			Require(r.program->family.valid, what + ": not in br_gltf_material's family");
			Require(GenerateProgramHlsl(*r.program, Host()).ok, what + ": no HLSL");
			const MaterialGraph proxy = BuildOpenPBRSurface(GltfProxyArguments(g));
			for (const auto& [u, v] : { std::pair{ 0.31, 0.72 }, std::pair{ 0.83, 0.17 } }) {
				const ReferenceMaterial a = Evaluate(graph, Inputs(u, v));
				const ReferenceMaterial b = Evaluate(proxy, Inputs(u, v));
				Require(a.form.closures.size() == b.form.closures.size(),
					what + ": " + std::to_string(a.form.closures.size()) + " closures, br_openpbr_surface has " + std::to_string(b.form.closures.size()));
				const auto near = [](double x, double y) { return std::abs(x - y) <= 1e-9 * (1.0 + std::abs(y)); };
				const auto near3 = [&](const Vec3& x, const Vec3& y) { return near(x.x, y.x) && near(x.y, y.y) && near(x.z, y.z); };
				for (size_t i = 0; i < a.form.closures.size(); ++i) {
					const SlabParameters& p = a.form.closures[i].parameters;
					const SlabParameters& q = b.form.closures[i].parameters;
					const std::string at = what + " closure " + std::to_string(i) + ": ";
					Require(p.kind == q.kind && p.hasMedium == q.hasMedium, at + "kind or medium");
					// A sheen's fuzz is weighted by max(colour) with its colour over that: per texel in the graph, by the factor in
					// the proxy, so with a sheen colour texture only their product, the sheen's colour, agrees.
					const bool texelWeight = p.kind == ClosureKind::Fuzz && !g.sheenColorTexture.file.empty();
					const double wa = a.form.closures[i].weight, wb = b.form.closures[i].weight;
					Require(texelWeight ? near3(p.diffuseAlbedo * wa, q.diffuseAlbedo * wb) : near3(p.diffuseAlbedo, q.diffuseAlbedo), at + "albedo");
					Require(near3(p.f0, q.f0) && near3(p.f90, q.f90), at + "F0 or F90");
					Require(near(p.roughness, q.roughness) && near(p.diffuseRoughness, q.diffuseRoughness), at + "roughness");
					Require(near3(p.emission, q.emission) && near3(p.mediumTransmittance, q.mediumTransmittance), at + "emission or medium");
					Require(texelWeight || near(wa, wb), at + "weight");
				}
				Require(near(a.coverage, b.coverage) && near(a.occlusion, b.occlusion), what + ": coverage or occlusion");
				Require(a.alphaMode == b.alphaMode && a.twoSided == b.twoSided, what + ": alpha mode or two-sidedness");
			}
			std::printf("  %-22s closures %u, slots %zu, roles %zu, coverage class %s\n", what.c_str(), r.program->surface.closures,
				r.instance.values.size(), r.program->roles.size(), CoverageClassName(r.program->coverage.cls));
		}
		// Absent optional textures coalesce onto the textured member; a value edit shares its program.
		// Distinct files: one file read through two slots shares a role, which is structure (as TestFamily says).
		GltfMaterialArguments full = GltfTextured();
		full.metallicTexture.file = "metal.png";
		GltfMaterialArguments bare = full;
		bare.baseColorTexture = bare.metallicTexture = bare.roughnessTexture = bare.emissiveTexture = {};
		const CompileResult rf = CompileMaterial(BuildGltfMaterial(full), Host(), options);
		const CompileResult rb = CompileMaterial(BuildGltfMaterial(bare), Host(), options);
		Require(rb.program->family.id == rf.program->family.id && rb.program->family.maximal == rf.program->hash, "glTF members coalesce");
		GltfMaterialArguments edited = full;
		edited.baseColorFactor = { 0.1, 0.2, 0.3, 1.0 };
		edited.ior = 1.33;
		edited.emissiveStrength = 9.0;
		Require(CompileMaterial(BuildGltfMaterial(edited), Host(), options).program->hash == rf.program->hash, "a glTF value edit changes the program");
	}

	// KHR_materials_iridescence and KHR_materials_anisotropy (OP9.5b) without the module's kinds: br_gltf_material leaves them
	// out, so the program is the base material's.
	void TestGltfExtensionsUnregistered() {
		Require(!GltfIridescenceAvailable() && !GltfAnisotropyAvailable(), "the glTF extension kinds are registered too early");
		CompileOptions options = Options();
		options.families.push_back(GltfMaterialFamily());
		GltfMaterialArguments with = GltfTextured();
		with.iridescence = with.anisotropy = true;
		with.iridescenceFactor = 0.7;
		with.anisotropyStrength = 0.6;
		const CompileResult a = CompileMaterial(BuildGltfMaterial(with), Host(), options);
		const CompileResult b = CompileMaterial(BuildGltfMaterial(GltfTextured()), Host(), options);
		Require(a.Ok() && b.Ok() && a.program->hash == b.program->hash, "unregistered glTF extensions change the program");
	}

	// KHR_materials_diffuse_transmission (OP10.5) with DIFFUSE_TRANSMISSION registered: builds, compiles, evaluates as its source and
	// generates HLSL, textured or not; the base closure carries the extension at the material's weight.
	void TestGltfDiffuseTransmission() {
		Require(DiffuseTransmissionAvailable(), "the diffuse transmission kind is not registered");
		CompileOptions options = Options();
		options.families.push_back(GltfMaterialFamily());
		GltfMaterialArguments g = GltfTextured();
		g.name = "gltf diffuse transmission";
		g.diffuseTransmission = true;
		g.diffuseTransmissionFactor = 0.6;
		g.diffuseTransmissionColorFactor = { 0.5, 0.8, 0.25 };
		GltfMaterialArguments textured = g;
		textured.name = "gltf diffuse transmission textured";
		textured.diffuseTransmissionTexture = Slot("dt.png");
		textured.diffuseTransmissionTexture.channels[0] = 3;
		textured.diffuseTransmissionColorTexture = Slot("dt_color.png");
		for (const GltfMaterialArguments* m : { &g, &textured }) {
			const MaterialGraph graph = BuildGltfMaterial(*m);
			const CompileResult r = CompileMaterial(graph, Host(), options);
			Require(r.Ok() && !HasErrors(r.diagnostics), m->name + ": does not compile:\n" + FormatDiagnostics(r.diagnostics) + DumpMaterialGraph(graph));
			RequireEquivalent(graph, r, m->name);
			Require(GenerateProgramHlsl(*r.program, Host()).ok, m->name + ": no HLSL");
		}
		const ReferenceMaterial e = Evaluate(BuildGltfMaterial(g), Inputs());
		Require(!e.closures.empty() && e.closures[0].extensions.size() == 1 && uint32_t(e.closures[0].extensions[0].kind) == kDiffuseTransmissionExtensionId,
			"the base closure does not carry the diffuse transmission");
		const SurfaceInterior m = ScaledInterior(e.closures[0].extensions[0]);
		Require(m.thinWalled && std::abs(m.diffuseTransmissionWeight - 0.6) < 1e-4, "the diffuse transmission's weight");
	}

	// BR_materials_subsurface (OP10.6) with SUBSURFACE registered: builds, compiles, evaluates as its source and generates HLSL; the
	// base closure carries the extension with the material's weight (times 1 - metallic), its A and mean free path back from the
	// converted coefficients.
	void TestGltfSubsurface() {
		Require(SubsurfaceAvailable(), "the subsurface kind is not registered");
		CompileOptions options = Options();
		options.families.push_back(GltfMaterialFamily());
		GltfMaterialArguments g = GltfTextured();
		g.name = "gltf subsurface";
		g.subsurface = true;
		g.subsurfaceWeight = 0.75;
		g.subsurfaceColor = { 0.9, 0.5, 0.3 };
		g.subsurfaceRadius = { 0.01, 0.005, 0.002 };
		g.subsurfaceAnisotropy = 0.3;
		const MaterialGraph graph = BuildGltfMaterial(g);
		const CompileResult r = CompileMaterial(graph, Host(), options);
		Require(r.Ok() && !HasErrors(r.diagnostics), g.name + ": does not compile:\n" + FormatDiagnostics(r.diagnostics) + DumpMaterialGraph(graph));
		RequireEquivalent(graph, r, g.name);
		Require(GenerateProgramHlsl(*r.program, Host()).ok, g.name + ": no HLSL");
		const ReferenceMaterial e = Evaluate(graph, Inputs());
		Require(!e.closures.empty() && e.closures[0].extensions.size() == 1 && uint32_t(e.closures[0].extensions[0].kind) == kSubsurfaceExtensionId,
			"the base closure does not carry the subsurface");
		const SurfaceInterior m = ScaledInterior(e.closures[0].extensions[0]);
		Require(m.subsurfaceWeight > 0.0 && m.subsurfaceWeight <= 0.75 + 1.0e-3 && !m.thinWalled, "the subsurface's weight");
		for (int c = 0; c < 3; ++c) {
			Require(std::abs(m.subsurfaceAlbedo[c] - g.subsurfaceColor[c]) < 5.0e-3, "the subsurface's albedo back from its coefficients");
			Require(std::abs(1.0 / (m.sigmaA[c] + m.sigmaS[c]) - g.subsurfaceRadius[c]) < 5.0e-3 * g.subsurfaceRadius[c], "the subsurface's mean free path");
		}
	}

	// D161: br_openpbr_surface lowers OpenPBR's optical inputs (the description path's, from USD) as the open_pbr_surface mapping
	// does: each case builds, compiles, evaluates as its source and generates HLSL, and the base closure carries the extensions
	// the case names; a registered kind's base takes none.
	void TestOpenPBROptical() {
		Require(SubsurfaceAvailable() && DiffuseTransmissionAvailable() && SpecularTransmissionAvailable() && InteriorAvailable() &&
					GltfIridescenceAvailable() && GltfAnisotropyAvailable(),
			"the optical extension kinds are not registered");
		const auto check = [&](OpenPBRSurfaceArguments a, std::vector<uint32_t> kinds) {
			const MaterialGraph graph = BuildOpenPBRSurface(a);
			const CompileResult r = CompileMaterial(graph, Host(), Options());
			Require(r.Ok() && !HasErrors(r.diagnostics), a.name + ": does not compile:\n" + FormatDiagnostics(r.diagnostics) + DumpMaterialGraph(graph));
			RequireEquivalent(graph, r, a.name);
			Require(GenerateProgramHlsl(*r.program, Host()).ok, a.name + ": no HLSL");
			const ReferenceMaterial e = Evaluate(graph, Inputs());
			Require(!e.closures.empty(), a.name + ": no closure");
			std::vector<uint32_t> found;
			for (const auto& x : e.closures[0].extensions) found.push_back(uint32_t(x.kind));
			std::sort(found.begin(), found.end());
			std::sort(kinds.begin(), kinds.end());
			std::string list;
			for (uint32_t k : found) list += " " + std::to_string(k);
			Require(found == kinds, a.name + ": the base closure's extensions are not the case's (found" + list + ")");
		};
		OpenPBRSurfaceArguments glass = Textured();
		glass.name = "openpbr thick transmission";
		glass.transmission = true;
		glass.transmissionWeight = 1.0;
		glass.transmissionDispersion = 0.5;
		glass.transmissionVolume = true;
		glass.transmissionAbsorption = { 0.5, 1.0, 2.0 };
		glass.transmissionScattering = { 0.1, 0.1, 0.1 };
		check(glass, { kSpecularTransmissionExtensionId, kInteriorExtensionId });
		// D168: what rays let through it, from the reference at a neutral sample: thick, its absorption, a face's tinted share under (1 - F0).
		const MaterialRayThrough through = DeriveRayThrough(BuildOpenPBRSurface(glass), Host());
		Require(through.transmits && through.evaluated && through.thick, "openpbr thick transmission: rays see no thick transmission");
		Require(through.sigmaA.x > 0.0 && through.sigmaA.y > through.sigmaA.x && through.sigmaA.z > through.sigmaA.y,
			"openpbr thick transmission: the rays' absorption is not the volume's");
		for (double c : { through.transmission.x, through.transmission.y, through.transmission.z })
			Require(c > 0.0 && c <= 0.96 + 1.0e-6, "openpbr thick transmission: a face lets through " + std::to_string(c));
		OpenPBRSurfaceArguments brushed = Textured();
		brushed.name = "openpbr anisotropy and thin film";
		brushed.anisotropy = true;
		brushed.specularRoughnessAnisotropy = 0.5;
		brushed.anisotropyRotationCosSin = { 0.6, 0.8 };
		brushed.thinFilm = true;
		brushed.thinFilmWeight = 0.7;
		brushed.thinFilmThicknessNm = 400.0;
		check(brushed, { kAnisotropyExtensionId, kThinFilmExtensionId });
		OpenPBRSurfaceArguments leaf = Textured();
		leaf.name = "openpbr thin subsurface";
		leaf.thinWalled = true;
		leaf.subsurface = true;
		leaf.subsurfaceWeight = 0.6;
		leaf.subsurfaceAnisotropy = 0.2;
		check(leaf, { kDiffuseTransmissionExtensionId });
		Require(!DeriveRayThrough(BuildOpenPBRSurface(leaf), Host()).transmits, "openpbr thin subsurface: rays see a specular transmission");
		// OP11.4b (a host's soft lighting and masks): the thin subsurface's colour from the base and a texture; specular weight maps
		// (a scalar texture and the normal map's alpha) over the dielectric's F0.
		OpenPBRSurfaceArguments soft = leaf;
		soft.name = "openpbr soft-lit leaf";
		soft.subsurfaceColor = { 1.0, 1.0, 1.0 };
		soft.subsurfaceColorFromBase = true;
		soft.subsurfaceColorTexture = Slot("softlight.png", ColorSpace::SrgbRec709);
		soft.specularWeightTexture = Slot("envmask.png");
		soft.specularWeightFromNormalAlpha = true;
		check(soft, { kDiffuseTransmissionExtensionId });
		const std::string softGraph = SerializeMaterialGraph(BuildOpenPBRSurface(soft));
		Require(softGraph.find("subsurface_color_file") != std::string::npos && softGraph.find("specular_weight_file") != std::string::npos,
			"openpbr soft-lit leaf: the maps are read");
		OpenPBRSurfaceArguments plain = Textured();
		plain.specularWeightFromNormalAlpha = true;
		plain.normal = {};
		Require(SerializeMaterialGraph(BuildOpenPBRSurface(plain)) == SerializeMaterialGraph(BuildOpenPBRSurface([] {
			OpenPBRSurfaceArguments t = Textured();
			t.normal = {};
			return t;
		}())),
			"no normal map: the normal-alpha mask adds nothing");
		OpenPBRSurfaceArguments skin = Textured();
		skin.name = "openpbr volumetric subsurface";
		skin.subsurface = true;
		skin.subsurfaceWeight = 0.8;
		skin.subsurfaceRadius = { 0.01, 0.005, 0.002 };
		skin.transmission = true; // stays thin under the volumetric subsurface (W232): no INTERIOR
		skin.transmissionWeight = 0.3;
		check(skin, { kSubsurfaceExtensionId, kSpecularTransmissionExtensionId });
		// OP11.5a (a host's skin): the volumetric subsurface's colour from the base and a map; and an inner layer under the base
		// (multilayer parallax) under a coat.
		OpenPBRSurfaceArguments mapped = skin;
		mapped.name = "openpbr volumetric subsurface, mapped colour";
		mapped.transmission = false;
		mapped.subsurfaceColor = { 1.0, 1.0, 1.0 };
		mapped.subsurfaceColorFromBase = true;
		mapped.subsurfaceColorTexture = Slot("skin_sk.png", ColorSpace::SrgbRec709);
		check(mapped, { kSubsurfaceExtensionId });
		Require(SerializeMaterialGraph(BuildOpenPBRSurface(mapped)).find("subsurface_color_file") != std::string::npos,
			"openpbr volumetric subsurface, mapped colour: the map is read");
		OpenPBRSurfaceArguments ice = Textured();
		ice.name = "openpbr inner layer under a coat";
		ice.innerLayerTexture = Slot("inner.png", ColorSpace::SrgbRec709);
		ice.innerLayerScale = { 2.0, 3.0 };
		ice.innerLayerDepth = 0.02;
		ice.innerLayerRefraction = 0.5;
		ice.coat = true;
		ice.coatWeight = 1.0;
		ice.coatRoughness = 0.1;
		ice.coatIor = 1.31;
		check(ice, {});
		const std::string iceGraph = SerializeMaterialGraph(BuildOpenPBRSurface(ice));
		Require(iceGraph.find("inner_layer_file") != std::string::npos && iceGraph.find("inner_layer_depth") != std::string::npos,
			"openpbr inner layer: the inner layer is read at its depth");
		OpenPBRSurfaceArguments noBase = ice;
		noBase.baseColorTexture = {};
		OpenPBRSurfaceArguments noInner = noBase;
		noInner.innerLayerTexture = {};
		Require(SerializeMaterialGraph(BuildOpenPBRSurface(noBase)) == SerializeMaterialGraph(BuildOpenPBRSurface(noInner)),
			"openpbr inner layer: no base colour texture, no inner layer");
	}

	// With THIN_FILM and ANISOTROPY registered: the extensions build, compile, evaluate as their source and generate HLSL, textured
	// or not; the base closure carries both (inner first) with the stated payloads, the direction the rotated tangent; the
	// extensions are structure (a new program), their values are not; factor and strength 0 leave the lighting factors 1.
	void TestGltfExtensions() {
		Require(GltfIridescenceAvailable() && GltfAnisotropyAvailable(), "the glTF extension kinds are not registered");
		CompileOptions options = Options();
		options.families.push_back(GltfMaterialFamily());
		GltfMaterialArguments g = GltfTextured();
		g.name = "gltf extensions";
		g.iridescence = g.anisotropy = true;
		g.iridescenceFactor = 0.7;
		g.iridescenceThicknessMaximum = 520.0;
		g.iridescenceIor = 1.4;
		g.anisotropyStrength = 0.6;
		g.anisotropyRotation = 0.4;
		GltfMaterialArguments textured = g;
		textured.name = "gltf extensions textured";
		textured.iridescenceTexture = Slot("film.png");
		textured.iridescenceThicknessTexture = Slot("film.png");
		textured.iridescenceThicknessTexture.channels[0] = 1;
		textured.anisotropyTexture = Slot("aniso.png");
		for (const GltfMaterialArguments* m : { &g, &textured }) {
			const MaterialGraph graph = BuildGltfMaterial(*m);
			const CompileResult r = CompileMaterial(graph, Host(), options);
			Require(r.Ok() && !HasErrors(r.diagnostics), m->name + ": does not compile:\n" + FormatDiagnostics(r.diagnostics) + DumpMaterialGraph(graph));
			RequireEquivalent(graph, r, m->name);
			Require(r.program->family.valid, m->name + ": not in br_gltf_material's family");
			Require(GenerateProgramHlsl(*r.program, Host()).ok, m->name + ": no HLSL");
		}
		const ReferenceMaterial e = Evaluate(BuildGltfMaterial(g), Inputs());
		Require(!e.closures.empty() && e.closures[0].extensions.size() == 2, "the base closure does not carry both extensions");
		const SurfaceExtension& film = e.closures[0].extensions[0];
		const SurfaceExtension& aniso = e.closures[0].extensions[1];
		const auto near = [](double x, double y, double t) { return std::abs(x - y) <= t; };
		Require(uint32_t(film.kind) == kThinFilmExtensionId && uint32_t(aniso.kind) == kAnisotropyExtensionId, "extension kinds or order");
		Require(near(film.payload[0], 0.7, 1e-6) && near(film.payload[1], 520.0, 1e-4) && near(film.payload[2], 1.4, 1e-6), "the thin film's payload");
		// Tangent (1, 0, 0), bitangent (0, 1, 0) in Inputs: the direction is (cos, sin, 0) of the rotation, to the octahedral code.
		Require(near(aniso.payload[0], 0.6, 1e-6) && near(aniso.payload[1], std::cos(0.4), 1e-4) && near(aniso.payload[2], std::sin(0.4), 1e-4) &&
					near(aniso.payload[3], 0.0, 1e-4),
			"the anisotropy's payload");
		for (size_t i = 1; i < e.closures.size(); ++i) Require(e.closures[i].extensions.empty(), "an extension reached the coat or sheen");
		// Structure and values.
		const CompileResult rg = CompileMaterial(BuildGltfMaterial(g), Host(), options);
		const CompileResult rb = CompileMaterial(BuildGltfMaterial(GltfTextured()), Host(), options);
		Require(rg.program->hash != rb.program->hash, "the extensions do not change the program");
		GltfMaterialArguments zero = g;
		zero.iridescenceFactor = 0.0;
		zero.anisotropyStrength = 0.0;
		zero.anisotropyRotation = 1.1;
		zero.iridescenceIor = 2.0;
		Require(CompileMaterial(BuildGltfMaterial(zero), Host(), options).program->hash == rg.program->hash, "an extension value edit changes the program");
		// Factor and strength 0: the factors are 1, so the lighting is the base's.
		const ReferenceMaterial z = Evaluate(BuildGltfMaterial(zero), Inputs());
		Require(z.closures[0].extensions.size() == 2, "the zero extensions are not carried");
		const Vec3 f = ThinFilmExtension().FresnelFactor(z.closures[0].extensions[0], Splat(0.04), Splat(1.0), 0.6);
		Require(f.x == 1.0 && f.y == 1.0 && f.z == 1.0, "a thin film at factor 0 changes the Fresnel");
		const Vec3 l = Normalized({ 0.3, 0.2, 0.9 }), v = Normalized({ -0.4, 0.1, 0.8 });
		Require(AnisotropyExtension().FrameModulation(z.closures[0].extensions[1], 0.2, l, v) == 1.0, "anisotropy at strength 0 changes the lobe");
	}

	// KHR_texture_transform per slot: each slot reads its own transform. Base colour under A and metallic under B read where
	// a material with every slot under A reads the base colour and one with every slot under B reads the metallic; the two differ.
	// The anisotropy texture's rotation turns its direction: rotation 0.4 over a texture turned 0.3 is rotation 0.1 over an
	// unturned one, with a texel that does not depend on where it is read.
	void TestGltfPerSlotTransforms() {
		GltfTextureTransform a, b;
		a.scale = { 0.8, 1.2 };
		a.rotation = 0.3;
		a.offset = { 0.25, -0.1 };
		b.scale = { 2.0, 0.5 };
		b.rotation = -0.7;
		b.offset = { -0.4, 0.15 };
		const auto build = [](const GltfTextureTransform& base, const GltfTextureTransform& metal) {
			GltfMaterialArguments g;
			g.name = "gltf per-slot";
			g.baseColorTexture = Slot("albedo.png", ColorSpace::SrgbRec709);
			g.baseColorTexture.transform = base;
			g.metallicTexture = Slot("metal.png");
			g.metallicTexture.transform = metal;
			return g;
		};
		const auto reads = [](const GltfMaterialArguments& g) {
			std::map<std::string, std::array<double, 2>> where;
			ReferenceInputs in = Inputs(0.31, 0.72);
			in.texels = [&where](const TextureQuery& q) -> std::optional<std::array<double, 4>> {
				where[q.file] = q.uv;
				return std::array<double, 4>{ 0.5, 0.5, 0.5, 1.0 };
			};
			Evaluate(BuildGltfMaterial(g), in);
			return where;
		};
		const auto same = [](const std::array<double, 2>& x, const std::array<double, 2>& y) {
			return std::abs(x[0] - y[0]) < 1e-12 && std::abs(x[1] - y[1]) < 1e-12;
		};
		auto mixed = reads(build(a, b)), allA = reads(build(a, a)), allB = reads(build(b, b));
		Require(mixed.count("albedo.png") && mixed.count("metal.png"), "a slot is not read");
		Require(same(mixed["albedo.png"], allA["albedo.png"]), "the base colour does not read under its own transform");
		Require(same(mixed["metal.png"], allB["metal.png"]), "the metallic does not read under its own transform");
		Require(!same(mixed["albedo.png"], mixed["metal.png"]), "two transforms read at one place");
		CompileOptions options = Options();
		options.families.push_back(GltfMaterialFamily());
		const MaterialGraph graph = BuildGltfMaterial(build(a, b));
		const CompileResult r = CompileMaterial(graph, Host(), options);
		Require(r.Ok() && !HasErrors(r.diagnostics), "per-slot transforms do not compile:\n" + FormatDiagnostics(r.diagnostics));
		RequireEquivalent(graph, r, "gltf per-slot");
		// The anisotropy direction under the texture's rotation.
		const auto direction = [](double rotation, double textureRotation) {
			GltfMaterialArguments g;
			g.name = "gltf anisotropy rotation";
			g.anisotropy = true;
			g.anisotropyStrength = 0.6;
			g.anisotropyRotation = rotation;
			g.anisotropyTexture = Slot("aniso.png");
			g.anisotropyTexture.transform.rotation = textureRotation;
			ReferenceInputs in = Inputs();
			in.texels = [](const TextureQuery&) -> std::optional<std::array<double, 4>> { return std::array<double, 4>{ 0.9, 0.6, 1.0, 1.0 }; };
			const ReferenceMaterial m = Evaluate(BuildGltfMaterial(g), in);
			Require(!m.closures.empty() && m.closures[0].extensions.size() == 1, "the anisotropy is not carried");
			return m.closures[0].extensions[0].payload;
		};
		const auto turned = direction(0.4, 0.3), plain = direction(0.1, 0.0), unturned = direction(0.4, 0.0);
		Require(std::abs(turned[1] - plain[1]) < 1e-9 && std::abs(turned[2] - plain[2]) < 1e-9, "the texture's rotation does not turn the anisotropy");
		Require(std::abs(turned[1] - unturned[1]) > 1e-3, "the texture's rotation is ignored by the anisotropy");
	}

	// KHR_texture_procedurals' checkerboard (the extension's example graph): mix(color1, color2, mod(dot(floor(uv tiling - 0), 1), 2))
	// with color1, color2 and the tiling as the graph's interface inputs. `nodedef` names the mix node's definition instead of its
	// node and type when set.
	ProceduralGraph CheckerProcedural(std::string mixNodedef = {}) {
		const auto value = [](std::string name, std::string type, std::vector<double> v) {
			ProceduralInput in;
			in.name = std::move(name);
			in.type = std::move(type);
			in.hasValue = true;
			in.value = std::move(v);
			return in;
		};
		const auto link = [](std::string name, std::string type, int32_t node) {
			ProceduralInput in;
			in.name = std::move(name);
			in.type = std::move(type);
			in.node = node;
			return in;
		};
		const auto bound = [](std::string name, std::string type, std::string interfaceName) {
			ProceduralInput in;
			in.name = std::move(name);
			in.type = std::move(type);
			in.interfaceName = std::move(interfaceName);
			return in;
		};
		ProceduralGraph g;
		g.name = "NG_checker";
		g.type = "color3";
		g.inputs = { value("uvtiling", "vector2", { 8.0, 8.0 }), value("color1", "color3", { 1.0, 0.094118, 0.031373 }),
			value("color2", "color3", { 0.035294, 0.090196, 0.878431 }) };
		ProceduralOutput out;
		out.name = "out";
		out.type = "color3";
		out.node = 0;
		g.outputs = { out };
		const auto node = [](std::string name, std::string nodetype, std::string type, std::vector<ProceduralInput> inputs) {
			ProceduralNode n;
			n.name = std::move(name);
			n.nodetype = std::move(nodetype);
			n.type = std::move(type);
			n.inputs = std::move(inputs);
			return n;
		};
		g.nodes = {
			node("N_mix", "mix", "color3", { bound("fg", "color3", "color1"), bound("bg", "color3", "color2"), link("mix", "float", 5) }),
			node("N_dot", "dotproduct", "float", { link("in1", "vector2", 4), value("in2", "vector2", { 1.0, 1.0 }) }),
			node("N_mult", "multiply", "vector2", { link("in1", "vector2", 6), bound("in2", "vector2", "uvtiling") }),
			node("N_sub", "subtract", "vector2", { link("in1", "vector2", 2), value("in2", "vector2", { 0.0, 0.0 }) }),
			node("N_floor", "floor", "vector2", { link("in", "vector2", 3) }),
			node("N_mod", "modulo", "float", { link("in1", "float", 1), value("in2", "float", { 2.0 }) }),
			node("N_uv", "texcoord", "vector2", { value("index", "integer", { 0.0 }) }),
		};
		g.nodes[0].nodedef = std::move(mixNodedef);
		return g;
	}

	// The checkerboard's colour at (u, v), written out.
	Vec3 Checker(double u, double v) {
		const double parity = std::fmod(std::floor(u * 8.0) + std::floor(v * 8.0), 2.0);
		return parity > 0.5 ? Vec3{ 1.0, 0.094118, 0.031373 } : Vec3{ 0.035294, 0.090196, 0.878431 };
	}

	// KHR_texture_procedurals (OP9.5c): a slot bound to a procedural graph's output reads it through the node table. The base colour
	// is the checkerboard as written out, at cells of both parities; a packed metallic-roughness procedural (a vector3 constant) feeds
	// metallic from blue and roughness from green; a node given by its nodedef builds the same program; the graph's nodes are
	// structure and its values instance data; the proxy drops the procedural (its factor alone); refused graphs report why.
	void TestGltfProcedurals() {
		CompileOptions options = Options();
		options.families.push_back(GltfMaterialFamily());
		GltfMaterialArguments g;
		g.name = "gltf procedurals";
		g.vertexColor = false;
		g.metallicFactor = 0.0;
		g.roughnessFactor = 0.5;
		g.procedurals = { CheckerProcedural() };
		g.baseColorTexture.procedural = 0;
		g.baseColorTexture.colorSpace = ColorSpace::SrgbRec709; // not applied: a procedural's values are linear
		Require(g.baseColorTexture.Present() && g.baseColorTexture.file.empty(), "a procedural slot is present without a file");
		const MaterialGraph graph = BuildGltfMaterial(g);
		const CompileResult r = CompileMaterial(graph, Host(), options);
		Require(r.Ok() && !HasErrors(r.diagnostics), "does not compile:\n" + FormatDiagnostics(r.diagnostics) + DumpMaterialGraph(graph));
		RequireEquivalent(graph, r, g.name);
		Require(r.program->family.valid, "not in br_gltf_material's family");
		Require(GenerateProgramHlsl(*r.program, Host()).ok, "no HLSL");
		const auto near = [](double x, double y) { return std::abs(x - y) <= 1e-9 * (1.0 + std::abs(y)); };
		int parities[2] = { 0, 0 };
		for (const auto& [u, v] : { std::pair{ 0.31, 0.72 }, std::pair{ 0.05, 0.4 }, std::pair{ 0.83, 0.97 }, std::pair{ 0.19, 0.19 }, std::pair{ 0.58, 0.07 } }) {
			const ReferenceMaterial m = Evaluate(graph, Inputs(u, v));
			const Vec3 want = Checker(u, v);
			const Vec3 got = m.form.closures.at(0).parameters.diffuseAlbedo;
			Require(near(got.x, want.x) && near(got.y, want.y) && near(got.z, want.z),
				"base colour at (" + std::to_string(u) + ", " + std::to_string(v) + "): " + std::to_string(got.x) + ", " + std::to_string(got.y) + ", " +
					std::to_string(got.z));
			++parities[want.x > 0.5 ? 1 : 0];
		}
		Require(parities[0] > 0 && parities[1] > 0, "the sample points do not cover both cells");

		// A packed metallic-roughness graph: (0, 0.3, 0.8) as vector3, metallic from blue and roughness from green.
		GltfMaterialArguments packed = g;
		ProceduralGraph orm;
		orm.name = "orm";
		orm.type = "vector3";
		ProceduralNode constant;
		constant.name = "c";
		constant.nodetype = "constant";
		constant.type = "vector3";
		ProceduralInput c;
		c.name = "value";
		c.type = "vector3";
		c.hasValue = true;
		c.value = { 0.0, 0.3, 0.8 };
		constant.inputs = { c };
		orm.nodes = { constant };
		ProceduralOutput o;
		o.name = "out";
		o.type = "vector3";
		o.node = 0;
		orm.outputs = { o };
		packed.procedurals.push_back(orm);
		packed.metallicFactor = 1.0;
		packed.roughnessFactor = 1.0;
		packed.metallicTexture.procedural = packed.roughnessTexture.procedural = 1;
		packed.metallicTexture.channels[0] = 2;
		packed.roughnessTexture.channels[0] = 1;
		const ReferenceMaterial pm = Evaluate(BuildGltfMaterial(packed), Inputs(0.31, 0.72));
		const SlabParameters& p = pm.form.closures.at(0).parameters;
		Require(near(p.roughness, 0.3), "packed roughness " + std::to_string(p.roughness));
		const Vec3 base = Checker(0.31, 0.72);
		Require(near(p.diffuseAlbedo.x, base.x * 0.2) && near(p.f0.x, 0.04 * 0.2 + base.x * 0.8), "packed metallic: albedo " +
			std::to_string(p.diffuseAlbedo.x) + ", F0 " + std::to_string(p.f0.x));
		Require(CompileMaterial(BuildGltfMaterial(packed), Host(), options).Ok(), "the packed procedural does not compile");

		// By nodedef: the same program.
		GltfMaterialArguments byDef = g;
		byDef.procedurals = { CheckerProcedural("ND_mix_color3") };
		Require(CompileMaterial(BuildGltfMaterial(byDef), Host(), options).program->hash == r.program->hash, "a nodedef-named node builds another program");
		// The nodes are structure, the values are not: an edited tiling keeps the program and shows in the evaluated colour; a
		// different node is another program, as is an edited integer.
		GltfMaterialArguments edited = g;
		edited.procedurals[0].inputs[0].value = { 4.0, 4.0 };
		const MaterialGraph editedGraph = BuildGltfMaterial(edited);
		const CompileResult er = CompileMaterial(editedGraph, Host(), options);
		Require(er.program->hash == r.program->hash, "a procedural value edit changes the program");
		Require(!(er.instance.values == r.instance.values), "a procedural value edit keeps the instance's values");
		RequireEquivalent(editedGraph, er, "gltf procedurals, edited tiling");
		{
			const Vec3 got = Evaluate(editedGraph, Inputs(0.2, 0.2)).form.closures.at(0).parameters.diffuseAlbedo; // cell (0, 0) at 4, (1, 1) at 8
			const Vec3 other = Evaluate(editedGraph, Inputs(0.3, 0.2)).form.closures.at(0).parameters.diffuseAlbedo; // (1, 0) at 4, (2, 1) at 8
			Require(near(got.x, 0.035294) && near(other.x, 1.0), "the edited tiling is not the one evaluated");
		}
		GltfMaterialArguments structure = g;
		structure.procedurals[0].nodes[5].nodetype = "power";
		Require(CompileMaterial(BuildGltfMaterial(structure), Host(), options).program->hash != r.program->hash, "another node keeps the program");
		GltfMaterialArguments index = g;
		index.procedurals[0].nodes[6].inputs[0].value = { 1.0 };
		Require(CompileMaterial(BuildGltfMaterial(index), Host(), options).program->hash != r.program->hash, "another texcoord index keeps the program");
		GltfMaterialArguments factor = g;
		factor.baseColorFactor = { 0.5, 0.6, 0.7, 1.0 };
		Require(CompileMaterial(BuildGltfMaterial(factor), Host(), options).program->hash == r.program->hash, "a factor edit changes the program");
		// The proxy reads files only: its factor, or with the host's providers the evaluated mean over the pattern's cells.
		Require(!GltfProxyArguments(g).baseColorTexture.Present(), "the proxy keeps the procedural slot");
		const OpenPBRSurfaceArguments mean = GltfProxyArguments(g, &Host());
		Require(!mean.baseColorTexture.Present() && mean.baseColor[0] > 0.05 && mean.baseColor[0] < 0.95 && mean.roughness == 0.5,
			"the proxy's base colour is not the pattern's mean: " + std::to_string(mean.baseColor[0]));

		// Refused graphs, each with its reason.
		const auto refused = [&](ProceduralGraph bad, const char* what, const char* expect) {
			const std::string message = CheckProceduralOutput(bad, "");
			Require(message.find(expect) != std::string::npos, std::string(what) + ": '" + message + "' does not say '" + expect + "'");
		};
		ProceduralGraph surface = CheckerProcedural();
		surface.nodes[4].nodedef = "ND_br_gltf_pbr_base";
		refused(surface, "a surface node", "not a node of values");
		ProceduralGraph unknown = CheckerProcedural();
		unknown.nodes[4].nodetype = "no_such_node";
		refused(unknown, "an unknown node", "no definition");
		ProceduralGraph cycle = CheckerProcedural();
		cycle.nodes[6] = cycle.nodes[4];
		cycle.nodes[6].inputs[0].node = 2;
		refused(cycle, "a cycle", "cycle");
		ProceduralGraph range = CheckerProcedural();
		range.nodes[0].inputs[2].node = 9;
		refused(range, "a node out of range", "out of range");
		ProceduralGraph mismatch = CheckerProcedural();
		mismatch.nodes[5].inputs[1].value = { 2.0, 2.0 };
		refused(mismatch, "a value of the wrong size", "takes 1 values");
		Require(CheckProceduralOutput(CheckerProcedural(), "missing").find("no such output") != std::string::npos, "an unknown output");
		Require(CheckProceduralOutput(CheckerProcedural(), "out").empty() && CheckProceduralOutput(CheckerProcedural(), "").empty(), "the checker is refused");
	}

	// A graph's proxy arguments (EvaluateProxyArguments): a surface of constants comes back as it was stated.
	void TestProxyArguments() {
		const auto near = [](double x, double y, double tolerance = 1e-3) { return std::abs(x - y) <= tolerance; };
		OpenPBRSurfaceArguments a;
		a.name = "proxy";
		a.vertexColor = false;
		a.baseColor = { 0.7, 0.2, 0.1 };
		a.roughness = 0.35;
		a.emission = { 0.0, 2.0, 0.0 };
		a.twoSided = true;
		const OpenPBRSurfaceArguments plain = EvaluateProxyArguments(BuildOpenPBRSurface(a), Host());
		Require(near(plain.baseColor[0], 0.7) && near(plain.baseColor[2], 0.1) && near(plain.roughness, 0.35) && near(plain.emission[1], 2.0) && plain.metalness == 0.0 &&
					plain.twoSided && !plain.coat && !plain.fuzz && plain.alphaMode == AlphaMode::Opaque,
			"a dielectric's proxy: base " + std::to_string(plain.baseColor[0]) + ", " + std::to_string(plain.baseColor[2]) + ", roughness " + std::to_string(plain.roughness) +
				", emission " + std::to_string(plain.emission[1]) + ", metalness " + std::to_string(plain.metalness));
		a.metalness = 1.0;
		const OpenPBRSurfaceArguments metal = EvaluateProxyArguments(BuildOpenPBRSurface(a), Host());
		Require(near(metal.metalness, 1.0) && near(metal.baseColor[0], 0.7), "a metal's proxy: " + std::to_string(metal.metalness) + ", " + std::to_string(metal.baseColor[0]));
		a.metalness = 0.5;
		const OpenPBRSurfaceArguments half = EvaluateProxyArguments(BuildOpenPBRSurface(a), Host());
		Require(near(half.metalness, 0.5, 0.05) && near(half.baseColor[0], 0.7, 0.05), "a half metal's proxy: " + std::to_string(half.metalness));
		a.metalness = 0.0;
		a.coat = true;
		a.coatWeight = 1.0;
		a.coatRoughness = 0.1;
		a.alphaMode = AlphaMode::Mask;
		a.opacity = 0.75;
		a.alphaCutoff = 0.3;
		const OpenPBRSurfaceArguments coated = EvaluateProxyArguments(BuildOpenPBRSurface(a), Host());
		Require(coated.coat && near(coated.coatWeight, 1.0) && near(coated.coatRoughness, 0.1) && near(coated.coatIor, 1.6, 1e-2) && near(coated.baseColor[0], 0.7, 0.02),
			"a coated surface's proxy: weight " + std::to_string(coated.coatWeight) + ", IOR " + std::to_string(coated.coatIor) + ", base " + std::to_string(coated.baseColor[0]));
		Require(coated.alphaMode == AlphaMode::Mask && near(coated.opacity, 0.75) && near(coated.alphaCutoff, 0.3), "the proxy's coverage");
	}

	// A procedural graph with an image through a stdlib node MaterialX implements as a graph: texcoord -> place2d -> image.
	// The image is sampled where place2d puts it, its file and place2d's numbers are instance data, its colour space is structure;
	// tiledimage (a function that samples an image itself) and a texture index nothing resolved.
	void TestProceduralImages() {
		CompileOptions options = Options();
		options.families.push_back(GltfMaterialFamily());
		const auto input = [](std::string name, std::string type, std::vector<double> value, std::string text = {}, int32_t node = -1) {
			ProceduralInput in;
			in.name = std::move(name);
			in.type = std::move(type);
			in.node = node;
			in.hasValue = node < 0;
			in.value = std::move(value);
			in.text = std::move(text);
			return in;
		};
		const auto build = [&](std::string file, double scale, std::string colorspace) {
			ProceduralGraph p;
			p.name = "placed";
			p.type = "color3";
			ProceduralNode uv{ "uv", "texcoord", "vector2", "", {}, {} };
			ProceduralNode place{ "place", "place2d", "vector2", "", { input("texcoord", "vector2", {}, {}, 0), input("scale", "vector2", { scale, 0.25 }), input("offset", "vector2", { 0.125, 0.0625 }) }, {} };
			ProceduralNode image{ "image", "image", "color3", "", { input("file", "filename", {}, std::move(file)), input("texcoord", "vector2", {}, {}, 1) }, {} };
			image.inputs[0].colorspace = std::move(colorspace);
			p.nodes = { uv, place, image };
			ProceduralOutput o;
			o.name = "out";
			o.type = "color3";
			o.node = 2;
			p.outputs = { o };
			GltfMaterialArguments g;
			g.name = "gltf procedural image";
			g.vertexColor = false;
			g.metallicFactor = 0.0;
			g.procedurals = { p };
			g.baseColorTexture.procedural = 0;
			return g;
		};
		const MaterialGraph graph = BuildGltfMaterial(build("a.png", 0.5, ""));
		const CompileResult r = CompileMaterial(graph, Host(), options);
		Require(r.Ok() && !HasErrors(r.diagnostics), "does not compile:\n" + FormatDiagnostics(r.diagnostics) + DumpMaterialGraph(graph));
		RequireEquivalent(graph, r, "gltf procedural image");
		Require(GenerateProgramHlsl(*r.program, Host()).ok, "no HLSL");
		ReferenceInputs in = Inputs(0.2, 0.15);
		in.texels = [&](const TextureQuery& q) -> std::optional<std::array<double, 4>> { return std::array<double, 4>{ q.uv[0], q.uv[1], 0.0, 1.0 }; };
		const Vec3 got = Evaluate(graph, in).form.closures.at(0).parameters.diffuseAlbedo;
		// place2d: uv / scale - offset; the texel is at D3D's v, in single precision.
		Require(std::abs(got.x - (0.2 / 0.5 - 0.125)) < 1e-7 && std::abs(got.y - (1.0 - (0.15 / 0.25 - 0.0625))) < 1e-7,
			"the image is sampled at (" + std::to_string(got.x) + ", " + std::to_string(got.y) + ")");
		Require(CompileMaterial(BuildGltfMaterial(build("b.png", 0.75, "")), Host(), options).program->hash == r.program->hash, "a file or number edit changes the program");
		Require(CompileMaterial(BuildGltfMaterial(build("a.png", 0.5, "srgb_texture")), Host(), options).program->hash != r.program->hash, "the file's colour space is not structure");

		GltfMaterialArguments tiled = build("a.png", 0.5, "srgb_texture");
		tiled.procedurals[0].nodes = { { "tiled", "tiledimage", "color3", "", { tiled.procedurals[0].nodes[2].inputs[0], input("uvtiling", "vector2", { 3.0, 2.0 }) }, {} } };
		tiled.procedurals[0].outputs[0].node = 0;
		const MaterialGraph tiledGraph = BuildGltfMaterial(tiled);
		const CompileResult tr = CompileMaterial(tiledGraph, Host(), options);
		Require(tr.Ok() && !HasErrors(tr.diagnostics), "tiledimage does not compile:\n" + FormatDiagnostics(tr.diagnostics));
		RequireEquivalent(tiledGraph, tr, "gltf procedural tiledimage");
		// uv * uvtiling is (0.6, 0.3), the texel at D3D's v (0.6, 0.7), decoded from sRGB.
		const MaterialRowTraits traits = DeriveMaterialRowTraits(tiledGraph);
		Require(traits.images.size() == 1 && traits.images[0] == MaterialRowImage{ "a.png", ColorSpace::SrgbRec709 }, "the row's image is not a.png read as sRGB");
		const Vec3 tiledGot = Evaluate(tiledGraph, in).form.closures.at(0).parameters.diffuseAlbedo;
		Require(std::abs(tiledGot.x - 0.318546778) < 1e-6 && std::abs(tiledGot.y - 0.447988412) < 1e-6,
			"tiledimage is sampled at (" + std::to_string(tiledGot.x) + ", " + std::to_string(tiledGot.y) + ")");

		GltfMaterialArguments unresolved = build("", 0.5, "");
		unresolved.procedurals[0].nodes[2].inputs[0].value = { 3.0 };
		Require(CheckProceduralOutput(unresolved.procedurals[0], "").find("did not resolve") != std::string::npos, "an unresolved texture index");
	}

} // namespace

int main() {
	// Before the kinds register (registration lasts the process).
	try {
		TestGltfExtensionsUnregistered();
		std::printf("[pass] gltf extensions unregistered\n");
	} catch (const std::exception& e) {
		std::printf("[FAIL] gltf extensions unregistered: %s\n", e.what());
		return EXIT_FAILURE;
	}
	for (const ExtensionKindModel* kind : { &ThinFilmExtension(), &AnisotropyExtension(), &DiffuseTransmissionExtension(), &SubsurfaceExtension(),
			 &InteriorExtension(), &SpecularTransmissionExtension() }) {
		RegisterExtensionKind(*kind);
		RegisterExtensionSchema(RegisteredExtensionSchema(*kind)); // as materials::RegisterExtensionKind
	}
	const TestCase tests[] = {
		{ "gltf", TestGltf },
		{ "gltf extensions", TestGltfExtensions },
		{ "gltf diffuse transmission", TestGltfDiffuseTransmission },
		{ "gltf subsurface", TestGltfSubsurface },
		{ "openpbr optical", TestOpenPBROptical },
		{ "gltf per-slot transforms", TestGltfPerSlotTransforms },
		{ "gltf procedurals", TestGltfProcedurals },
		{ "gltf procedural images", TestProceduralImages },
		{ "proxy arguments", TestProxyArguments },
		{ "row traits", TestRowTraits },
		{ "variants", TestVariants },
		{ "family", TestFamily },
		{ "coverage class", TestCoverageClass },
		{ "uv transform", TestUvTransform },
		{ "feedback", TestFeedback },
		{ "normals", TestNormals },
		{ "occlusion", TestOcclusion },
		{ "parallax", TestParallax },
		{ "displacement", TestDisplacement },
		{ "triplanar", TestTriplanar },
	};
	int failed = 0;
	for (const TestCase& t : tests) {
		try {
			t.run();
			std::printf("[pass] %s\n", t.name);
		} catch (const std::exception& e) {
			std::printf("[FAIL] %s: %s\n", t.name, e.what());
			++failed;
		}
	}
	std::printf("%d of %zu failed\n", failed, std::size(tests));
	return failed == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
