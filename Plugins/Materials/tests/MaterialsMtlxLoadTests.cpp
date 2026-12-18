// The MaterialX loader's tests (include/Materials/MaterialsMtlx.h; docs/material/Materials_Graph_IR.md §10; plan OP1):
//   - every fixture loads, validates, links against a test provider set and evaluates in the f64 reference without error;
//   - the mapping rules of Materials_Language_Reference.md §1, one check per row: input classes, UV orientation, colour spaces,
//     units, geometric properties, filenames (tokens, prefixes, host attributes, UDIM, sequences), versions and the 1.38 upgrade;
//   - kinds, custom nodes and the standard-surface stand-ins;
//   - the invalid documents' rejections.
// With --testsuite <MaterialX TestSuite/stdlib>, it instead loads MaterialX's own stdlib test documents and evaluates every value
// output they declare (plan OP1 exit gate, "primitive nodes agree with MaterialX's test documents": no golden values offline, so
// this checks that each loads and evaluates to a finite value).
//
//   MaterialsMtlxLoadTests --mtlx-libraries <dir> --brlib <dir> --invalid <dir> <fixture.mtlx>...
//   MaterialsMtlxLoadTests --mtlx-libraries <dir> --brlib <dir> --testsuite <dir>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include "Materials/MaterialsMtlx.h"
#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialLibrary.h"
#include "SlabCore/MaterialProcedurals.h"
#include "SlabCore/MaterialSurfaceShaders.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"
#include "SlabCore/MaterialValidate.h"
#include "SlabCore/SlabKinds.h"
#include "SlabCore/SlabTables.h"

using namespace slab;
using namespace slab::mg;
namespace mtlx = materials::mtlx;
using mg::AlphaMode;
using mg::ColorSpace;
using mg::Diagnostic;
using mg::DiagnosticCode;
using mg::NodeId;
using mg::Severity;
using mg::Value;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}
	void RequireNear(double got, double expected, double tolerance, const std::string& what) {
		Require(std::abs(got - expected) <= tolerance, what + ": " + std::to_string(got) + ", expected " + std::to_string(expected));
	}

	struct Arguments {
		std::string mtlxLibraries;
		std::string brlib;
		std::string invalid;
		std::string testsuite;
		std::vector<std::string> fixtures;
	} g_args;

	const mtlx::Libraries& Libs() {
		static const std::shared_ptr<const mtlx::Libraries> libs = mtlx::Libraries::Load(g_args.mtlxLibraries, g_args.brlib);
		return *libs;
	}

	std::string FixturePath(std::string_view name) {
		for (const std::string& f : g_args.fixtures) {
			if (std::filesystem::path(f).filename() == name) {
				return f;
			}
		}
		throw std::runtime_error("fixture not given: " + std::string(name));
	}

	// EXTERNAL_DIFFUSE (kind id 16) as mix3_kinds.mtlx declares it: here a Lambertian lobe whose albedo is the base's diffuse
	// albedo (the example module's own model is Plugins/ExampleMaterialKinds; this test does not depend on it). Record: sigma.
	class ExternalDiffuseStandIn final : public ClosureKindModel {
	public:
		ClosureKind Id() const override { return static_cast<ClosureKind>(16); }
		std::string_view Name() const override { return "EXTERNAL_DIFFUSE"; }
		std::string_view HlslType() const override { return "ExternalDiffuse"; }
		std::string_view HlslInclude() const override { return "externalDiffuse.hlsli"; }
		SurfaceResponse EvaluateLocal(const SlabTables&, const SurfaceClosure& c, Vec3 l, Vec3 v) const override {
			SurfaceResponse r;
			if (l.z > 0.0 && v.z > 0.0) {
				r.diffuse = AlbedoOf(c) * (1.0 / kPi);
			}
			return r;
		}
		SurfaceResponse Albedo(const SlabTables&, const SurfaceClosure& c, double) const override { return { AlbedoOf(c), Splat(0.0) }; }
		SurfaceResponse AverageAlbedo(const SlabTables&, const SurfaceClosure& c) const override { return { AlbedoOf(c), Splat(0.0) }; }
		bool LobeEligible(const SurfaceClosure&, uint32_t lobe) const override { return lobe == kDiffuseLobe; }
		Vec3 SampleLocal(const SlabTables&, const SurfaceClosure&, Vec3, double u0, double u1, uint32_t) const override {
			const double r = std::sqrt(u0), phi = 2.0 * kPi * u1;
			return { r * std::cos(phi), r * std::sin(phi), std::sqrt(std::max(0.0, 1.0 - u0)) };
		}
		double PdfLocal(const SlabTables&, const SurfaceClosure&, Vec3 l, Vec3, uint32_t) const override { return l.z > 0.0 ? l.z / kPi : 0.0; }
		ClosureShape Shape(const SlabTables&, const SurfaceClosure& c) const override { return { 1.0, AlbedoOf(c), Splat(0.0) }; }
		double GuideInverseEss(const SlabTables&, const SurfaceClosure&, double) const override { return 1.0; }
		KindWords EncodeRecord(std::span<const double> p) const override {
			return { std::bit_cast<uint32_t>(static_cast<float>(p.empty() ? 0.0 : p[0])), 0u, 0u, 0u };
		}
		SurfaceClosure FromBase(const SurfaceClosure& base, const KindWords&) const override {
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
		static Vec3 AlbedoOf(const SurfaceClosure& c) { return { c.payload[0], c.payload[1], c.payload[2] }; }
	};

	// A kind whose module publishes its schema (Materials_Cutover.md stage 4e): the stand-in's lobe with a record of sigma and a
	// tint (RecordInputs). Id 18, so the documents' EXTERNAL_DIFFUSE keeps id 16.
	class TintedStandIn final : public ClosureKindModel {
	public:
		ClosureKind Id() const override { return static_cast<ClosureKind>(18); }
		std::string_view Name() const override { return "MTLX_TINTED"; }
		std::string_view HlslType() const override { return "MtlxTinted"; }
		std::string_view HlslInclude() const override { return "mtlxTinted.hlsli"; }
		SurfaceResponse EvaluateLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v) const override { return m_lobe.EvaluateLocal(t, c, l, v); }
		SurfaceResponse Albedo(const SlabTables& t, const SurfaceClosure& c, double mu) const override { return m_lobe.Albedo(t, c, mu); }
		SurfaceResponse AverageAlbedo(const SlabTables& t, const SurfaceClosure& c) const override { return m_lobe.AverageAlbedo(t, c); }
		bool LobeEligible(const SurfaceClosure& c, uint32_t lobe) const override { return m_lobe.LobeEligible(c, lobe); }
		Vec3 SampleLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 v, double u0, double u1, uint32_t lobe) const override {
			return m_lobe.SampleLocal(t, c, v, u0, u1, lobe);
		}
		double PdfLocal(const SlabTables& t, const SurfaceClosure& c, Vec3 l, Vec3 v, uint32_t lobe) const override {
			return m_lobe.PdfLocal(t, c, l, v, lobe);
		}
		ClosureShape Shape(const SlabTables& t, const SurfaceClosure& c) const override { return m_lobe.Shape(t, c); }
		double GuideInverseEss(const SlabTables& t, const SurfaceClosure& c, double mu) const override { return m_lobe.GuideInverseEss(t, c, mu); }
		std::vector<KindRecordInput> RecordInputs() const override {
			return { { "sigma", 1, false, { 0.5, 0.0, 0.0, 0.0 } }, { "tint", 3, true, { 1.0, 1.0, 1.0, 0.0 } } };
		}
		std::vector<SurfaceClosure> ExampleClosures() const override { return {}; }

	private:
		ExternalDiffuseStandIn m_lobe;
	};

	// An extension kind whose node a document declares (OP8.1, id 24): `amount` in word 1, payload p0.
	class SheenExtension final : public ExtensionKindModel {
	public:
		ExtensionKind Id() const override { return static_cast<ExtensionKind>(24); }
		std::string_view Name() const override { return "MTLX_SHEEN"; }
		std::string_view HlslType() const override { return "MtlxSheen"; }
		std::string_view HlslInclude() const override { return "mtlxSheen.hlsli"; }
		std::vector<KindRecordInput> ParameterInputs() const override { return { { "amount", 1, false, { 0.5, 0.0, 0.0, 0.0 } } }; }
		KindWords Encode(std::span<const double> p) const override {
			KindWords w{};
			w[1] = std::bit_cast<uint32_t>(static_cast<float>(p.empty() ? 0.5 : p[0]));
			return w;
		}
		KindPayload PayloadOf(const KindWords& w) const override { return { std::bit_cast<float>(w[1]), 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }; }
		std::vector<SurfaceExtension> ExampleExtensions() const override { return {}; }
	};

	void RegisterTestKind() {
		static const SheenExtension sheen;
		if (!FindExtensionKind(sheen.Name())) {
			RegisterExtensionKind(sheen); // its schema comes from the document below
		}
		static const TintedStandIn tinted;
		if (!FindClosureKind(tinted.Name())) {
			RegisterClosureKind(tinted);
		}
		static const ExternalDiffuseStandIn kind;
		if (!FindClosureKind(kind.Name())) {
			RegisterClosureKind(kind);
		}
	}

	// The host's providers and the fixtures' declared names.
	const ProviderRegistry& Providers() {
		static const ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			const auto add = [&](const char* name, BaseType type, ProviderDomain domain = ProviderDomain::Surface) {
				ProviderRegistration p;
				p.name = name;
				p.type = { type, Space::None };
				p.domain = domain;
				const std::vector<Diagnostic> d = r.Register(std::move(p));
				Require(!HasErrors(d), FormatDiagnostics(d));
			};
			add("paint.color", BaseType::Color3);
			add("terrain.height", BaseType::Float, ProviderDomain::Field);
			add("terrain.layerWeights", BaseType::Vector4, ProviderDomain::Field);
			add("weather.wetness", BaseType::Float, ProviderDomain::Field);
			return r;
		}();
		return registry;
	}

	struct TexelLog {
		std::vector<TextureQuery> queries;
	};

	ReferenceInputs Inputs(TexelLog* log = nullptr, std::array<double, 4> texel = { 0.5, 0.5, 0.5, 1.0 }) {
		ReferenceInputs in;
		in.sample.values["uv0"] = Value::Vector2(0.25, 0.8);
		in.texels = [log, texel](const TextureQuery& q) -> std::optional<std::array<double, 4>> {
			if (log) {
				log->queries.push_back(q);
			}
			return texel;
		};
		// The custom nodes' CPU twins (fixture values: no registration supplies one).
		in.customOutputs["ND_fixture_brick"] = { Value::Color3(0.55, 0.2, 0.12), Value::Float(0.25) };
		in.customOutputs["ND_fixture_pom"] = { Value::Vector2(0.3, 0.6), Value::Float(0.1) };
		return in;
	}

	std::string Report(const std::vector<Diagnostic>& d, const MaterialGraph* g = nullptr) {
		return "\n" + FormatDiagnostics(d) + (g ? DumpMaterialGraph(*g) : std::string());
	}

	mtlx::LoadResult Load(std::string_view fixture, const mtlx::LoadOptions& options = {}) { return mtlx::LoadFile(Libs(), FixturePath(fixture), options); }

	const mtlx::LoadedMaterial& Material(const mtlx::LoadResult& r, std::string_view name, bool allowProxy = false) {
		const mtlx::LoadedMaterial* m = r.Find(name);
		Require(m != nullptr, "no material " + std::string(name));
		Require(allowProxy || !m->proxy, std::string(name) + " does not load:" + Report(m->diagnostics));
		return *m;
	}

	ReferenceMaterial Evaluate(const MaterialGraph& g, ReferenceInputs in = Inputs(), bool allowErrors = false) {
		const LinkResult link = Link(g, Providers());
		Require(allowErrors || !link.HasErrors(), g.name + " does not link:" + Report(link.diagnostics, &g));
		MaterialReference ref(g, link, std::move(in), &BakedSlabTables());
		ReferenceMaterial m = ref.EvaluateMaterial();
		Require(allowErrors || (!HasErrors(m.diagnostics) && !m.proxy), g.name + ": reference errors:" + Report(m.diagnostics, &g));
		return m;
	}

	NodeId FindNode(const MaterialGraph& g, std::string_view name) {
		for (NodeId n = 0; n < g.body.nodes.size(); ++n) {
			if (g.body.nodes[n].name == name) {
				return n;
			}
		}
		throw std::runtime_error("no node " + std::string(name) + " in " + g.name + "\n" + DumpMaterialGraph(g));
	}

	const Value& LiteralOf(const MaterialGraph& g, NodeId node, std::string_view input) {
		const uint32_t k = InputIndexOf(g, g.body, node, input);
		Require(k != kInvalid, "no input " + std::string(input));
		const Input& in = g.InputsOf(g.body, node)[k];
		Require(in.source == InputSource::Literal, std::string(input) + " of " + g.body.nodes[node].name + " is connected");
		return g.literals[in.literal];
	}

	Port PortOfInput(const MaterialGraph& g, NodeId node, std::string_view input) {
		const uint32_t k = InputIndexOf(g, g.body, node, input);
		Require(k != kInvalid, "no input " + std::string(input));
		const Input& in = g.InputsOf(g.body, node)[k];
		Require(in.source == InputSource::Connection, std::string(input) + " of " + g.body.nodes[node].name + " is not connected");
		return in.port;
	}

	bool HasCode(const std::vector<Diagnostic>& d, DiagnosticCode code, Severity severity) {
		return std::any_of(d.begin(), d.end(), [&](const Diagnostic& x) { return x.code == code && x.severity == severity; });
	}

	bool IsFinite(const Value& v) {
		for (uint32_t c = 0; c < v.Components(); ++c) {
			if (!std::isfinite(v.f[c])) {
				return false;
			}
		}
		return true;
	}

	// A value graph's outputs are read by no slice (it has no material outputs), so a link would leave its declarations unread
	// and at their defaults. As blend exports, the surface slice reads them.
	MaterialGraph ReadAll(const mtlx::LoadedValueGraph& v) {
		MaterialGraph g = v.graph;
		for (const auto& [name, port] : v.outputs) {
			g.outputs.blend.push_back({ "value." + name, port });
		}
		return g;
	}

	// --- Every fixture ---

	void TestAllFixtures() {
		Require(g_args.fixtures.size() == 34, "expected the 34 fixtures, got " + std::to_string(g_args.fixtures.size()));
		for (const std::string& path : g_args.fixtures) {
			mtlx::LoadOptions options;
			options.hostAttributes["texturesRoot"] = "C:/textures";
			options.valueGraphs = true;
			const mtlx::LoadResult r = mtlx::LoadFile(Libs(), path, options);
			const std::string name = std::filesystem::path(path).filename().string();
			Require(!HasErrors(r.diagnostics), name + ":" + Report(r.diagnostics));
			Require(!r.materials.empty(), name + ": no materials");
			for (const mtlx::LoadedMaterial& m : r.materials) {
				Require(!m.proxy, name + " " + m.name + ":" + Report(m.diagnostics, &m.graph));
				const ReferenceMaterial ref = Evaluate(m.graph);
				// An empty material (fold.mtlx's parameter fold without a default, over an unregistered list) has coverage 0 and no closure.
				Require(!ref.form.closures.empty() || ref.coverage == 0.0, name + " " + m.name + ": no closures");
				Require(std::isfinite(ref.coverage), name + " " + m.name + ": coverage not finite");
			}
			// Every node graph output evaluates too (numeric_edges.mtlx is mostly outputs no material reads).
			for (const mtlx::LoadedValueGraph& v : r.valueGraphs) {
				Require(v.skipped.empty() && !HasErrors(v.diagnostics), name + " " + v.name + ":" + Report(v.diagnostics, &v.graph));
				const MaterialGraph read = ReadAll(v);
				const LinkResult link = Link(read, Providers());
				MaterialReference ref(read, link, Inputs(), &BakedSlabTables());
				for (const auto& [output, port] : v.outputs) {
					(void)ref.Evaluate(port);
				}
			}
		}
	}

	// --- Mapping rows (language reference §1) ---

	void TestInputClasses() {
		const mtlx::LoadResult r = Load("mapping_input_classes.mtlx");
		const MaterialGraph& g = Material(r, "M_mapping_input_classes").graph;
		// static: texcoord index, vaddressmode constant, br_mix mode (uniform rows); the switch selector is a literal.
		const NodeId uv1 = FindNode(g, "NG_classes/uv1");
		Require(LiteralOf(g, uv1, "index").i == 1, "texcoord index");
		const NodeId image = FindNode(g, "NG_classes/albedo_tex");
		const NodeDef& imageDef = GetNodeDef(g.body.nodes[image].def);
		Require(imageDef.inputs[imageDef.InputIndex("vaddressmode")].uniform && LiteralOf(g, image, "vaddressmode").s == "constant", "vaddressmode");
		// binding: the file and the sampler strings.
		Require(LiteralOf(g, image, "file").type == BaseType::Filename && LiteralOf(g, image, "file").s == "textures/classes_albedo.png", "file binding");
		Require(LiteralOf(g, image, "uaddressmode").s == "clamp" && LiteralOf(g, image, "filtertype").s == "closest", "sampler strings");
		// material constants: fractal2d octaves (a non-uniform integer), the multiply factor, br_slab roughness through the graph.
		const NodeId grime = FindNode(g, "NG_classes/grime");
		const NodeDef& fractal = GetNodeDef(g.body.nodes[grime].def);
		Require(!fractal.inputs[fractal.InputIndex("octaves")].uniform && LiteralOf(g, grime, "octaves").i == 4, "octaves");
		const Value& factor = LiteralOf(g, FindNode(g, "NG_classes/albedo_scaled"), "in2");
		RequireNear(factor.f[1], 0.85, 1e-12, "multiply factor (lin_rec709 document: unconverted)");
		// UsdUVTexture's uniform scale and bias reach its implementation as literals (slots, not static).
		bool scaleFound = false;
		for (const Value& v : g.literals) {
			scaleFound |= v.type == BaseType::Color4 && v.f[0] == 0.5 && v.f[3] == 1.0;
		}
		Require(scaleFound, "UsdUVTexture scale literal");
		// per-frame dynamic and per-instance: by the provider the link binds.
		const LinkResult link = Link(g, Providers());
		Require(!link.HasErrors(), Report(link.diagnostics));
		std::map<std::string, SlotClass> slots;
		for (const Binding& b : link.bindings) {
			if (b.provider) {
				slots[g.externals[b.decl].name] = b.provider->slotClass;
			}
		}
		Require(slots["material.uvOffset"] == SlotClass::PerFrameDynamic, "material.uvOffset is not per-frame dynamic");
		Require(slots["instance.tint"] == SlotClass::PerInstance, "instance.tint is not per-instance");
		Require(LiteralOf(g, FindNode(g, "patchy"), "mode").s == "exact", "br_mix mode");
	}

	void TestUvOrientation() {
		const mtlx::LoadResult r = Load("mapping_uv_orientation.mtlx");
		const MaterialGraph& g = Material(r, "M_mapping_uv_orientation").graph;
		TexelLog log;
		ReferenceInputs in = Inputs(&log);
		in.sample.values["uv1"] = Value::Vector2(0.6, 0.1);
		const LinkResult link = Link(g, Providers());
		MaterialReference ref(g, link, std::move(in), &BakedSlabTables());
		// ramptb: valuet at v = 1 (the image's top): at v = 0.8 the value is 0.8.
		RequireNear(ref.Evaluate({ FindNode(g, "NG_orientation/top_weight"), 0 }).f[0], 0.8, 1e-6, "ramptb");
		ref.Evaluate({ FindNode(g, "NG_orientation/direct"), 0 });
		ref.Evaluate({ FindNode(g, "NG_orientation/n_dx"), 0 });
		ref.Evaluate({ FindNode(g, "NG_orientation/placed_tex"), 0 });
		const auto query = [&](std::string_view node) -> const TextureQuery& {
			for (const TextureQuery& q : log.queries) {
				if (q.node == node) {
					return q;
				}
			}
			throw std::runtime_error("no sample by " + std::string(node));
		};
		// A texcoord into an image reads at (u, 1 - v): MaterialX's (0.25, 0.8) is the D3D texel row 0.2.
		const TextureQuery& direct = query("NG_orientation/direct");
		RequireNear(direct.uv[0], 0.25, 1e-12, "direct u");
		RequireNear(direct.uv[1], 0.2, 1e-12, "direct v flipped");
		const TextureQuery& dx = query("NG_orientation/n_dx");
		RequireNear(dx.uv[1], 0.9, 1e-12, "UV set 1 flipped");
		// place2d (expanded into its implementation), MaterialX's SRT order about the pivot (0.5, 0.5):
		// ((0.25, 0.8) - pivot) / (2, 1) = (-0.125, 0.3); rotate2d by 90 degrees (x, y) -> (y, -x) = (0.3, 0.125); minus the
		// offset (0.1, 0), plus the pivot: (0.7, 0.625). The sample reads at (u, 1 - v) = (0.7, 0.375).
		const TextureQuery& placed = query("NG_orientation/placed_tex");
		RequireNear(placed.uv[0], 0.7, 1e-6, "place2d u");
		RequireNear(placed.uv[1], 0.375, 1e-6, "place2d v");
		// gltf_image with KHR_texture_transform (offset (0.25, 0), rotation 30 degrees, scale 2) defined in glTF's top-left space.
		// glTF's own rule on the D3D coordinate (0.25, 0.2): offset + R(rotation) (scale uv), R = [[c, s], [-s, c]]:
		// (0.25 + c 0.5 + s 0.4, -s 0.5 + c 0.4) = (0.8830127, 0.0964102). The MaterialX implementation (pivot (0, 1), the
		// negated v offset) must land on the same texel.
		const ReferenceMaterial m = ref.EvaluateMaterial();
		Require(!HasErrors(m.diagnostics), Report(m.diagnostics));
		const double c = std::cos(30.0 * 3.14159265358979323846 / 180.0), s = 0.5;
		const TextureQuery& gltf = query("NG_orientation/gltf_tex/image");
		RequireNear(gltf.uv[0], 0.25 + c * 0.5 + s * 0.4, 1e-6, "gltf_image u");
		RequireNear(gltf.uv[1], -s * 0.5 + c * 0.4, 1e-6, "gltf_image v");
	}

	void TestColorSpaces() {
		const mtlx::LoadResult r = Load("mapping_colorspaces.mtlx");
		const MaterialGraph& g = Material(r, "M_mapping_colorspaces").graph;
		const auto cs = [&](std::string_view node) { return g.body.nodes[FindNode(g, node)].colorSpace; };
		Require(cs("NG_colorspaces/tex_srgb") == mg::ColorSpace::SrgbRec709, "srgb texture");
		Require(cs("NG_colorspaces/tex_srgb_old") == mg::ColorSpace::SrgbRec709, "srgb_texture alias");
		Require(cs("NG_colorspaces/tex_ap1") == mg::ColorSpace::LinAp1, "ap1 texture");
		Require(cs("NG_colorspaces/tex_g22") == mg::ColorSpace::G22Rec709, "g22 texture");
		Require(cs("NG_colorspaces/tex_data") == mg::ColorSpace::Data, "data texture");
		Require(cs("NG_colorspaces/vcolor") == mg::ColorSpace::SrgbRec709, "geomcolor colour space");
		Require(cs("NG_colorspaces/paint") == mg::ColorSpace::LinAp1, "br_external colour space");
		// Constants converted at load: an explicit lin_ap1 value, and one in the node graph's scope (srgb).
		const auto near3 = [&](const Value& v, std::array<double, 3> e, const std::string& what) {
			for (int c = 0; c < 3; ++c) {
				RequireNear(v.f[c], e[c], 1e-12, what);
			}
		};
		near3(LiteralOf(g, FindNode(g, "NG_colorspaces/m1"), "in2"), DecodeToWorking(mg::ColorSpace::LinAp1, { 0.8, 0.7, 0.6 }), "ap1 constant");
		near3(LiteralOf(g, FindNode(g, "NG_colorspaces/m2"), "in2"), DecodeToWorking(mg::ColorSpace::SrgbRec709, { 0.5, 0.5, 0.5 }), "scope rule");
		near3(LiteralOf(g, FindNode(g, "NG_colorspaces/paint"), "default"), DecodeToWorking(mg::ColorSpace::LinAp1, { 0.2, 0.3, 0.4 }), "external default");
		near3(LiteralOf(g, FindNode(g, "painted"), "emission"), DecodeToWorking(mg::ColorSpace::LinAp1, { 0.1, 0.05, 0.0 }), "emission");
		Require(std::abs(DecodeToWorking(mg::ColorSpace::SrgbRec709, { 0.5, 0.5, 0.5 })[0] - 0.5) > 0.1, "srgb decode is the identity");

		// An unknown colour space is a load error for the material.
		const mtlx::LoadResult bad = mtlx::LoadString(Libs(), R"(<?xml version="1.0"?>
<materialx version="1.39">
  <br_slab name="s" type="brsurface">
    <input name="diffuse_albedo" type="color3" value="0.5, 0.5, 0.5" colorspace="not_a_space" />
  </br_slab>
  <br_material name="M" type="material"><input name="surface" type="brsurface" nodename="s" /></br_material>
</materialx>)");
		const mtlx::LoadedMaterial& m = Material(bad, "M", true);
		Require(m.proxy && HasCode(m.diagnostics, DiagnosticCode::UnknownColorSpace, Severity::Error), "unknown colour space accepted:" + Report(m.diagnostics));
	}

	void TestUnits() {
		const mtlx::LoadResult r = Load("mapping_units.mtlx");
		const MaterialGraph& g = Material(r, "M_mapping_units").graph;
		RequireNear(LiteralOf(g, FindNode(g, "coated"), "thickness").f[0], 0.0002, 1e-15, "layer thickness in mm");
		RequireNear(LiteralOf(g, FindNode(g, "varnish"), "medium_distance").f[0], 0.0005, 1e-15, "medium distance in mm");
		RequireNear(LiteralOf(g, FindNode(g, "NG_units/extra"), "value").f[0], 0.6096, 1e-12, "feet");
		// Radians into place2d's rotate, declared in degrees: converted to the definition's unit, not a scene unit.
		// (place2d expands into its implementation: the rotation is its rotate2d's amount.)
		RequireNear(LiteralOf(g, FindNode(g, "NG_units/placed/N_applyrot"), "amount").f[0], 90.0, 1e-5, "radians to degrees");
		// The centimetre texture and the centimetre stream: a multiply by 0.01 after each fetch.
		ReferenceInputs in = Inputs(nullptr, { 0.5, 0.5, 0.5, 1.0 });
		in.sample.values["height_cm"] = Value::Float(10.0);
		const ReferenceMaterial m = Evaluate(g, std::move(in));
		Require(m.displacement.has_value(), "no displacement");
		RequireNear(m.displacement->f[0], 0.5 * 0.01 * 0.6096 + 10.0 * 0.01, 1e-12, "displacement in meters");
	}

	// A surfacematerial's displacementshader: displacement times scale, in scene units, bounded by its clamp.
	void TestDisplacementShader() {
		const mtlx::LoadResult r = Load("mapping_displacementshader.mtlx");
		const MaterialGraph& g = Material(r, "M_displacementshader").graph;
		const ReferenceMaterial m = Evaluate(g, Inputs(nullptr, { 0.5, 0.5, 0.5, 1.0 }));
		Require(m.displacement.has_value(), "no displacement");
		RequireNear(m.displacement->f[0], 0.125, 1e-12, "displacement times scale");
		const std::optional<double> bound = DisplacementBound(g);
		Require(bound && std::abs(*bound - 0.25) < 1e-12, "the bound is the scale");
		const ReferenceMaterial v = Evaluate(Material(r, "M_displacementshader_vector").graph, Inputs(nullptr, { 0.5, 0.5, 0.5, 1.0 }));
		Require(v.displacement && FloatComponents(v.displacement->type) == 3u, "a vector displacement");
		RequireNear(v.displacement->f[2], 0.03, 1e-12, "the vector's normal component");
	}

	void TestGeomprops() {
		const mtlx::LoadResult r = Load("mapping_geomprops.mtlx");
		const MaterialGraph& g = Material(r, "M_mapping_geomprops").graph;
		std::set<std::string> names;
		for (const ExternalDecl& e : g.externals) {
			names.insert(e.name);
		}
		// texcoord index 1 and the geompropdef "uv1": one name; the glTF alias; USD's st; colour sets; spaces; time, frame.
		for (const char* n : { "uv1", "uv2", "st", "color0", "color1", "Pobject", "Pmodel", "Nworld", "time", "frame" }) {
			Require(names.count(n), std::string("no declaration ") + n);
		}
		const NodeId c0 = FindNode(g, "NG_geomprops/vcolor0");
		RequireNear(LiteralOf(g, c0, "default").f[0], 1.0, 0.0, "color0 default white");
		Evaluate(g);
	}

	void TestFilenames() {
		TexelLog log;
		{
			mtlx::LoadOptions options;
			options.hostAttributes["texturesRoot"] = "C:/tex";
			const mtlx::LoadResult r = Load("mapping_filenames.mtlx", options);
			const mtlx::LoadedMaterial& m = Material(r, "M_mapping_filenames");
			// UDIM and the sequence: unresolvable, the image's default, a warning each.
			size_t unresolved = 0;
			for (const Diagnostic& d : m.diagnostics) {
				unresolved += d.code == DiagnosticCode::ImageUnresolved && d.severity == Severity::Warning;
			}
			Require(unresolved == 2, "expected two unresolved images:" + Report(m.diagnostics));
			const ReferenceMaterial ref = Evaluate(m.graph, Inputs(&log, { 1.0, 1.0, 1.0, 1.0 }));
			std::set<std::string> files;
			for (const TextureQuery& q : log.queries) {
				files.insert(q.file);
			}
			// The token from the instance (blue, over the definition's red) under the implementation's fileprefix; the host attribute.
			Require(files == std::set<std::string>{ "textures/brick_blue.png", "C:/tex/moss.png" }, "resolved files: " + [&] {
				std::string s;
				for (const std::string& f : files) {
					s += f + " ";
				}
				return s;
			}());
			// The UDIM image's default (1, 0, 1) times white textures: the albedo is magenta; the sequence's default is black.
			const NormalFormClosure& c = ref.form.closures.at(0);
			RequireNear(c.parameters.diffuseAlbedo.x, 1.0, 1e-12, "UDIM default r");
			RequireNear(c.parameters.diffuseAlbedo.y, 0.0, 1e-12, "UDIM default g");
		}
		{
			// Without the host attribute, that image takes its default as well.
			const mtlx::LoadResult r = Load("mapping_filenames.mtlx");
			const mtlx::LoadedMaterial& m = Material(r, "M_mapping_filenames");
			size_t unresolved = 0;
			for (const Diagnostic& d : m.diagnostics) {
				unresolved += d.code == DiagnosticCode::ImageUnresolved;
			}
			Require(unresolved == 3, "an unknown host attribute resolves:" + Report(m.diagnostics));
		}
	}

	void TestVersions() {
		const mtlx::LoadResult r = Load("mapping_versions.mtlx");
		const MaterialGraph& g = Material(r, "M_mapping_versions").graph;
		std::set<std::string> files;
		for (const Value& v : g.literals) {
			if (v.type == BaseType::Filename) {
				files.insert(v.s);
			}
		}
		Require(files.count("textures/versions_a.png") && files.count("textures/versions_b.png"), "both UsdUVTexture versions");
		Evaluate(g);
		// A version the pinned library does not have: a load error naming it, for a value node and for a shader node.
		for (const char* node : { R"(<UsdUVTexture name="t" type="multioutput" version="9.9"><input name="file" type="filename" value="a.png" /></UsdUVTexture>
  <br_slab name="s" type="brsurface"><input name="diffuse_albedo" type="color3" nodename="t" output="rgb" /></br_slab>
  <br_material name="M" type="material"><input name="surface" type="brsurface" nodename="s" /></br_material>)",
				 R"(<gltf_pbr name="s" type="surfaceshader" version="9.9" />
  <surfacematerial name="M" type="material"><input name="surfaceshader" type="surfaceshader" nodename="s" /></surfacematerial>)" }) {
			const mtlx::LoadResult bad = mtlx::LoadString(Libs(), std::string("<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n  ") + node + "\n</materialx>");
			const mtlx::LoadedMaterial& m = Material(bad, "M", true);
			Require(m.proxy && HasCode(m.diagnostics, DiagnosticCode::UnknownVersion, Severity::Error), "an unknown version loads:" + Report(m.diagnostics));
		}
	}

	void TestUpgrade138() {
		const mtlx::LoadResult r = Load("mapping_upgrade_138.mtlx");
		const MaterialGraph& g = Material(r, "M_mapping_upgrade_138").graph;
		// The swizzle became an extract (1.39), and normalmap lost its space input.
		Require(GetNodeDef(g.body.nodes[FindNode(g, "NG_upgrade/rough")].def).op == Op::Extract, "swizzle not upgraded to extract");
		// The same material written in 1.39 loads to the same graph.
		const mtlx::LoadResult same = mtlx::LoadString(Libs(), R"(<?xml version="1.0"?>
<materialx version="1.39" colorspace="lin_rec709_scene">
  <nodegraph name="NG_upgrade">
    <texcoord name="uv" type="vector2" />
    <image name="orm" type="color3">
      <input name="file" type="filename" value="textures/upgrade_orm.png" />
      <input name="texcoord" type="vector2" nodename="uv" />
    </image>
    <extract name="rough" type="float">
      <input name="in" type="color3" nodename="orm" />
      <input name="index" type="integer" value="1" />
    </extract>
    <image name="nmap_tex" type="vector3">
      <input name="file" type="filename" value="textures/upgrade_normal.png" />
      <input name="texcoord" type="vector2" nodename="uv" />
    </image>
    <normalmap name="nmap" type="vector3">
      <input name="in" type="vector3" nodename="nmap_tex" />
    </normalmap>
    <output name="roughness" type="float" nodename="rough" />
    <output name="normal" type="vector3" nodename="nmap" />
  </nodegraph>
  <standard_surface name="shader" type="surfaceshader">
    <input name="specular_roughness" type="float" nodegraph="NG_upgrade" output="roughness" />
    <input name="normal" type="vector3" nodegraph="NG_upgrade" output="normal" />
  </standard_surface>
  <surfacematerial name="M_mapping_upgrade_138" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="shader" />
  </surfacematerial>
</materialx>)");
		const MaterialGraph& g139 = Material(same, "M_mapping_upgrade_138").graph;
		Require(DumpMaterialGraph(g) == DumpMaterialGraph(g139), "the 1.38 document differs from its 1.39 form:\n" + DumpMaterialGraph(g) + "\n---\n" + DumpMaterialGraph(g139));
	}

	// --- Kinds, custom nodes, standard surfaces ---

	void TestKindsAndCustomNodes() {
		{
			const mtlx::LoadResult r = Load("mix3_kinds.mtlx");
			const MaterialGraph& g = Material(r, "M_mix3_kinds").graph;
			const KindSchemaId id = FindKindSchema("br_external_diffuse");
			Require(id != kInvalid && GetKindSchema(id).kind == static_cast<ClosureKind>(16), "the document's kind schema is not registered");
			Require(GetKindSchema(id).inputs[GetKindSchema(id).InputIndex("albedo")].role == KindInputRole::DiffuseAlbedo, "albedo role");
			const ReferenceMaterial m = Evaluate(g);
			std::multiset<uint32_t> kinds;
			for (const NormalFormClosure& c : m.form.closures) {
				kinds.insert(static_cast<uint32_t>(c.parameters.kind));
			}
			Require(kinds == std::multiset<uint32_t>{ 0u, 1u, 16u }, "mix3 kinds: Slab, Fuzz and the registered kind");
			// Loading again reuses the registered schema.
			Require(!Material(Load("mix3_kinds.mtlx"), "M_mix3_kinds", true).proxy, "a second load");
		}
		{
			// One kind, one schema (stage 4e): a document's definition of a kind derives the schema the kind's module registers
			// (RegisteredKindSchema), roles, record indices and defaults included; a document that differs is an error.
			const auto document = [](const char* sigmaDefault) {
				return std::string(R"(<?xml version="1.0"?>
<materialx version="1.39">
  <nodedef name="ND_br_mtlx_tinted" node="br_mtlx_tinted" nodegroup="pbr">
    <input name="diffuse_albedo" type="color3" value="0.8, 0.8, 0.8" />
    <input name="f0" type="color3" value="0.04, 0.04, 0.04" />
    <input name="f90" type="color3" value="1.0, 1.0, 1.0" />
    <input name="roughness" type="float" value="0.5" />
    <input name="diffuse_roughness" type="float" value="0.0" />
    <input name="emission" type="color3" value="0.0, 0.0, 0.0" />
    <input name="normal" type="vector3" defaultgeomprop="Nworld" />
    <input name="sigma" type="float" value=")") + sigmaDefault + R"(" />
    <input name="tint" type="color3" value="1.0, 1.0, 1.0" />
    <output name="out" type="brsurface" />
  </nodedef>
  <br_mtlx_tinted name="tinted" type="brsurface">
    <input name="diffuse_albedo" type="color3" value="0.5, 0.4, 0.3" />
    <input name="tint" type="color3" value="0.2, 0.9, 0.6" />
  </br_mtlx_tinted>
  <br_material name="M" type="material">
    <input name="surface" type="brsurface" nodename="tinted" />
  </br_material>
</materialx>)";
			};
			Require(!Material(mtlx::LoadString(Libs(), document("0.5")), "M", true).proxy, "the document's kind definition loads");
			const KindSchemaId id = FindKindSchema("br_mtlx_tinted");
			Require(id != kInvalid && id == FindKindSchema(static_cast<ClosureKind>(18)), "the document registered the kind's schema");
			const KindSchema module = RegisteredKindSchema(*FindClosureKind("MTLX_TINTED"));
			Require(SameKindSchema(GetKindSchema(id), module), "the document's schema is the one the module registers");
			Require(module.inputs[module.InputIndex("tint")].role == KindInputRole::Record && module.inputs[module.InputIndex("tint")].recordIndex == 1 &&
						KindRecordComponents(module) == 4,
				"sigma and tint are the record, four floats");
			const std::vector<double> padded = KindRecordValues(module, std::vector<double>{ 0.25, 0.5 });
			Require(padded == std::vector<double>{ 0.25, 0.5, 1.0, 1.0 }, "missing record components take the inputs' defaults");
			Require(Material(mtlx::LoadString(Libs(), document("0.3")), "M", true).proxy, "a document with another default is an error");
		}
		{
			// An extension node (OP8.1): a document's br_ext_* definition derives the schema the kind's module registers.
			const auto document = [](const char* amountDefault) {
				return std::string(R"(<?xml version="1.0"?>
<materialx version="1.39">
  <nodedef name="ND_br_ext_mtlx_sheen" node="br_ext_mtlx_sheen" nodegroup="pbr">
    <input name="in" type="brsurface" />
    <input name="amount" type="float" value=")") + amountDefault + R"(" />
    <output name="out" type="brsurface" />
  </nodedef>
  <br_slab name="slab" type="brsurface">
    <input name="roughness" type="float" value="0.3" />
  </br_slab>
  <br_ext_mtlx_sheen name="sheen" type="brsurface">
    <input name="in" type="brsurface" nodename="slab" />
    <input name="amount" type="float" value="0.25" />
  </br_ext_mtlx_sheen>
  <br_material name="M" type="material">
    <input name="surface" type="brsurface" nodename="sheen" />
  </br_material>
</materialx>)";
			};
			const mtlx::LoadResult r = mtlx::LoadString(Libs(), document("0.5"));
			const MaterialGraph& g = Material(r, "M").graph;
			const ExtensionSchemaId id = FindExtensionSchema("br_ext_mtlx_sheen");
			Require(id != kInvalid && GetExtensionSchema(id).kind == static_cast<ExtensionKind>(24), "the document registered the extension's schema");
			Require(SameExtensionSchema(GetExtensionSchema(id), RegisteredExtensionSchema(*FindExtensionKind("MTLX_SHEEN"))), "the module's schema");
			const NodeId sheen = FindNode(g, "sheen");
			Require(g.body.nodes[sheen].cls == NodeClass::Extension, "an extension node");
			const ReferenceMaterial m = Evaluate(g);
			Require(m.closures.size() == 1 && m.closures[0].extensions.size() == 1 && m.closures[0].extensions[0].payload[0] == double(0.25f),
				"the extension's payload is the model's of the document's amount");
			Require(Material(mtlx::LoadString(Libs(), document("0.4")), "M", true).proxy, "a document with another default is an error");
		}
		{
			const mtlx::LoadResult r = Load("custom_node.mtlx");
			const MaterialGraph& g = Material(r, "M_custom_node").graph;
			Require(g.customDefs.size() == 1, "one custom definition");
			const CustomNodeDef& d = g.customDefs[0];
			Require(d.hlslFile == "FixtureShaders/fixtureBrick.hlsli" && d.hlslFunction == "FixtureBrick" && d.outputs.size() == 2, "brick definition");
			// Its unset texcoord reads UV set 0 (the definition's defaultgeomprop).
			const NodeId bricks = FindNode(g, "bricks");
			const NodeId uv = PortOfInput(g, bricks, "texcoord").node;
			Require(GetNodeDef(g.body.nodes[uv].def).op == Op::Texcoord, "custom texcoord is not UV0");
		}
		{
			// A custom surface node (OP7.2): brshape on the node definition, a brsurface output.
			const mtlx::LoadResult r = Load("custom_surface.mtlx");
			const MaterialGraph& g = Material(r, "M_custom_surface").graph;
			const CustomNodeDef& d = g.customDefs.at(0);
			Require(d.IsSurface() && d.surface == *ParseSurfaceShape("slab+glint") && d.hlslFunction == "FixtureStripes"
					&& d.derivative == DerivativeRule::Passthrough && d.derivativeInput == "position",
				"custom surface definition (brshape, brderivative)");
		}
		{
			const mtlx::LoadResult r = Load("pom_texture_handle.mtlx");
			const MaterialGraph& g = Material(r, "M_pom_texture_handle").graph;
			const CustomNodeDef& d = g.customDefs.at(0);
			Require(d.pure && d.derivative == DerivativeRule::Passthrough && d.derivativeInput == "texcoord", "brpure, brderivative");
			Require(d.requirements == std::vector<std::string>{ "view_tangent" } && d.stages == kSliceSurface, "brrequires, brstages");
			const NodeId pom = FindNode(g, "NG_pom/pom");
			Require(LiteralOf(g, pom, "heightmap").s == "textures/pom_height.png" && LiteralOf(g, pom, "steps").i == 24, "pom arguments");
		}
	}

	// OP9.5's T1 for the surface functions: gltf_pbr and open_pbr_surface documents, through brlib's functions written in MaterialX,
	// give the closures of the C++ library built from the same values: BuildGltfMaterial (which calls the same glTF functions,
	// through the generated table) and br_openpbr_surface (its own C++ body, with OpenPBR's F0 rule stated in C++). Constants
	// only, so both evaluate the same numbers.
	// A KHR_texture_procedurals graph that reads an image and its MaterialX twin (the gltf-extensions scenario's
	// procedural_images row) evaluate alike: place2d's values, the image's colour space and the tint.
	void TestProceduralImageTwin() {
		const auto input = [](std::string name, std::string type, std::vector<double> value, int32_t node = -1) {
			ProceduralInput in;
			in.name = std::move(name);
			in.type = std::move(type);
			in.node = node;
			in.hasValue = node < 0;
			in.value = std::move(value);
			return in;
		};
		for (const auto& [scale, rotate, tint] : { std::tuple{ std::array{ 1.0, 1.0 }, 0.0, std::array{ 1.0, 1.0, 1.0 } },
				 std::tuple{ std::array{ 0.5, 0.25 }, 0.0, std::array{ 1.0, 0.6, 0.4 } }, std::tuple{ std::array{ 0.5, 0.5 }, 30.0, std::array{ 0.5, 0.8, 1.0 } } }) {
			const auto text = [](auto... v) {
				std::string s;
				((s += (s.empty() ? "" : ", ") + std::to_string(v)), ...);
				return s;
			};
			const std::string xml = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <nodegraph name="NG">
    <texcoord name="N_uv" type="vector2"><input name="index" type="integer" value="0" /></texcoord>
    <place2d name="N_place" type="vector2">
      <input name="texcoord" type="vector2" nodename="N_uv" />
      <input name="scale" type="vector2" value=")" + text(scale[0], scale[1]) + R"(" />
      <input name="rotate" type="float" value=")" + text(rotate) + R"(" />
      <input name="offset" type="vector2" value="0.125, 0" />
    </place2d>
    <image name="N_image" type="color3">
      <input name="file" type="filename" value="checker.png" colorspace="srgb_texture" />
      <input name="texcoord" type="vector2" nodename="N_place" />
    </image>
    <multiply name="N_tint" type="color3">
      <input name="in1" type="color3" nodename="N_image" />
      <input name="in2" type="color3" value=")" + text(tint[0], tint[1], tint[2]) + R"(" />
    </multiply>
    <output name="out" type="color3" nodename="N_tint" />
  </nodegraph>
  <gltf_pbr name="S" type="surfaceshader">
    <input name="base_color" type="color3" nodegraph="NG" output="out" />
    <input name="metallic" type="float" value="0" />
    <input name="roughness" type="float" value="0.35" />
  </gltf_pbr>
  <surfacematerial name="M" type="material"><input name="surfaceshader" type="surfaceshader" nodename="S" /></surfacematerial>
</materialx>
)";
			ProceduralGraph p;
			p.name = "NG";
			p.type = "color3";
			ProceduralNode tintNode{ "N_tint", "multiply", "color3", "", { input("in1", "color3", {}, 1), input("in2", "color3", { tint[0], tint[1], tint[2] }) }, {} };
			ProceduralNode image{ "N_image", "image", "color3", "", { input("file", "filename", {}), input("texcoord", "vector2", {}, 2) }, {} };
			image.inputs[0].text = "checker.png";
			image.inputs[0].colorspace = "srgb_texture";
			ProceduralNode place{ "N_place", "place2d", "vector2", "", { input("texcoord", "vector2", {}, 3), input("scale", "vector2", { scale[0], scale[1] }),
				input("rotate", "float", { rotate }), input("offset", "vector2", { 0.125, 0.0 }) }, {} };
			ProceduralNode uv{ "N_uv", "texcoord", "vector2", "", { input("index", "integer", { 0.0 }) }, {} };
			p.nodes = { tintNode, image, place, uv };
			ProceduralOutput o;
			o.name = "out";
			o.type = "color3";
			o.node = 0;
			p.outputs = { o };
			library::GltfMaterialArguments g;
			g.name = "gltf";
			g.vertexColor = false;
			g.metallicFactor = 0.0;
			g.roughnessFactor = 0.35;
			g.procedurals = { p };
			g.baseColorTexture.procedural = 0;
			const mtlx::LoadResult r = mtlx::LoadString(Libs(), xml);
			const MaterialGraph fromGltf = library::BuildGltfMaterial(g);
			for (const auto& [u, v] : { std::pair{ 0.25, 0.8 }, std::pair{ 0.7, 0.1 }, std::pair{ 0.45, 0.55 } }) {
				ReferenceInputs in = Inputs();
				in.sample.values["uv0"] = Value::Vector2(u, v);
				in.texels = [](const TextureQuery& q) -> std::optional<std::array<double, 4>> {
					return std::array<double, 4>{ q.uv[0] - std::floor(q.uv[0]), q.uv[1] - std::floor(q.uv[1]), 0.5, 1.0 };
				};
				const slab::Vec3 a = Evaluate(Material(r, "M").graph, in).form.closures.at(0).parameters.diffuseAlbedo;
				const slab::Vec3 b = Evaluate(fromGltf, in).form.closures.at(0).parameters.diffuseAlbedo;
				const std::string what = "rotate " + text(rotate) + " at (" + text(u, v) + "): MaterialX (" + text(a.x, a.y, a.z) + "), glTF (" + text(b.x, b.y, b.z) + ")";
				Require(std::abs(a.x - b.x) < 1e-6 && std::abs(a.y - b.y) < 1e-6 && std::abs(a.z - b.z) < 1e-6, what);
				std::printf("    %s\n", what.c_str());
			}
		}
	}

	void TestSurfaceFunctions() {
		// Closures in a canonical order (the normal form's order follows node order, which the two builds need not share).
		const auto sorted = [](ReferenceMaterial m) {
			std::sort(m.form.closures.begin(), m.form.closures.end(), [](const auto& x, const auto& y) {
				return std::tuple(static_cast<uint32_t>(x.parameters.kind), x.parameters.hasMedium, x.weight) <
					std::tuple(static_cast<uint32_t>(y.parameters.kind), y.parameters.hasMedium, y.weight);
			});
			return m;
		};
		const auto compare = [&](const ReferenceMaterial& unsortedA, const ReferenceMaterial& unsortedB, const std::string& what) {
			const ReferenceMaterial a = sorted(unsortedA);
			const ReferenceMaterial b = sorted(unsortedB);
			Require(a.form.closures.size() == b.form.closures.size(), what + ": closure count " + std::to_string(a.form.closures.size()) + " against " +
				std::to_string(b.form.closures.size()));
			const auto near = [](double x, double y) { return std::abs(x - y) <= 1e-9 * (1.0 + std::abs(y)); };
			const auto near3 = [&](const slab::Vec3& x, const slab::Vec3& y) { return near(x.x, y.x) && near(x.y, y.y) && near(x.z, y.z); };
			for (size_t i = 0; i < a.form.closures.size(); ++i) {
				const slab::SlabParameters& p = a.form.closures[i].parameters;
				const slab::SlabParameters& q = b.form.closures[i].parameters;
				const std::string at = what + " closure " + std::to_string(i) + ": ";
				Require(p.kind == q.kind && p.hasMedium == q.hasMedium, at + "kind or medium");
				Require(near3(p.diffuseAlbedo, q.diffuseAlbedo) && near3(p.f0, q.f0) && near3(p.f90, q.f90), at + "albedo, F0 or F90");
				Require(near(p.roughness, q.roughness) && near(p.diffuseRoughness, q.diffuseRoughness) && near3(p.emission, q.emission), at + "roughness or emission");
				Require(near3(p.mediumTransmittance, q.mediumTransmittance), at + "medium");
				Require(near(a.form.closures[i].weight, b.form.closures[i].weight), at + "weight");
			}
		};
		{
			const mtlx::LoadResult r = mtlx::LoadString(Libs(), R"(<?xml version="1.0"?>
<materialx version="1.39">
  <gltf_pbr name="s" type="surfaceshader">
    <input name="base_color" type="color3" value="0.7, 0.5, 0.3" />
    <input name="metallic" type="float" value="0.4" />
    <input name="roughness" type="float" value="0.35" />
    <input name="specular" type="float" value="0.8" />
    <input name="specular_color" type="color3" value="1.5, 0.9, 0.5" />
    <input name="ior" type="float" value="1.7" />
    <input name="emissive" type="color3" value="0.1, 0.2, 0.3" />
    <input name="emissive_strength" type="float" value="4.0" />
    <input name="clearcoat" type="float" value="0.6" />
    <input name="clearcoat_roughness" type="float" value="0.15" />
    <input name="sheen_color" type="color3" value="0.5, 0.4, 0.3" />
    <input name="sheen_roughness" type="float" value="0.45" />
  </gltf_pbr>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="s" />
  </surfacematerial>
</materialx>
)");
			library::GltfMaterialArguments g;
			g.name = "gltf";
			g.baseColorFactor = { 0.7, 0.5, 0.3, 1.0 };
			g.vertexColor = false;
			g.metallicFactor = 0.4;
			g.roughnessFactor = 0.35;
			g.specularFactor = 0.8;
			g.specularColorFactor = { 1.5, 0.9, 0.5 };
			g.ior = 1.7;
			g.emissiveFactor = { 0.1, 0.2, 0.3 };
			g.emissiveStrength = 4.0;
			g.clearcoat = true;
			g.clearcoatFactor = 0.6;
			g.clearcoatRoughnessFactor = 0.15;
			g.sheen = true;
			g.sheenColorFactor = { 0.5, 0.4, 0.3 };
			g.sheenRoughnessFactor = 0.45;
			const ReferenceInputs white = Inputs(nullptr, { 1.0, 1.0, 1.0, 1.0 }); // absent textures (the library's empty files) read white
			compare(Evaluate(Material(r, "M").graph, white), Evaluate(library::BuildGltfMaterial(g), white), "gltf_pbr");
		}
		{
			const mtlx::LoadResult r = mtlx::LoadString(Libs(), R"(<?xml version="1.0"?>
<materialx version="1.39">
  <open_pbr_surface name="s" type="surfaceshader">
    <input name="base_weight" type="float" value="0.9" />
    <input name="base_color" type="color3" value="0.6, 0.5, 0.4" />
    <input name="base_metalness" type="float" value="0.3" />
    <input name="base_diffuse_roughness" type="float" value="0.2" />
    <input name="specular_weight" type="float" value="0.8" />
    <input name="specular_color" type="color3" value="0.9, 1.0, 0.8" />
    <input name="specular_roughness" type="float" value="0.4" />
    <input name="specular_ior" type="float" value="1.7" />
    <input name="emission_luminance" type="float" value="2.0" />
    <input name="emission_color" type="color3" value="0.3, 0.2, 0.1" />
    <input name="coat_weight" type="float" value="0.5" />
    <input name="coat_color" type="color3" value="0.81, 0.64, 0.49" />
    <input name="coat_roughness" type="float" value="0.2" />
    <input name="coat_ior" type="float" value="1.6" />
    <input name="fuzz_weight" type="float" value="0.25" />
    <input name="fuzz_color" type="color3" value="0.7, 0.6, 0.5" />
    <input name="fuzz_roughness" type="float" value="0.55" />
  </open_pbr_surface>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="s" />
  </surfacematerial>
</materialx>
)");
			library::OpenPBRSurfaceArguments a;
			a.name = "openpbr";
			a.vertexColor = false;
			a.baseColor = { 0.6 * 0.9, 0.5 * 0.9, 0.4 * 0.9 };
			a.metalness = 0.3;
			a.diffuseRoughness = 0.2;
			const double f = (1.7 - 1.0) / (1.7 + 1.0);
			const double dielectric = std::min(f * f * 0.8, 0.9999);
			a.dielectricF0 = { 0.9 * dielectric, 1.0 * dielectric, 0.8 * dielectric };
			a.metalF0Scale = 0.8;
			// OP10.2: the metal's edge tint (specular_color) and, under the coat, the dielectric's IOR relative to the coat's.
			a.metalEdgeTint = std::array<double, 3>{ 0.9, 1.0, 0.8 };
			const double g = (1.7 / 1.6 - 1.0) / (1.7 / 1.6 + 1.0);
			const double underCoat = std::min(g * g * 0.8, 0.9999);
			a.dielectricF0UnderCoat = std::array<double, 3>{ 0.9 * underCoat, 1.0 * underCoat, 0.8 * underCoat };
			a.roughness = 0.4;
			a.emission = { 0.6, 0.4, 0.2 };
			a.coat = true;
			a.coatWeight = 0.5;
			a.coatColor = { 0.81, 0.64, 0.49 };
			a.coatRoughness = 0.2;
			a.coatIor = 1.6;
			a.fuzz = true;
			a.fuzzWeight = 0.25;
			a.fuzzColor = { 0.7, 0.6, 0.5 };
			a.fuzzRoughness = 0.55;
			const ReferenceInputs white = Inputs(nullptr, { 1.0, 1.0, 1.0, 1.0 });
			compare(Evaluate(Material(r, "M").graph, white), Evaluate(library::BuildOpenPBRSurface(a), white), "open_pbr_surface");
		}
		{
			// KHR_texture_procedurals (OP9.5c): the extension's checkerboard as a glTF procedural on the base colour equals the same
			// graph as a MaterialX node graph on gltf_pbr's base_color, at cells of both parities.
			const mtlx::LoadResult r = mtlx::LoadString(Libs(), R"(<?xml version="1.0"?>
<materialx version="1.39">
  <nodegraph name="NG_checker">
    <input name="uvtiling" type="vector2" value="8, 8" />
    <input name="color1" type="color3" value="1, 0.094118, 0.031373" />
    <input name="color2" type="color3" value="0.035294, 0.090196, 0.878431" />
    <texcoord name="N_uv" type="vector2"><input name="index" type="integer" value="0" /></texcoord>
    <multiply name="N_mult" type="vector2"><input name="in1" type="vector2" nodename="N_uv" /><input name="in2" type="vector2" interfacename="uvtiling" /></multiply>
    <subtract name="N_sub" type="vector2"><input name="in1" type="vector2" nodename="N_mult" /><input name="in2" type="vector2" value="0, 0" /></subtract>
    <floor name="N_floor" type="vector2"><input name="in" type="vector2" nodename="N_sub" /></floor>
    <dotproduct name="N_dot" type="float"><input name="in1" type="vector2" nodename="N_floor" /><input name="in2" type="vector2" value="1, 1" /></dotproduct>
    <modulo name="N_mod" type="float"><input name="in1" type="float" nodename="N_dot" /><input name="in2" type="float" value="2" /></modulo>
    <mix name="N_mix" type="color3"><input name="fg" type="color3" interfacename="color1" /><input name="bg" type="color3" interfacename="color2" /><input name="mix" type="float" nodename="N_mod" /></mix>
    <output name="out" type="color3" nodename="N_mix" />
  </nodegraph>
  <gltf_pbr name="s" type="surfaceshader">
    <input name="base_color" type="color3" nodegraph="NG_checker" output="out" />
    <input name="metallic" type="float" value="0" />
    <input name="roughness" type="float" value="0.5" />
  </gltf_pbr>
  <surfacematerial name="M" type="material">
    <input name="surfaceshader" type="surfaceshader" nodename="s" />
  </surfacematerial>
</materialx>
)");
			const auto value = [](std::string name, std::string type, std::vector<double> v) {
				slab::mg::ProceduralInput in;
				in.name = std::move(name);
				in.type = std::move(type);
				in.hasValue = true;
				in.value = std::move(v);
				return in;
			};
			const auto link = [](std::string name, std::string type, int32_t node, std::string interfaceName = {}) {
				slab::mg::ProceduralInput in;
				in.name = std::move(name);
				in.type = std::move(type);
				in.node = node;
				in.interfaceName = std::move(interfaceName);
				return in;
			};
			const auto node = [](std::string name, std::string nodetype, std::string type, std::vector<slab::mg::ProceduralInput> inputs) {
				slab::mg::ProceduralNode n;
				n.name = std::move(name);
				n.nodetype = std::move(nodetype);
				n.type = std::move(type);
				n.inputs = std::move(inputs);
				return n;
			};
			slab::mg::ProceduralGraph checker;
			checker.name = "NG_checker";
			checker.type = "color3";
			checker.inputs = { value("uvtiling", "vector2", { 8.0, 8.0 }), value("color1", "color3", { 1.0, 0.094118, 0.031373 }),
				value("color2", "color3", { 0.035294, 0.090196, 0.878431 }) };
			checker.nodes = {
				node("N_mix", "mix", "color3", { link("fg", "color3", -1, "color1"), link("bg", "color3", -1, "color2"), link("mix", "float", 5) }),
				node("N_dot", "dotproduct", "float", { link("in1", "vector2", 4), value("in2", "vector2", { 1.0, 1.0 }) }),
				node("N_mult", "multiply", "vector2", { link("in1", "vector2", 6), link("in2", "vector2", -1, "uvtiling") }),
				node("N_sub", "subtract", "vector2", { link("in1", "vector2", 2), value("in2", "vector2", { 0.0, 0.0 }) }),
				node("N_floor", "floor", "vector2", { link("in", "vector2", 3) }),
				node("N_mod", "modulo", "float", { link("in1", "float", 1), value("in2", "float", { 2.0 }) }),
				node("N_uv", "texcoord", "vector2", { value("index", "integer", { 0.0 }) }),
			};
			slab::mg::ProceduralOutput out;
			out.name = "out";
			out.type = "color3";
			out.node = 0;
			checker.outputs = { out };
			library::GltfMaterialArguments g;
			g.name = "gltf procedural";
			g.vertexColor = false;
			g.metallicFactor = 0.0;
			g.roughnessFactor = 0.5;
			g.procedurals = { checker };
			g.baseColorTexture.procedural = 0;
			for (const auto& [u, v] : { std::pair{ 0.25, 0.8 }, std::pair{ 0.31, 0.72 }, std::pair{ 0.19, 0.19 } }) {
				ReferenceInputs in = Inputs(nullptr, { 1.0, 1.0, 1.0, 1.0 });
				in.sample.values["uv0"] = Value::Vector2(u, v);
				compare(Evaluate(Material(r, "M").graph, in), Evaluate(library::BuildGltfMaterial(g), in), "KHR_texture_procedurals at " + std::to_string(u) + ", " + std::to_string(v));
			}
		}
	}

	// OP10.3: br_haze is two slabs sharing F0, the haze at (1 - spread) r + spread and weight specular_haze; br_haze_gloss maps
	// Barla et al. 2018's inputs onto it (HDRP StackLit's HazeMapping; the expected values from its formulas in double).
	void TestHaze() {
		const auto load = [](const std::string& node, const std::string& inputs) {
			const std::string text = "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n  <" + node + " name=\"S\" type=\"brsurface\">\n"
				"    <input name=\"diffuse_albedo\" type=\"color3\" value=\"0.6, 0.45, 0.3\" />\n"
				"    <input name=\"f0\" type=\"color3\" value=\"0.04, 0.04, 0.04\" />\n"
				"    <input name=\"roughness\" type=\"float\" value=\"0.35\" />\n" + inputs + "  </" + node + ">\n"
				"  <br_material name=\"M\" type=\"material\"><input name=\"surface\" type=\"brsurface\" nodename=\"S\" /></br_material>\n</materialx>";
			return Evaluate(Material(mtlx::LoadString(Libs(), text), "M").graph);
		};
		const auto byRoughness = [](const ReferenceMaterial& m, double roughness) -> const auto& {
			for (const auto& c : m.form.closures)
				if (std::abs(c.parameters.roughness - roughness) < 1e-6) return c;
			throw std::runtime_error("haze: no closure at roughness " + std::to_string(roughness));
		};
		{
			const ReferenceMaterial m = load("br_haze", "    <input name=\"specular_haze\" type=\"float\" value=\"0.25\" />\n"
				"    <input name=\"specular_haze_spread\" type=\"float\" value=\"0.6\" />\n");
			Require(m.form.closures.size() == 2, "br_haze: core and haze");
			const auto& core = byRoughness(m, 0.35);
			const auto& haze = byRoughness(m, 0.4 * 0.35 + 0.6);
			RequireNear(core.weight, 0.75, 1e-6, "br_haze: the core's share");
			RequireNear(haze.weight, 0.25, 1e-6, "br_haze: the haze's share");
			RequireNear(haze.parameters.f0.x, 0.04, 1e-6, "br_haze: F0 shared");
			RequireNear(haze.parameters.diffuseAlbedo.y, 0.45, 1e-6, "br_haze: the diffuse shared");
		}
		{
			const ReferenceMaterial m = load("br_haze_gloss", "    <input name=\"haziness\" type=\"float\" value=\"0.5\" />\n"
				"    <input name=\"haze_extent\" type=\"float\" value=\"2\" />\n");
			const double rc = 0.04, r = 0.35, an = r * r, aw = (std::min)(an * 3.0, 1.0), p = (an / aw) * (an / aw);
			const double b = 2.0 * (rc * (1.0 - 10.0) + 10.0 * p), u = (b - std::sqrt(b * b - 4.0 * (b - 1.0) * rc)) / (2.0 * (b - 1.0));
			const double kh = 20.0 * (1.0 - u) * u * 0.5 / ((1.0 - u) * (1.0 - u) + 20.0 * (1.0 - u) * u + u * u);
			const double rmax = rc + (1.0 - p) * kh;
			Require(m.form.closures.size() == 2, "br_haze_gloss: core and haze");
			const auto& core = byRoughness(m, 0.35);
			const auto& haze = byRoughness(m, std::sqrt(aw));
			RequireNear(haze.weight, kh / rmax, 1e-5, "br_haze_gloss: the haze's share");
			RequireNear(core.parameters.f0.x, rmax, 1e-5, "br_haze_gloss: F0 r_max");
			std::printf("br_haze_gloss (haziness 0.5, extent 2, F0 0.04, r 0.35): F0 %.4f, haze share %.4f at roughness %.4f\n", rmax, kh / rmax, std::sqrt(aw));
		}
	}

	void TestStandardSurfaces() {
		const auto closures = [](std::string_view fixture, std::string_view material) {
			const mtlx::LoadResult r = Load(fixture);
			const ReferenceMaterial m = Evaluate(Material(r, material).graph);
			return m;
		};
		{
			const ReferenceMaterial m = closures("std_open_pbr_surface.mtlx", "M_open_pbr_surface");
			Require(m.form.closures.size() == 3, "open_pbr: base, coat, fuzz"); // coat 0.3, fuzz 0.2
		}
		{
			const ReferenceMaterial m = closures("std_standard_surface.mtlx", "M_standard_surface");
			Require(m.form.closures.size() == 3, "standard_surface: base, coat, sheen");
		}
		{
			const mtlx::LoadResult r = Load("std_gltf_pbr.mtlx");
			const MaterialGraph& g = Material(r, "M_gltf_pbr").graph;
			Require(g.outputs.occlusion.Valid() && g.outputs.alphaMode == mg::AlphaMode::Opaque, "gltf_pbr outputs");
			Require(Evaluate(g).form.closures.size() == 3, "gltf_pbr: base, clearcoat, sheen");
		}
		{
			const mtlx::LoadResult r = Load("std_usd_preview_surface.mtlx");
			const MaterialGraph& g = Material(r, "M_usd_preview_surface").graph;
			Require(g.outputs.alphaMode == mg::AlphaMode::Mask && g.outputs.coverage.Valid() && g.outputs.alphaCutoff.Valid(), "UsdPreviewSurface opacity threshold");
			const ReferenceMaterial m = Evaluate(g);
			RequireNear(m.alphaCutoff, 0.5, 1e-12, "cutoff");
			RequireNear(m.coverage, 1.0, 1e-12, "coverage: the texture's alpha");
			Require(m.form.closures.size() == 2, "UsdPreviewSurface: base, clearcoat");
		}
	}

	// --- Material networks (OP9.6): a UsdShade network of MaterialX nodes, walked through the node table ---

	// A network's graph against the equivalent document's: the same program (identity), the same instance values and bindings,
	// and the same evaluation at a sample.
	void RequireSameMaterial(const MaterialGraph& a, const MaterialGraph& b, const std::string& what) {
		const mg::CompileResult ca = mg::CompileMaterial(a, Providers());
		const mg::CompileResult cb = mg::CompileMaterial(b, Providers());
		Require(ca.program && cb.program, what + ": both compile");
		Require(ca.program->hash == cb.program->hash, what + ": program identity");
		Require(ca.instance.values.size() == cb.instance.values.size(), what + ": instance values");
		for (size_t i = 0; i < ca.instance.values.size(); ++i) {
			for (uint32_t c = 0; c < 16; ++c) {
				RequireNear(ca.instance.values[i].f[c], cb.instance.values[i].f[c], 0.0, what + ": instance value " + std::to_string(i));
			}
		}
		Require(ca.instance.block == cb.instance.block, what + ": constant block");
		Require(ca.instance.bindings.size() == cb.instance.bindings.size(), what + ": bindings");
		const ReferenceMaterial ea = Evaluate(a), eb = Evaluate(b);
		Require(ea.form.closures.size() == eb.form.closures.size(), what + ": closures");
		RequireNear(ea.coverage, eb.coverage, 1e-12, what + ": coverage");
	}

	void TestNetworks() {
		using mg::ProceduralGraph;
		using mg::ProceduralInput;
		using mg::ProceduralNode;
		const auto value = [](std::string name, std::string type, std::vector<double> v) {
			ProceduralInput in;
			in.name = std::move(name);
			in.type = std::move(type);
			in.hasValue = true;
			in.value = std::move(v);
			return in;
		};
		const auto text = [](std::string name, std::string type, std::string t, std::string colorspace = {}) {
			ProceduralInput in;
			in.name = std::move(name);
			in.type = std::move(type);
			in.hasValue = true;
			in.text = std::move(t);
			in.colorspace = std::move(colorspace);
			return in;
		};
		const auto link = [](std::string name, std::string type, int32_t node, std::string output = {}) {
			ProceduralInput in;
			in.name = std::move(name);
			in.type = std::move(type);
			in.node = node;
			in.output = std::move(output);
			return in;
		};
		const auto node = [](std::string name, std::string nodedef, std::vector<ProceduralInput> inputs) {
			ProceduralNode n;
			n.name = std::move(name);
			n.nodedef = std::move(nodedef);
			n.inputs = std::move(inputs);
			return n;
		};
		const auto document = [](const std::string& body) {
			const mtlx::LoadResult r = mtlx::LoadString(Libs(), "<?xml version=\"1.0\"?>\n<materialx version=\"1.39\">\n" + body +
				"  <surfacematerial name=\"M\" type=\"material\">\n    <input name=\"surfaceshader\" type=\"surfaceshader\" nodename=\"S\" />\n"
				"  </surfacematerial>\n</materialx>\n");
			Require(!r.HasErrors(), "network document loads");
			return Material(r, "M").graph;
		};
		const auto walk = [](const ProceduralGraph& network, uint32_t shader) {
			const std::string check = mg::CheckSurfaceNetwork(network, shader);
			Require(check.empty(), "network checks: " + check);
			mg::MaterialGraphBuilder b("network");
			mg::BuildSurfaceNetwork(b, network, shader);
			return b.Build();
		};

		// Each shader with no inputs set: every default the table holds against MaterialX's definition (standard_surface in both
		// versions).
		for (const auto& [nodedef, category, version] : { std::tuple{ "ND_open_pbr_surface_surfaceshader", "open_pbr_surface", "" },
				 std::tuple{ "ND_gltf_pbr_surfaceshader", "gltf_pbr", "" }, std::tuple{ "ND_UsdPreviewSurface_surfaceshader", "UsdPreviewSurface", "" },
				 std::tuple{ "ND_standard_surface_surfaceshader", "standard_surface", "" },
				 std::tuple{ "ND_standard_surface_surfaceshader_100", "standard_surface", " nodedef=\"ND_standard_surface_surfaceshader_100\"" } }) {
			ProceduralGraph network;
			network.name = category;
			network.nodes = { node("S", nodedef, {}) };
			RequireSameMaterial(walk(network, 0), document(std::string("  <") + category + " name=\"S\" type=\"surfaceshader\"" + version + " />\n"),
				std::string(nodedef) + " defaults");
		}
		// standard_surface with a coat and a sheen: the network as its document.
		{
			ProceduralGraph network;
			network.name = "standard";
			network.nodes = { node("S", "ND_standard_surface_surfaceshader",
				{ value("base_color", "color3", { 0.6, 0.3, 0.2 }), value("metalness", "float", { 0.25 }), value("specular_roughness", "float", { 0.4 }),
					value("coat", "float", { 0.7 }), value("coat_roughness", "float", { 0.05 }), value("sheen", "float", { 0.5 }),
					value("sheen_color", "color3", { 0.9, 0.8, 0.7 }) }) };
			const MaterialGraph a = walk(network, 0);
			const MaterialGraph b = document(R"(  <standard_surface name="S" type="surfaceshader">
    <input name="base_color" type="color3" value="0.6, 0.3, 0.2" />
    <input name="metalness" type="float" value="0.25" />
    <input name="specular_roughness" type="float" value="0.4" />
    <input name="coat" type="float" value="0.7" />
    <input name="coat_roughness" type="float" value="0.05" />
    <input name="sheen" type="float" value="0.5" />
    <input name="sheen_color" type="color3" value="0.9, 0.8, 0.7" />
  </standard_surface>
)");
			RequireSameMaterial(a, b, "standard_surface network");
			Require(Evaluate(a).form.closures.size() == 3, "standard_surface network: base, coat, sheen");
		}
		// UsdPreviewSurface (brlib's br_usd_preview_surface_*): a textured diffuse colour through a primvar's UV, a
		// connected normal, the specular workflow, the clearcoat, an opacity threshold.
		{
			ProceduralGraph network;
			network.name = "preview";
			network.nodes = {
				node("S", "ND_UsdPreviewSurface_surfaceshader",
					{ link("diffuseColor", "color3", 1), value("useSpecularWorkflow", "integer", { 1.0 }), value("specularColor", "color3", { 1.0, 0.7, 0.3 }),
						value("roughness", "float", { 0.25 }), link("normal", "vector3", 3), value("clearcoat", "float", { 0.5 }),
						value("clearcoatRoughness", "float", { 0.1 }), value("opacityThreshold", "float", { 0.5 }), link("opacity", "float", 4) }),
				node("I_color", "ND_image_color3", { text("file", "filename", "textures/albedo.png", "srgb_texture"), link("texcoord", "vector2", 2) }),
				node("I_uv", "ND_geompropvalue_vector2", { text("geomprop", "string", "st") }),
				node("I_normal", "ND_image_vector3", { text("file", "filename", "textures/normal.png"), link("texcoord", "vector2", 2) }),
				node("I_opacity", "ND_image_float", { text("file", "filename", "textures/mask.png"), link("texcoord", "vector2", 2) }),
			};
			const MaterialGraph a = walk(network, 0);
			const MaterialGraph b = document(R"(  <geompropvalue name="I_uv" type="vector2"><input name="geomprop" type="string" value="st" /></geompropvalue>
  <image name="I_color" type="color3"><input name="file" type="filename" value="textures/albedo.png" colorspace="srgb_texture" /><input name="texcoord" type="vector2" nodename="I_uv" /></image>
  <image name="I_normal" type="vector3"><input name="file" type="filename" value="textures/normal.png" /><input name="texcoord" type="vector2" nodename="I_uv" /></image>
  <image name="I_opacity" type="float"><input name="file" type="filename" value="textures/mask.png" /><input name="texcoord" type="vector2" nodename="I_uv" /></image>
  <UsdPreviewSurface name="S" type="surfaceshader">
    <input name="diffuseColor" type="color3" nodename="I_color" />
    <input name="useSpecularWorkflow" type="integer" value="1" />
    <input name="specularColor" type="color3" value="1, 0.7, 0.3" />
    <input name="roughness" type="float" value="0.25" />
    <input name="normal" type="vector3" nodename="I_normal" />
    <input name="clearcoat" type="float" value="0.5" />
    <input name="clearcoatRoughness" type="float" value="0.1" />
    <input name="opacityThreshold" type="float" value="0.5" />
    <input name="opacity" type="float" nodename="I_opacity" />
  </UsdPreviewSurface>
)");
			RequireSameMaterial(a, b, "UsdPreviewSurface network");
			Require(a.outputs.alphaMode == mg::AlphaMode::Mask, "UsdPreviewSurface network: a mask");
			Require(Evaluate(a).form.closures.size() == 2, "UsdPreviewSurface network: base, clearcoat");
		}
		// OpenPBR with a procedural (a checker from texcoord) and a primvar read (a float stream) driving the coat.
		{
			ProceduralGraph network;
			network.name = "openpbr";
			network.nodes = {
				node("S", "ND_open_pbr_surface_surfaceshader",
					{ link("base_color", "color3", 1), value("base_metalness", "float", { 0.0 }), value("specular_roughness", "float", { 0.35 }),
						link("coat_weight", "float", 4), value("coat_roughness", "float", { 0.05 }) }),
				node("N_mix", "ND_mix_color3", { value("bg", "color3", { 0.8, 0.1, 0.1 }), value("fg", "color3", { 0.9, 0.9, 0.9 }), link("mix", "float", 2) }),
				node("N_mod", "ND_modulo_float", { link("in1", "float", 3), value("in2", "float", { 2.0 }) }),
				node("N_floor", "ND_floor_float", { link("in", "float", 5) }),
				node("N_mask", "ND_geompropvalue_float", { text("geomprop", "string", "example.mask"), value("default", "float", { 0.0 }) }),
				node("N_u", "ND_extract_vector2", { link("in", "vector2", 6), value("index", "integer", { 0.0 }) }),
				node("N_uv", "ND_texcoord_vector2", { value("index", "integer", { 0.0 }) }),
			};
			const MaterialGraph a = walk(network, 0);
			const MaterialGraph b = document(R"(  <texcoord name="N_uv" type="vector2"><input name="index" type="integer" value="0" /></texcoord>
  <extract name="N_u" type="float"><input name="in" type="vector2" nodename="N_uv" /><input name="index" type="integer" value="0" /></extract>
  <floor name="N_floor" type="float"><input name="in" type="float" nodename="N_u" /></floor>
  <modulo name="N_mod" type="float"><input name="in1" type="float" nodename="N_floor" /><input name="in2" type="float" value="2" /></modulo>
  <mix name="N_mix" type="color3"><input name="bg" type="color3" value="0.8, 0.1, 0.1" /><input name="fg" type="color3" value="0.9, 0.9, 0.9" /><input name="mix" type="float" nodename="N_mod" /></mix>
  <geompropvalue name="N_mask" type="float"><input name="geomprop" type="string" value="example.mask" /><input name="default" type="float" value="0" /></geompropvalue>
  <open_pbr_surface name="S" type="surfaceshader">
    <input name="base_color" type="color3" nodename="N_mix" />
    <input name="base_metalness" type="float" value="0" />
    <input name="specular_roughness" type="float" value="0.35" />
    <input name="coat_weight" type="float" nodename="N_mask" />
    <input name="coat_roughness" type="float" value="0.05" />
  </open_pbr_surface>
)");
			RequireSameMaterial(a, b, "OpenPBR network");
			Require(a.functions.size() == b.functions.size() && a.functions.size() >= 2, "OpenPBR network: the base and coat functions");
		}
		// Refusals: an unknown shader input, a brlib node, a shader that is not one.
		{
			ProceduralGraph network;
			network.name = "refused";
			network.nodes = { node("S", "ND_open_pbr_surface_surfaceshader", { value("no_such_input", "float", { 1.0 }) }) };
			Require(mg::CheckSurfaceNetwork(network, 0).find("no_such_input") != std::string::npos, "unknown input refused");
			network.nodes = { node("S", "ND_mix_color3", {}) };
			Require(!mg::CheckSurfaceNetwork(network, 0).empty(), "a non-shader refused");
			network.nodes = { node("S", "ND_open_pbr_surface_surfaceshader", { link("base_color", "color3", 1) }), node("B", "ND_br_ior_f0_float", {}) };
			Require(!mg::CheckSurfaceNetwork(network, 0).empty(), "a brlib node refused");
		}
	}

	// --- Invalid documents ---

	void TestInvalid() {
		const std::filesystem::path dir = g_args.invalid;
		{
			const mtlx::LoadResult r = mtlx::LoadFile(Libs(), dir / "unknown_node.mtlx");
			const mtlx::LoadedMaterial& m = Material(r, "M_unknown_node", true);
			Require(m.proxy && HasCode(m.diagnostics, DiagnosticCode::UnknownNode, Severity::Error), "a misspelt node loads:" + Report(m.diagnostics));
		}
		{
			const mtlx::LoadResult r = mtlx::LoadFile(Libs(), dir / "type_mismatch.mtlx");
			Require(HasErrors(r.diagnostics), "MaterialX's validate() accepts type_mismatch.mtlx");
			const mtlx::LoadedMaterial& m = Material(r, "M_type_mismatch", true);
			Require(m.proxy && HasErrors(m.diagnostics), "type_mismatch.mtlx loads:" + Report(m.diagnostics));
		}
		{
			// A colour where a surface is expected (the second half of type_mismatch.mtlx alone).
			const mtlx::LoadResult r = mtlx::LoadString(Libs(), R"(<?xml version="1.0"?>
<materialx version="1.39">
  <constant name="red" type="color3"><input name="value" type="color3" value="1.0, 0.0, 0.0" /></constant>
  <br_slab name="a" type="brsurface" />
  <br_mix name="m" type="brsurface">
    <input name="bg" type="brsurface" nodename="a" />
    <input name="fg" type="brsurface" nodename="red" />
  </br_mix>
  <br_material name="M" type="material"><input name="surface" type="brsurface" nodename="m" /></br_material>
</materialx>)");
			const mtlx::LoadedMaterial& m = Material(r, "M", true);
			Require(m.proxy && HasCode(m.diagnostics, DiagnosticCode::TypeMismatch, Severity::Error), "a colour into a surface input loads:" + Report(m.diagnostics));
		}
		{
			const mtlx::LoadResult r = mtlx::LoadString(Libs(), "<materialx version=\"1.39\"><br_slab");
			Require(HasCode(r.diagnostics, DiagnosticCode::LoadFailed, Severity::Error) && r.materials.empty(), "malformed XML");
		}
		{
			// A shader node that is not a standard surface (a hand-built BSDF graph is OP9's translation).
			const mtlx::LoadResult r = mtlx::LoadString(Libs(), R"(<?xml version="1.0"?>
<materialx version="1.39">
  <oren_nayar_diffuse_bsdf name="d" type="BSDF" />
  <surface name="s" type="surfaceshader"><input name="bsdf" type="BSDF" nodename="d" /></surface>
  <surfacematerial name="M" type="material"><input name="surfaceshader" type="surfaceshader" nodename="s" /></surfacematerial>
</materialx>)");
			const mtlx::LoadedMaterial& m = Material(r, "M", true);
			Require(m.proxy && HasCode(m.diagnostics, DiagnosticCode::LoadFailed, Severity::Error), "an unmapped shader loads");
		}
	}

	// --- MaterialX's test suite ---

	// Non-finite outputs with a known cause. layered_normal_map_output: a (0.5, 0.5, 0.5) texel decodes to the zero vector, and
	// normalmap's imported body normalises it without a guard (MaterialX's GLSL does the same). Open: normalmap is not total.
	bool IsKnownNonFinite(std::string_view id) {
		(void)id;
		return false; // normalmap is total (language reference §2.3); no output is known to be non-finite
	}

	int RunTestSuite() {
		const auto start = std::chrono::steady_clock::now();
		size_t documents = 0, outputs = 0, evaluated = 0, notLoaded = 0, nonFinite = 0, referenceErrors = 0;
		std::map<std::string, size_t> reasons;
		std::vector<std::string> failures, known;
		std::vector<std::filesystem::path> files;
		for (const auto& e : std::filesystem::recursive_directory_iterator(g_args.testsuite)) {
			if (e.path().extension() == ".mtlx") {
				files.push_back(e.path());
			}
		}
		std::sort(files.begin(), files.end());
		for (const std::filesystem::path& file : files) {
			mtlx::LoadOptions options;
			options.valueGraphs = true;
			const mtlx::LoadResult r = mtlx::LoadFile(Libs(), file, options);
			++documents;
			for (const mtlx::LoadedValueGraph& v : r.valueGraphs) {
				outputs += v.outputs.size();
				for (const Diagnostic& d : v.diagnostics) {
					if (d.severity == Severity::Error) {
						++notLoaded;
						std::string reason = d.message.substr(0, d.message.find(" is not a primitive"));
						reasons[std::string(DiagnosticCodeName(d.code)) + ": " + reason]++;
					}
				}
				if (v.outputs.empty()) {
					continue;
				}
				const MaterialGraph read = ReadAll(v);
				const LinkResult link = Link(read, Providers());
				MaterialReference ref(read, link, Inputs(), &BakedSlabTables());
				for (const auto& [name, port] : v.outputs) {
					try {
						const Value value = ref.Evaluate(port);
						++evaluated;
						if (!IsFinite(value)) {
							++nonFinite;
							const std::string id = file.filename().string() + " " + v.name + "/" + name;
							if (IsKnownNonFinite(id)) {
								known.push_back(id + ": not finite " + FormatValue(value));
							} else {
								failures.push_back(id + ": not finite " + FormatValue(value));
							}
						}
					} catch (const std::exception& e) {
						failures.push_back(file.filename().string() + " " + v.name + "/" + name + ": " + e.what());
					}
				}
				if (HasErrors(ref.Diagnostics())) {
					++referenceErrors;
					failures.push_back(file.filename().string() + " " + v.name + ": reference errors" + Report(ref.Diagnostics()));
				}
			}
		}
		const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
		std::printf("MaterialX stdlib test suite: %zu documents, %zu value outputs loaded, %zu evaluated, %zu non-finite, %zu graphs with "
					"reference errors, %zu load errors (%.1f s)\n",
			documents, outputs, evaluated, nonFinite, referenceErrors, notLoaded, seconds);
		std::printf("Load errors by reason:\n");
		for (const auto& [reason, count] : reasons) {
			std::printf("  %4zu  %s\n", count, reason.c_str());
		}
		for (const std::string& k : known) {
			std::printf("KNOWN %s\n", k.c_str());
		}
		for (const std::string& f : failures) {
			std::printf("FAIL %s\n", f.c_str());
		}
		return failures.empty() ? EXIT_SUCCESS : EXIT_FAILURE;
	}

	struct TestCase {
		const char* name;
		void (*fn)();
	};

} // namespace

int main(int argc, char** argv) {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	for (int i = 1; i < argc; ++i) {
		const std::string a = argv[i];
		if (a == "--mtlx-libraries" && i + 1 < argc) {
			g_args.mtlxLibraries = argv[++i];
		} else if (a == "--brlib" && i + 1 < argc) {
			g_args.brlib = argv[++i];
		} else if (a == "--invalid" && i + 1 < argc) {
			g_args.invalid = argv[++i];
		} else if (a == "--testsuite" && i + 1 < argc) {
			g_args.testsuite = argv[++i];
		} else {
			g_args.fixtures.push_back(a);
		}
	}
	if (g_args.mtlxLibraries.empty() || g_args.brlib.empty()) {
		std::fprintf(stderr, "usage: MaterialsMtlxLoadTests --mtlx-libraries <dir> --brlib <dir> (--invalid <dir> <fixture.mtlx>... | --testsuite <dir>)\n");
		return 2;
	}
	try {
		RegisterTestKind();
		if (!g_args.testsuite.empty()) {
			return RunTestSuite();
		}
	} catch (const std::exception& e) {
		std::printf("FAIL setup: %s\n", e.what());
		return EXIT_FAILURE;
	}
	const TestCase tests[] = {
		{ "AllFixtures", TestAllFixtures },
		{ "InputClasses", TestInputClasses },
		{ "UvOrientation", TestUvOrientation },
		{ "ColorSpaces", TestColorSpaces },
		{ "Units", TestUnits },
		{ "DisplacementShader", TestDisplacementShader },
		{ "Geomprops", TestGeomprops },
		{ "Filenames", TestFilenames },
		{ "Versions", TestVersions },
		{ "Upgrade138", TestUpgrade138 },
		{ "KindsAndCustomNodes", TestKindsAndCustomNodes },
		{ "Haze", TestHaze },
		{ "StandardSurfaces", TestStandardSurfaces },
		{ "SurfaceFunctions", TestSurfaceFunctions },
		{ "ProceduralImageTwin", TestProceduralImageTwin },
		{ "Networks", TestNetworks },
		{ "Invalid", TestInvalid },
	};
	int failures = 0;
	for (const TestCase& test : tests) {
		try {
			test.fn();
			std::printf("PASS %s\n", test.name);
		} catch (const std::exception& e) {
			std::printf("FAIL %s: %s\n", test.name, e.what());
			++failures;
		}
	}
	return failures == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
