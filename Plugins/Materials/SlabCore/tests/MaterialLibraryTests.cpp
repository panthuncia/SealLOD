// The material library's br_openpbr_surface (docs/material/Materials_Cutover.md stage 1; MaterialLibrary.h): every structural
// variant builds, validates, compiles, evaluates as its source (the compile-evaluate check at f64 and at the block's binary32
// values) and generates HLSL; optional textures coalesce in one family; masked base-colour alpha at a UV transform is class 1
// coverage; the UV transform, the normal decode and the occlusion strength agree with formulas written out here; parallax
// (br_parallax_uv's CPU twin through the reference's per-sample hook) agrees with BasicRenderer's parallax.hlsli written out
// here in D3D texture space; the displacement output (stage 4c) agrees with reyesPatchCommon.hlsli's fixed formula written out
// here, and the generated program names the texture role and UV set it reads. CPU only.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialFeedback.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialLibrary.h"
#include "SlabCore/MaterialProgram.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"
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

	// The normal decode, as materialInputs.hlsli's DecodeMaterialNormalSample and its TBN do, plus the scale on x and y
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

	struct TestCase {
		const char* name;
		void (*run)();
	};

} // namespace

int main() {
	const TestCase tests[] = {
		{ "variants", TestVariants },
		{ "family", TestFamily },
		{ "coverage class", TestCoverageClass },
		{ "uv transform", TestUvTransform },
		{ "feedback", TestFeedback },
		{ "normals", TestNormals },
		{ "occlusion", TestOcclusion },
		{ "parallax", TestParallax },
		{ "displacement", TestDisplacement },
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
