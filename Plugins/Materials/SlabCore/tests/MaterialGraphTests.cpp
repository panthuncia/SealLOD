// Material graph IR tests (Materials_Overhaul_Plan.md §3, OP1; docs/material/Materials_Graph_IR.md): the node definition
// table, construction, validation diagnostics, slices, and the provider link (missing providers, type mismatches, stage and
// domain rules, invalidation names). CPU only.

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialValidate.h"
#include "SlabCore/SlabKinds.h"

using namespace slab::mg;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) {
			throw std::runtime_error(message);
		}
	}

	bool HasCode(const std::vector<Diagnostic>& d, DiagnosticCode code, Severity severity) {
		return std::any_of(d.begin(), d.end(), [&](const Diagnostic& x) { return x.code == code && x.severity == severity; });
	}
	const Diagnostic* Find(const std::vector<Diagnostic>& d, DiagnosticCode code) {
		for (const Diagnostic& x : d) {
			if (x.code == code) {
				return &x;
			}
		}
		return nullptr;
	}

	void RequireValid(const MaterialGraph& g) {
		const std::vector<Diagnostic> d = ValidateGraph(g);
		Require(!HasErrors(d), "unexpected validation errors:\n" + FormatDiagnostics(d) + DumpMaterialGraph(g));
	}

	using B = MaterialGraphBuilder;

	// A textured slab: image -> diffuse_albedo, the material's surface.
	MaterialGraph TexturedSlab() {
		B b("textured");
		const NodeId tex = b.Node("image", BaseType::Color3, { Arg("file", Value::Filename("albedo.png")) }, "albedo_tex");
		const NodeId slab = b.Closure("br_slab", { Arg("diffuse_albedo", B::Out(tex)), Arg("roughness", 0.4) }, "slab");
		b.Outputs().surface = B::Out(slab);
		return b.Build();
	}

	void TestNodeDefTable() {
		uint32_t primitives = 0;
		for (uint32_t op = 0; op < kPrimitiveOpCount; ++op) {
			const Op o = static_cast<Op>(op);
			Require(OpFromName(OpName(o)) == o, std::string("op name round trip: ") + OpName(o));
			const bool defined = std::any_of(NodeDefs().begin(), NodeDefs().end(), [&](const NodeDef& d) { return d.op == o; });
			Require(defined, std::string("no node definition for primitive ") + OpName(o));
			++primitives;
		}
		Require(primitives == 96, "the primitive set is not the 96 names of Materials_Language_Primitives.md");
		for (const NodeDef& d : NodeDefs()) {
			Require(d.op != Op::Unknown, "a table row without an op: " + d.name);
		}
		const NodeDefId addFA = ResolveNodeDef("add", std::vector<BaseType>{ BaseType::Vector3 }, std::vector<InputTypeQuery>{ { "in2", BaseType::Float } });
		Require(addFA != kInvalid && GetNodeDef(addFA).name == "ND_add_vector3FA", "add(vector3, float) does not resolve to ND_add_vector3FA");
		Require(FindNodeDef("ND_br_mix") != kInvalid && GetNodeDef(FindNodeDef("ND_br_mix")).cls == NodeDefClass::Brlib, "brlib rows missing");
		Require(GetNodeDef(FindNodeDef("ND_image_color3")).cls == NodeDefClass::Texture, "image is not a texture node");
		Require(GetNodeDef(FindNodeDef("ND_position_vector3")).cls == NodeDefClass::Provider, "position is not a provider");
		Require(KindSchemaCount() >= 2 && FindKindSchema("br_slab") != kInvalid && FindKindSchema("br_fuzz") != kInvalid, "the built-in kind schemas");
		const KindSchema& slab = GetKindSchema(FindKindSchema("br_slab"));
		Require(slab.inputs.size() == 15 && slab.inputs[slab.InputIndex("medium")].isStatic && slab.inputs[slab.InputIndex("normal")].geometricNormal,
			"the Slab schema does not follow ND_br_slab");
	}

	void TestConstruction() {
		const MaterialGraph g = TexturedSlab();
		RequireValid(g);
		// Unset inputs are filled: the image's texcoord is the UV0 texcoord node, the slab's normal the world normal.
		const GraphBody& body = g.body;
		const NodeId tex = 1; // geomprop_UV0 comes first
		Require(body.nodes[0].name == "geomprop_UV0" && body.nodes[0].cls == NodeClass::External, "UV0 is not an explicit texcoord node");
		Require(body.nodes[tex].name == "albedo_tex", "node order");
		const std::span<const Input> texIn = g.InputsOf(body, tex);
		Require(texIn[GetNodeDef(body.nodes[tex].def).InputIndex("texcoord")].source == InputSource::Connection, "texcoord is not connected");
		Require(g.externals.size() == 2 && g.externals[0].name == "uv0" && g.externals[0].origin == ExternalOrigin::Geometric, "uv0 declaration");
		Require(g.externals[1].name == "Nworld" && g.externals[1].type == ValueType{ BaseType::Vector3, Space::World }, "Nworld declaration");
		Require(g.OutputType(Port{ 2, 0 }).space == Space::World, "the normal's space is not inferred");
		Require(g.OutputType(g.outputs.surface).base == BaseType::Surface, "a closure is not a surface");
		Require(DumpMaterialGraph(g).find("albedo_tex") != std::string::npos, "dump");

		// Errors at construction name the node.
		bool threw = false;
		try {
			B b;
			b.Node("add", BaseType::Float, { Arg("nonexistent", 1.0) }, "bad_add");
		} catch (const std::invalid_argument& e) {
			threw = std::string(e.what()).find("bad_add") != std::string::npos;
		}
		Require(threw, "an unknown argument does not throw with the node's name");
		threw = false;
		try {
			B b;
			b.Node("no_such_node", BaseType::Float, {});
		} catch (const std::invalid_argument&) {
			threw = true;
		}
		Require(threw, "an unknown node does not throw");
		threw = false;
		try {
			KindSchema dup = GetKindSchema(FindKindSchema("br_slab"));
			RegisterKindSchema(dup);
		} catch (const std::invalid_argument&) {
			threw = true;
		}
		Require(threw, "a duplicate kind schema registers");

		// Geometric names and stages.
		Require(GeometricName(Op::Tangent, Space::World, 1) == "Tworld1" && CanonicalGeompropName("UV1") == "uv1"
				&& CanonicalGeompropName("COLOR_0") == "color0",
			"canonical names");
		Require(ParseStages("surface, coverage") == (kSliceSurface | kSliceCoverage) && !ParseStages("bogus"), "stage parsing");
	}

	void TestFunctions() {
		// A function: out = in * 2, called twice, with a surface function wrapping a slab.
		B fb;
		const Port in = fb.Parameter("in", { BaseType::Float, Space::None }, Value::Float(0.5));
		const NodeId twice = fb.Node("multiply", BaseType::Float, { Arg("in1", in), Arg("in2", 2.0) });
		B b("functions");
		const uint32_t f = b.AddFunction("ND_twice_float", "twice", std::move(fb), { { "out", B::Out(twice) } });
		const NodeId c1 = b.Call(f, { Arg("in", 0.25) });
		const NodeId c2 = b.Call(f, { Arg("in", B::Out(c1)) });
		const NodeId slab = b.Closure("br_slab", { Arg("roughness", B::Out(c2)) });
		b.Outputs().surface = B::Out(slab);
		const MaterialGraph g = b.Build();
		RequireValid(g);
		Require(g.functions.size() == 1 && g.functions[0].parameters.size() == 1 && g.functions[0].outputs[0].type.base == BaseType::Float, "function shape");
		const SliceAnalysis a = AnalyzeSlices(g);
		Require((a.functionSlices[0][1] & kSliceSurface) != 0, "a function's body is not in the slices of its calls");

		// A function whose body calls itself is rejected.
		MaterialGraph bad = g;
		bad.functions[0].body.nodes[1].cls = NodeClass::Call;
		bad.functions[0].body.nodes[1].def = 0;
		Require(HasCode(ValidateGraph(bad), DiagnosticCode::InvalidReference, Severity::Error), "a recursive function validates");
	}

	void TestValidationDiagnostics() {
		{
			// Type mismatch: a colour connected to a float input.
			B b;
			const Port c = b.Color(1.0, 0.5, 0.25);
			const NodeId slab = b.Closure("br_slab", { Arg("roughness", 0.5) }, "slab");
			b.Outputs().surface = B::Out(slab);
			MaterialGraph g = b.Build();
			Input& rough = g.body.inputs[g.body.nodes[slab].firstInput + GetKindSchema(g.body.nodes[slab].def).InputIndex("roughness")];
			rough.source = InputSource::Connection;
			rough.port = c;
			const std::vector<Diagnostic> d = ValidateGraph(g);
			const Diagnostic* m = Find(d, DiagnosticCode::TypeMismatch);
			Require(m && m->node == slab && m->nodeName == "slab" && m->input != kInvalid, "type mismatch is not reported on the node and input");
		}
		{
			// A uniform input connected: the mix's mode.
			B b;
			const NodeId s1 = b.Closure("br_slab", {});
			const NodeId s2 = b.Closure("br_slab", {});
			const Port mode = b.Constant(Value::String("parameter"));
			const NodeId mix = b.Mix(B::Out(s1), B::Out(s2), 0.5, MixMode::Exact, "mix");
			b.Outputs().surface = B::Out(mix);
			MaterialGraph g = b.Build();
			Input& m = g.body.inputs[g.body.nodes[mix].firstInput + 3];
			m.source = InputSource::Connection;
			m.port = mode;
			Require(HasCode(ValidateGraph(g), DiagnosticCode::UniformConnected, Severity::Error), "a connected uniform is not reported");
		}
		{
			// Spaces: object position plus world normal; a closure normal in object space.
			B b;
			const NodeId p = b.Node("position", BaseType::Vector3, { Arg("space", Value::String("object")) });
			const NodeId n = b.Node("normal", BaseType::Vector3, { Arg("space", Value::String("world")) });
			const NodeId sum = b.Node("add", BaseType::Vector3, { Arg("in1", B::Out(p)), Arg("in2", B::Out(n)) }, "bad_sum");
			const NodeId nObj = b.Node("normal", BaseType::Vector3, { Arg("space", Value::String("object")) });
			const NodeId slab = b.Closure("br_slab", { Arg("normal", B::Out(nObj)) }, "slab");
			const NodeId w = b.Weight(B::Out(slab), 1.0);
			b.Outputs().surface = B::Out(w);
			b.Outputs().displacement = B::Out(b.Node("magnitude", BaseType::Float, { Arg("in", B::Out(sum)) }));
			const std::vector<Diagnostic> d = ValidateGraph(b.Build());
			uint32_t spaceErrors = 0;
			for (const Diagnostic& x : d) {
				spaceErrors += x.code == DiagnosticCode::SpaceMismatch ? 1u : 0u;
			}
			Require(spaceErrors == 2, "space mismatches: " + std::to_string(spaceErrors) + "\n" + FormatDiagnostics(d));
			// A transform makes them agree.
			B ok;
			const NodeId p2 = ok.Node("position", BaseType::Vector3, { Arg("space", Value::String("object")) });
			const NodeId pw = ok.Node("transformpoint", BaseType::Vector3,
				{ Arg("in", B::Out(p2)), Arg("fromspace", Value::String("object")), Arg("tospace", Value::String("world")) });
			const NodeId n2 = ok.Node("normal", BaseType::Vector3, { Arg("space", Value::String("world")) });
			ok.Node("add", BaseType::Vector3, { Arg("in1", B::Out(pw)), Arg("in2", B::Out(n2)) });
			ok.Outputs().surface = B::Out(ok.Closure("br_slab", {}));
			RequireValid(ok.Build());
		}
		{
			// Parameter mode needs equal structure on both sides.
			B b;
			const NodeId s = b.Closure("br_slab", {});
			const NodeId f = b.Closure("br_fuzz", {});
			const NodeId mix = b.Mix(B::Out(s), B::Out(f), 0.5, MixMode::Parameter, "pmix");
			b.Outputs().surface = B::Out(mix);
			const std::vector<Diagnostic> d = ValidateGraph(b.Build());
			const Diagnostic* p = Find(d, DiagnosticCode::ParameterStructure);
			Require(p && p->nodeName == "pmix", "a parameter mix over Slab and Fuzz is not reported");
			B same;
			const NodeId a1 = same.Closure("br_slab", { Arg("roughness", 0.2) });
			const NodeId a2 = same.Closure("br_slab", { Arg("roughness", 0.8) });
			same.Outputs().surface = B::Out(same.Mix(B::Out(a1), B::Out(a2), 0.5, MixMode::Parameter));
			RequireValid(same.Build());
			// Structure includes static inputs: a medium slab and an opaque one differ.
			B med;
			const NodeId m1 = med.Closure("br_slab", { Arg("medium", Value::Boolean(true)) });
			const NodeId m2 = med.Closure("br_slab", {});
			med.Outputs().surface = B::Out(med.Mix(B::Out(m1), B::Out(m2), 0.5, MixMode::Parameter));
			Require(HasCode(ValidateGraph(med.Build()), DiagnosticCode::ParameterStructure, Severity::Error), "medium flags are not structure");
		}
		{
			// Outputs: a float surface; a cycle.
			B b;
			const Port x = b.Float(1.0);
			b.Outputs().surface = x;
			MaterialGraph g = b.Build();
			Require(HasCode(ValidateGraph(g), DiagnosticCode::BadOutput, Severity::Error), "a float surface output is not reported");
			B c;
			const NodeId a = c.Node("add", BaseType::Float, { Arg("in1", 1.0) }, "a");
			const NodeId s = c.Closure("br_slab", { Arg("roughness", B::Out(a)) });
			c.Outputs().surface = B::Out(s);
			MaterialGraph cyc = c.Build();
			Input& in1 = cyc.body.inputs[cyc.body.nodes[a].firstInput];
			in1.source = InputSource::Connection;
			in1.port = { a, 0 };
			const std::vector<Diagnostic> all = ValidateGraph(cyc);
			const Diagnostic* d = Find(all, DiagnosticCode::InvalidReference);
			Require(d && d->nodeName == "a", "a self-connection is not reported:\n" + FormatDiagnostics(all));
		}
		{
			// Custom nodes: stage rule and the impure-coordinate rule.
			B b;
			CustomNodeDef warp;
			warp.name = "ND_fixture_warp";
			warp.node = "fixture_warp";
			warp.inputs = { { "uv", { BaseType::Vector2, Space::None }, Value::Vector2(0.0, 0.0), false } };
			warp.outputs = { { "out", { BaseType::Vector2, Space::None }, {} } };
			warp.hlslFile = "fixture_warp.hlsli";
			warp.hlslFunction = "fixture_warp";
			warp.pure = false;
			warp.stages = kSliceSurface;
			const uint32_t def = b.AddCustomDef(warp);
			const NodeId uv = b.Node("texcoord", BaseType::Vector2, {});
			const NodeId warped = b.Custom(def, { Arg("uv", B::Out(uv)) }, "warp");
			const NodeId tex = b.Node("image", BaseType::Float, { Arg("file", Value::Filename("mask.png")), Arg("texcoord", B::Out(warped)) });
			const NodeId s = b.Closure("br_slab", {});
			b.Outputs().surface = B::Out(s);
			b.Outputs().coverage = B::Out(tex);
			const std::vector<Diagnostic> d = ValidateGraph(b.Build());
			const Diagnostic* stage = Find(d, DiagnosticCode::StageViolation);
			const Diagnostic* impure = Find(d, DiagnosticCode::ImpureCoordinate);
			Require(stage && stage->nodeName == "warp" && stage->message.find("coverage") != std::string::npos, "the stage rule:\n" + FormatDiagnostics(d));
			Require(impure && impure->severity == Severity::Error && impure->nodeName == "warp", "the impure-coordinate rule:\n" + FormatDiagnostics(d));
		}
	}

	void TestSlices() {
		// Unconnected coverage reads the weights of the surface tree, not the closures' inputs.
		B b;
		const NodeId albedo = b.Node("image", BaseType::Color3, { Arg("file", Value::Filename("a.png")) }, "albedo");
		const NodeId mask = b.Node("image", BaseType::Float, { Arg("file", Value::Filename("m.png")) }, "mask");
		const NodeId s1 = b.Closure("br_slab", { Arg("diffuse_albedo", B::Out(albedo)) });
		const NodeId s2 = b.Closure("br_slab", {});
		const NodeId w = b.Weight(B::Out(s1), B::Out(mask));
		const NodeId mix = b.Mix(B::Out(w), B::Out(s2), 0.3);
		b.Outputs().surface = B::Out(mix);
		const MaterialGraph g = b.Build();
		const SliceAnalysis a = AnalyzeSlices(g);
		Require((a.nodeSlices[mask] & kSliceCoverage) != 0, "the weight's mask is not in the coverage slice");
		Require((a.nodeSlices[albedo] & kSliceCoverage) == 0 && (a.nodeSlices[albedo] & kSliceSurface) != 0, "a closure input is in the coverage slice");
		Require(a.coordinate[0] && !a.coordinate[albedo], "the UV0 node is not marked a coordinate subgraph");
	}

	void TestLink() {
		ProviderRegistry registry;
		RegisterHostProviders(registry);
		{
			// Missing (default, marker, required), and the names that invalidate the program.
			B b;
			const NodeId snow = b.External("snow.depth", { BaseType::Float, Space::None }, Value::Float(0.0), MissingPolicy::Default, kWorkingColorSpace, "snow");
			const NodeId wet = b.External("wetness", { BaseType::Float, Space::None }, Value::Float(0.0), MissingPolicy::Marker);
			const NodeId req = b.External("terrain.mask", { BaseType::Float, Space::None }, Value::Float(1.0), MissingPolicy::Required);
			const NodeId unread = b.External("never.read", { BaseType::Float, Space::None }, Value::Float(1.0), MissingPolicy::Required);
			const NodeId sum = b.Node("add", BaseType::Float, { Arg("in1", B::Out(snow)), Arg("in2", B::Out(wet)) });
			const NodeId s = b.Closure("br_slab", { Arg("roughness", B::Out(sum)), Arg("diffuse_roughness", B::Out(req)) });
			b.Outputs().surface = B::Out(s);
			(void)unread;
			const MaterialGraph g = b.Build();
			RequireValid(g);
			const LinkResult link = Link(g, registry);
			Require(link.bindings[g.body.nodes[snow].external].State(Slice::Surface) == BindingState::Missing, "snow.depth is not missing");
			Require(HasCode(link.diagnostics, DiagnosticCode::MissingProvider, Severity::Warning), "no missing-provider warning");
			Require(link.bindings[g.body.nodes[wet].external].marker, "the marker policy is not recorded");
			Require(HasCode(link.diagnostics, DiagnosticCode::RequiredMissing, Severity::Error) && link.proxy, "a required value missing is not the proxy");
			Require(link.bindings[g.body.nodes[unread].external].State(Slice::Surface) == BindingState::Unread, "an unread declaration is linked");
			Require(link.unboundNames == std::vector<std::string>({ "snow.depth", "terrain.mask", "wetness" }), "unbound names");
			Require(link.InvalidatedBy("snow.depth") && link.InvalidatedBy("terrain.*") && !link.InvalidatedBy("water.*"), "invalidation names");
			Require(link.bindings[g.externals.size() - 1].State(Slice::Surface) == BindingState::Bound, "Nworld is not bound to the host");

			// Registering one of them binds it; a type mismatch is an error and the default.
			ProviderRegistry more = registry;
			ProviderRegistration depth;
			depth.name = "snow.depth";
			depth.type = { BaseType::Float, Space::None };
			depth.shape = ProviderShape::ResourceView;
			depth.fallbackResource = "black";
			depth.domain = ProviderDomain::Field;
			Require(more.Register(depth).empty(), "registration failed");
			ProviderRegistration wetness;
			wetness.name = "wetness";
			wetness.type = { BaseType::Color3, Space::None };
			Require(more.Register(wetness).empty(), "registration failed");
			const LinkResult relinked = Link(g, more);
			Require(relinked.bindings[g.body.nodes[snow].external].State(Slice::Surface) == BindingState::Bound, "snow.depth not bound after registration");
			Require(relinked.bindings[g.body.nodes[wet].external].State(Slice::Surface) == BindingState::Rejected
					&& HasCode(relinked.diagnostics, DiagnosticCode::ProviderTypeMismatch, Severity::Error),
				"a type mismatch is not an error with the default");
			Require(std::find(relinked.boundVersions.begin(), relinked.boundVersions.end(), std::pair<std::string, uint32_t>("snow.depth", 1))
					!= relinked.boundVersions.end(),
				"bound versions");
		}
		{
			// Registration diagnostics.
			ProviderRegistry r;
			ProviderRegistration view;
			view.name = "flow.field";
			view.type = { BaseType::Vector2, Space::None };
			view.shape = ProviderShape::ResourceView;
			Require(HasCode(r.Register(view), DiagnosticCode::ProviderInvalid, Severity::Error), "a view without a fallback registers");
			view.fallbackResource = "zero";
			Require(r.Register(view).empty() && HasCode(r.Register(view), DiagnosticCode::ProviderDuplicate, Severity::Error), "duplicates");
		}
		{
			// Domain and stages: a Screen value read by coverage is an error; a provider without the coverage stage gives the
			// default there; prefix providers take the declaration's type; spaces must agree.
			ProviderRegistry r = registry;
			ProviderRegistration decal;
			decal.name = "decal.alpha";
			decal.type = { BaseType::Float, Space::None };
			decal.domain = ProviderDomain::Screen;
			r.Register(decal);
			ProviderRegistration lit;
			lit.name = "lighting.ao";
			lit.type = { BaseType::Float, Space::None };
			lit.stages = kSliceSurface;
			r.Register(lit);
			ProviderRegistration wind;
			wind.name = "wind.direction";
			wind.type = { BaseType::Vector3, Space::Object };
			r.Register(wind);
			B b;
			const NodeId a = b.External("decal.alpha", { BaseType::Float, Space::None }, Value::Float(1.0));
			const NodeId ao = b.External("lighting.ao", { BaseType::Float, Space::None }, Value::Float(1.0));
			const NodeId tint = b.External("material.tint", { BaseType::Color3, Space::None }, Value::Color3(1.0, 1.0, 1.0));
			const NodeId dir = b.External("wind.direction", { BaseType::Vector3, Space::World }, Value::Vector3(0.0, 0.0, 1.0));
			const NodeId cov = b.Node("multiply", BaseType::Float, { Arg("in1", B::Out(a)), Arg("in2", B::Out(ao)) });
			const NodeId s = b.Closure("br_slab", { Arg("diffuse_albedo", B::Out(tint)), Arg("roughness", B::Out(ao)) });
			b.Node("normalize", BaseType::Vector3, { Arg("in", B::Out(dir)) });
			b.Outputs().surface = B::Out(s);
			b.Outputs().coverage = B::Out(cov);
			b.Outputs().occlusion = B::Out(b.Node("magnitude", BaseType::Float, { Arg("in", B::Out(dir)) }));
			const MaterialGraph g = b.Build();
			RequireValid(g);
			const LinkResult link = Link(g, r);
			const Binding& decalB = link.bindings[g.body.nodes[a].external];
			Require(decalB.State(Slice::Coverage) == BindingState::Rejected && HasCode(link.diagnostics, DiagnosticCode::StageViolation, Severity::Error),
				"a Screen value in coverage is not an error");
			const Binding& aoB = link.bindings[g.body.nodes[ao].external];
			Require(aoB.State(Slice::Coverage) == BindingState::Rejected && aoB.State(Slice::Surface) == BindingState::Bound
					&& HasCode(link.diagnostics, DiagnosticCode::ProviderStageExcluded, Severity::Warning),
				"a stage-limited provider");
			const Binding& tintB = link.bindings[g.body.nodes[tint].external];
			Require(tintB.State(Slice::Surface) == BindingState::Bound && tintB.provider->slotClass == SlotClass::PerFrameDynamic, "material.* binding");
			Require(link.bindings[g.body.nodes[dir].external].State(Slice::Surface) == BindingState::Rejected
					&& HasCode(link.diagnostics, DiagnosticCode::ProviderSpaceMismatch, Severity::Warning),
				"a space mismatch");
			Require((link.requirements[static_cast<uint32_t>(Slice::Surface)].bits & kRequireNormal) != 0, "surface requirements miss the normal");
		}
		{
			// Streams, colour spaces and custom nodes.
			ProviderRegistry r = registry;
			ProviderRegistration paint;
			paint.name = "paint.color";
			paint.type = { BaseType::Color3, Space::None };
			paint.colorSpace = ColorSpace::SrgbRec709;
			r.Register(paint);
			B b;
			const NodeId stream = b.GeomProp("wear_uv", BaseType::Vector2, Value::Vector2(0.0, 0.0));
			const NodeId pc = b.External("paint.color", { BaseType::Color3, Space::None }, Value::Color3(0.5, 0.5, 0.5));
			CustomNodeDef brick;
			brick.name = "ND_fixture_brick";
			brick.node = "fixture_brick";
			brick.inputs = { { "uv", { BaseType::Vector2, Space::None }, Value::Vector2(0.0, 0.0), false } };
			brick.outputs = { { "out", { BaseType::Color3, Space::None }, {} } };
			brick.pure = true;
			brick.requirements = { "texcoord" };
			const uint32_t def = b.AddCustomDef(brick);
			const NodeId br = b.Custom(def, { Arg("uv", B::Out(stream)) }, "brick");
			const NodeId mul = b.Node("multiply", BaseType::Color3, { Arg("in1", B::Out(br)), Arg("in2", B::Out(pc)) });
			b.Outputs().surface = B::Out(b.Closure("br_slab", { Arg("diffuse_albedo", B::Out(mul)) }));
			const MaterialGraph g = b.Build();
			RequireValid(g);
			const LinkResult unresolved = Link(g, r);
			Require(HasCode(unresolved.diagnostics, DiagnosticCode::CustomUnresolved, Severity::Error) && unresolved.proxy, "an unresolved custom node");
			Require(unresolved.bindings[g.body.nodes[stream].external].State(Slice::Surface) == BindingState::Deferred
					&& HasCode(unresolved.diagnostics, DiagnosticCode::DeferredStream, Severity::Note),
				"a geompropvalue stream is not deferred");
			const auto& streams = unresolved.requirements[static_cast<uint32_t>(Slice::Surface)].streams;
			Require(std::find(streams.begin(), streams.end(), "wear_uv") != streams.end(), "the stream is not a requirement");
			Require(unresolved.bindings[g.body.nodes[pc].external].sourceColorSpace == ColorSpace::SrgbRec709, "the provider's colour space");
			ProviderRegistration fn;
			fn.name = "ND_fixture_brick";
			fn.type = { BaseType::Color3, Space::None };
			fn.shape = ProviderShape::Function;
			fn.hlslFile = "fixture_brick.hlsli";
			fn.hlslFunction = "fixture_brick";
			Require(r.Register(fn).empty(), "function registration");
			Require(unresolved.InvalidatedBy("ND_fixture_brick"), "the custom node's name does not invalidate");
			const LinkResult resolved = Link(g, r);
			Require(!resolved.proxy && resolved.customProviders[def] != nullptr, "a registered function provider does not resolve the custom node");
		}
	}

	struct TestCase {
		const char* name;
		void (*fn)();
	};

} // namespace

namespace {

	// A test-only Distribution extension (id 24): two parameters, three floats, one unit.
	class TestSheenExtension final : public slab::ExtensionKindModel {
	public:
		slab::ExtensionKind Id() const override { return static_cast<slab::ExtensionKind>(24); }
		std::string_view Name() const override { return "TEST_SHEEN"; }
		std::string_view HlslType() const override { return "SlabExtensionTestSheen"; }
		std::string_view HlslInclude() const override { return "TestKinds/testSheen.hlsli"; }
		std::vector<slab::KindRecordInput> ParameterInputs() const override { return { { "amount", 1, false, { 0.5, 0, 0, 0 } }, { "tilt", 2, false, { 1.0, 2.0, 0, 0 } } }; }
		slab::KindWords Encode(std::span<const double>) const override { return {}; }
		slab::KindPayload PayloadOf(const slab::KindWords&) const override { return {}; }
		std::vector<slab::SurfaceExtension> ExampleExtensions() const override { return {}; }
	};

	// Extension schemas (OP8.1): derived from the model, registered once, built as operators on a surface, validated, dumped.
	void TestExtensionSchemas() {
		static const TestSheenExtension kind;
		slab::RegisterExtensionKind(kind);
		const ExtensionSchema schema = RegisteredExtensionSchema(kind);
		Require(schema.node == "br_ext_test_sheen" && schema.nodedef == "ND_br_ext_test_sheen" && schema.kind == kind.Id(), "the extension node's names");
		Require(schema.inputs.size() == 3 && schema.inputs[0].name == "in" && schema.inputs[0].type.base == BaseType::Surface, "input `in` first");
		Require(schema.inputs[1].name == "amount" && schema.inputs[1].type.base == BaseType::Float && schema.inputs[1].recordIndex == 0, "amount");
		Require(schema.inputs[2].name == "tilt" && schema.inputs[2].type.base == BaseType::Vector2 && schema.inputs[2].recordIndex == 1, "tilt");
		const std::vector<double> values = ExtensionParameterValues(schema, std::vector<double>{ 0.25 });
		Require(values == std::vector<double>{ 0.25, 1.0, 2.0 }, "parameter values: given, then defaults");
		const ExtensionSchemaId id = RegisterExtensionSchema(schema);
		Require(FindExtensionSchema("br_ext_test_sheen") == id && FindExtensionSchema(kind.Id()) == id && SameExtensionSchema(GetExtensionSchema(id), schema),
			"the registered schema");
		bool threw = false;
		try {
			RegisterExtensionSchema(schema);
		} catch (const std::invalid_argument&) {
			threw = true;
		}
		Require(threw, "a second schema for one kind is refused");

		B b("extended");
		const NodeId a = b.Closure("br_slab", { Arg("roughness", 0.3) }, "a");
		const NodeId fuzz = b.Closure("br_fuzz", { Arg("roughness", 0.5) }, "fuzz");
		const NodeId layer = b.Layer(B::Out(fuzz), B::Out(a), 1.0e-3, 1.0, "layer");
		const NodeId e = b.Extension("br_ext_test_sheen", B::Out(layer), { Arg("amount", 0.75) }, "sheen");
		b.Outputs().surface = B::Out(e);
		const MaterialGraph g = b.Build();
		RequireValid(g);
		const Node& n = g.body.nodes[e];
		Require(n.cls == NodeClass::Extension && n.def == id && n.inputCount == 3 && g.body.outputTypes[n.firstOutput].base == BaseType::Surface, "the extension node");
		Require(InputNamesOf(g, g.body, e) == std::vector<std::string>{ "in", "amount", "tilt" }, "its input names");
		Require(DumpMaterialGraph(g).find("extension br_ext_test_sheen 'sheen'") != std::string::npos, "the dump names it\n" + DumpMaterialGraph(g));
		// The slices: the coverage slice reads through `in`; the parameters only the surface slice.
		const SliceAnalysis slices = AnalyzeSlices(g);
		Require((slices.nodeSlices[fuzz] & kSliceSurface) != 0, "the surface slice reads under the extension");
		threw = false;
		try {
			B bad;
			bad.Extension("br_ext_test_sheen", B::Out(bad.Closure("br_slab", { Arg("roughness", 0.3) })), { Arg("in", 1.0) });
		} catch (const std::invalid_argument&) {
			threw = true;
		}
		Require(threw, "`in` is not a parameter");
		// A literal in `in` that is not a surface is a type error.
		MaterialGraph wrong = g;
		wrong.literals.push_back(Value::Float(1.0));
		wrong.body.inputs[n.firstInput].source = InputSource::Literal;
		wrong.body.inputs[n.firstInput].literal = static_cast<uint32_t>(wrong.literals.size() - 1);
		Require(HasCode(ValidateGraph(wrong), DiagnosticCode::TypeMismatch, Severity::Error), "`in` must be a surface");
		// The closure rule (ClosureExtensions): the glint first; Distribution not on Fuzz; at most two, one per kind.
		const slab::ExtensionKind sheen = kind.Id(), glint = slab::ExtensionKind::Glint;
		std::vector<uint32_t> skipped;
		const slab::ExtensionKindList slabList = ClosureExtensions(slab::ClosureKind::Slab, true, std::vector{ sheen, sheen }, &skipped);
		Require(slabList.Size() == 2 && slabList[0] == glint && slabList[1] == sheen && skipped == std::vector<uint32_t>{ 1 }, "glint, then one sheen");
		skipped.clear();
		Require(ClosureExtensions(slab::ClosureKind::Fuzz, false, std::vector{ sheen }, &skipped).Empty() && skipped.size() == 1, "no Distribution on a Fuzz");
	}

} // namespace

int main() {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	const TestCase tests[] = {
		{ "NodeDefTable", TestNodeDefTable },
		{ "Construction", TestConstruction },
		{ "Functions", TestFunctions },
		{ "ValidationDiagnostics", TestValidationDiagnostics },
		{ "Slices", TestSlices },
		{ "Link", TestLink },
		{ "ExtensionSchemas", TestExtensionSchemas },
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
