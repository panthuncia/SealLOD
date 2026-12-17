// Provider libraries (Materials_Overhaul_Plan.md §11.4, OP8.2; Materials/ProviderLibrary.h): a library read into providers and
// custom node definitions; a malformed one's diagnostics, and nothing registered from it; a late registration that recompiles
// exactly the program whose link left the name unbound; the provider resource sets a program records and the store's union of
// them; the serialized form against the document (W88, OP9.7b). Libraries are the test's own text (TestLibraryText.h, W151); a build
// with MaterialX checks that it reads the same. CPU only: no host, no device.

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "Materials/ProgramSourceStore.h"
#include "Materials/ProviderLibrary.h"
#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialProviders.h"
#include "SlabCore/MaterialReference.h"
#include "TestLibraryText.h"

using namespace slab::mg;

namespace {

	void Require(bool condition, const std::string& message) {
		if (!condition) throw std::runtime_error(message);
	}

	bool Has(const std::vector<Diagnostic>& diagnostics, DiagnosticCode code, Severity severity, const std::string& text = {}) {
		return std::any_of(diagnostics.begin(), diagnostics.end(), [&](const Diagnostic& d) {
			return d.code == code && d.severity == severity && (text.empty() || d.message.find(text) != std::string::npos);
		});
	}

	// A library: a Function provider (a value node), a custom surface node and an external value view.
	constexpr const char* kLibrary = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <!-- A test module's providers. -->
  <nodedef name="ND_test_ripple" node="test_ripple" nodegroup="procedural">
    <input name="position" type="vector3" defaultgeomprop="Pworld" />
    <input name="scale" type="float" value="2.5" />
    <input name="tint" type="color3" value="1, 0.5, 0.25" />
    <output name="out" type="float" />
  </nodedef>
  <implementation name="IM_test_ripple_brhlsl" nodedef="ND_test_ripple" target="brhlsl" file="test_ripple.hlsli"
                  function="TestRipple" brpure="true" brderivative="passthrough:position" brrequires="position, gradients"
                  brresources="test.frame, test.atlas" brversion="3" />
  <implementation name="IM_test_ripple_genglsl" nodedef="ND_test_ripple" target="genglsl" file="ignored.glsl" />
  <nodedef name="ND_test_coat" node="test_coat" nodegroup="pbr" brshape="slab+glint">
    <input name="position" type="vector3" defaultgeomprop="Pworld" />
    <output name="out" type="brsurface" />
  </nodedef>
  <implementation name="IM_test_coat_brhlsl" nodedef="ND_test_coat" target="brhlsl" file="test_coat.hlsli" function="TestCoat"
                  brderivative="none" brstages="surface" brresources="test.frame" />
  <br_external name="wetness" type="float" brshape="view" brdomain="field" brfallback="black" brexport="test.wetness"
               brencoding="unorm8" braddressing="world-planar" brresources="test.atlas">
    <input name="name" type="string" value="test.wetness" />
  </br_external>
</materialx>
)";

	void TestParse() {
		const materials::ProviderLibrary library = library_text::Parse(kLibrary, "TestHost/", "test.mtlx");
		Require(!library.HasErrors(), "the library has errors:\n" + FormatDiagnostics(library.diagnostics));
		Require(library.providers.size() == 3u && library.nodes.size() == 2u, "the library's providers and nodes");
		const ProviderRegistration& ripple = library.providers[0];
		Require(ripple.name == "ND_test_ripple" && ripple.shape == ProviderShape::Function && ripple.hlslFile == "TestHost/test_ripple.hlsli"
				&& ripple.hlslFunction == "TestRipple" && ripple.version == 3u && ripple.type.base == BaseType::Float,
			"the function provider");
		Require((ripple.requirements.bits & kRequirePosition) != 0u && (ripple.requirements.bits & kRequireGradients) != 0u, "its requirements");
		Require(ripple.resources == std::vector<std::string>({ "test.atlas", "test.frame" }), "its resource sets, sorted");
		const CustomNodeDef* node = library.FindNode("ND_test_ripple");
		Require(node && node->node == "test_ripple" && node->hlslFile.empty() && node->pure && node->derivative == DerivativeRule::Passthrough
				&& node->derivativeInput == "position" && node->version == 3u,
			"the custom node definition (no file: it binds by name)");
		Require(node->inputs.size() == 3u && node->inputs[0].defaultGeomprop == "Pworld" && node->inputs[1].defaultValue == Value::Float(2.5)
				&& node->inputs[2].defaultValue == Value::Color3(1.0, 0.5, 0.25),
			"the node's inputs");
		const CustomNodeDef* coat = library.FindNode("ND_test_coat");
		Require(coat && coat->IsSurface() && coat->surface.Glints() == 1u && coat->stages == kSliceSurface, "the custom surface node");
		Require(library.providers[1].type.base == BaseType::Surface, "the surface provider's type");
		const ProviderRegistration& wetness = library.providers[2];
		Require(wetness.name == "test.wetness" && wetness.shape == ProviderShape::ResourceView && wetness.domain == ProviderDomain::Field
				&& wetness.fallbackResource == "black" && wetness.exportName == "test.wetness" && wetness.encoding == "unorm8"
				&& wetness.addressing == "world-planar" && wetness.resources == std::vector<std::string>({ "test.atlas" }),
			"the external value view");
		Require((wetness.requirements.bits & kRequirePosition) != 0u, "a world-planar view requires the position");
	}

	// The three provider shapes a module ships (OP8.3), as generated code reads them: a Function provider calls its own HLSL, a
	// resource view the generated accessor over its export, fallback and state, and a geometry stream (bound or unbound) the host,
	// which answers per mesh. No instance-row presence bits.
	constexpr const char* kShapes = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <br_external name="ripple" type="float" brshape="function" brfile="shapes.hlsli" brfunction="ShapesRipple" brrequires="position">
    <input name="name" type="string" value="shapes.ripple" />
  </br_external>
  <br_external name="wet" type="float" brshape="view" brdomain="field" brfallback="Shapes::WetFallback" brexport="Shapes::Wet"
               brstate="Shapes::WetState" braddressing="world-planar" brresources="shapes.wet">
    <input name="name" type="string" value="shapes.wet" />
  </br_external>
  <br_external name="uvwet" type="float" brshape="view" brfallback="Shapes::WetFallback" brexport="Shapes::Wet"
               brstate="Shapes::WetState" braddressing="uv">
    <input name="name" type="string" value="shapes.uvwet" />
  </br_external>
  <br_external name="screenwet" type="float" brshape="view" brfallback="Shapes::WetFallback" brexport="Shapes::Wet"
               brstate="Shapes::WetState" braddressing="screen">
    <input name="name" type="string" value="shapes.screenwet" />
  </br_external>
  <br_external name="mask" type="float" brshape="stream">
    <input name="name" type="string" value="shapes.mask" />
  </br_external>
</materialx>
)";

	void TestProviderShapes() {
		const materials::ProviderLibrary library = library_text::Parse(kShapes, "ShapesHost/", "shapes.mtlx");
		Require(!library.HasErrors() && library.providers.size() == 5u, "the shapes library:\n" + FormatDiagnostics(library.diagnostics));
		Require(library.providers[1].stateResource == "Shapes::WetState" && (library.providers[2].requirements.bits & kRequireTexcoord) != 0u,
			"a view's state, and a uv view's texcoord requirement");
		ProviderRegistry registry;
		RegisterHostProviders(registry);
		for (const ProviderRegistration& p : library.providers) Require(registry.Register(p).empty(), "registers " + p.name);

		const auto build = [&](const std::vector<std::string>& externals, bool unboundStream) {
			MaterialGraphBuilder b("shapes");
			Port product = MaterialGraphBuilder::Out(b.External(externals.front(), { BaseType::Float, Space::None }, Value::Float(0.5)));
			for (size_t i = 1; i < externals.size(); ++i) {
				const NodeId e = b.External(externals[i], { BaseType::Float, Space::None }, Value::Float(0.5));
				product = MaterialGraphBuilder::Out(b.Node("multiply", BaseType::Float, { Arg("in1", product), Arg("in2", MaterialGraphBuilder::Out(e)) }));
			}
			if (unboundStream) {
				const NodeId g = b.GeomProp("shapes_curvature", BaseType::Float, Value::Float(1.0));
				product = MaterialGraphBuilder::Out(b.Node("multiply", BaseType::Float, { Arg("in1", product), Arg("in2", MaterialGraphBuilder::Out(g)) }));
			}
			const NodeId s = b.Closure("br_slab", { Arg("roughness", product), Arg("diffuse_albedo", Value::Color3(0.5, 0.5, 0.5)) });
			b.Outputs().surface = MaterialGraphBuilder::Out(s);
			return b.Build();
		};
		const CompileResult compiled = CompileMaterial(build({ "shapes.ripple", "shapes.wet", "shapes.uvwet", "shapes.mask" }, true), registry);
		Require(compiled.Ok(), "the shapes program compiles:\n" + FormatDiagnostics(compiled.diagnostics));
		const GeneratedProgram g = GenerateProgramHlsl(*compiled.program, registry);
		Require(g.ok, "the shapes program generates:\n" + FormatDiagnostics(g.diagnostics));
		const auto has = [&](const std::string& text) { return g.source.find(text) != std::string::npos; };
		Require(has("#include \"ShapesHost/shapes.hlsli\"") && has("ShapesRipple(s, q, qx, qy)"), "the function provider calls its HLSL");
		Require(has("#include \"MaterialsShaders/include/materialProviderView.hlsli\"") && has("MaterialsViewRead(0u, ") && has("MaterialsViewRead(1u, ")
				&& has("OptionalResourceDescriptorIndex(Shapes::Wet)") && has("OptionalResourceDescriptorIndex(Shapes::WetFallback)")
				&& has("OptionalResourceDescriptorIndex(Shapes::WetState)"),
			"the views read through the generated accessor, by their resources");
		Require(!has("MaterialsStreamPresent") && !has("MATERIALS_INPUT_VIEW"), "no presence bits, and no view reaches the host");
		Require(g.resources == std::vector<std::string>({ "shapes.wet" }), "the view's resource set");
		bool mask = false, curvature = false, pworld = false, uv0 = false;
		for (const HlslInput& in : g.inputs) {
			mask = mask || (in.name == "shapes.mask" && in.source == HlslInputSource::Stream);
			curvature = curvature || (in.name.find("shapes_curvature") != std::string::npos && in.source == HlslInputSource::Stream);
			pworld = pworld || (in.name == "Pworld" && in.source == HlslInputSource::Host);
			uv0 = uv0 || (in.name == "uv0" && in.source == HlslInputSource::Host);
			Require(in.name != "shapes.wet" && in.name != "shapes.uvwet" && in.name != "shapes.ripple", "a view or function provider is no host input");
		}
		Require(mask && curvature && pworld && uv0, "the bound and unbound streams are host stream inputs; the views' coordinates host inputs");
		Require(std::find(g.streams.begin(), g.streams.end(), "shapes.mask") != g.streams.end(), "the program lists its streams");

		// An addressing with no generated accessor reports at generation.
		const CompileResult screen = CompileMaterial(build({ "shapes.screenwet" }, false), registry);
		Require(screen.Ok(), "the screen view's program compiles");
		const GeneratedProgram s = GenerateProgramHlsl(*screen.program, registry);
		Require(!s.ok && Has(s.diagnostics, DiagnosticCode::NotImplemented, Severity::Error, "no accessor for addressing 'screen'"),
			"a screen view reports:\n" + FormatDiagnostics(s.diagnostics));
	}

	// A malformed library: the diagnostic it gives, and nothing registered.
	void ExpectRejected(const std::string& text, DiagnosticCode code, const std::string& message) {
		const materials::ProviderLibrary library = library_text::Parse(text, "TestHost/", "bad.mtlx");
		Require(library.HasErrors() && Has(library.diagnostics, code, Severity::Error, message),
			"a malformed library does not report '" + message + "':\n" + FormatDiagnostics(library.diagnostics));
		Require(library.providers.empty() && library.nodes.empty(), "a library with an error keeps providers (" + message + ")");
		materials::ProviderSet set;
		const auto registered = set.Register(library);
		Require(!registered.Ok() && registered.names.empty() && set.Revision() == 0u, "a library with an error registers (" + message + ")");
	}

	std::string Wrap(const std::string& body) { return "<materialx version=\"1.39\">\n" + body + "\n</materialx>\n"; }

	constexpr const char* kRippleDef = R"(<nodedef name="ND_r" node="r"><input name="p" type="vector3" defaultgeomprop="Pworld" /><output name="out" type="float" /></nodedef>)";

	void TestMalformed() {
#if MATERIALS_TESTS_MTLX
		// What MaterialX does not read (W88: MaterialX reads the document; its message follows), and two definitions of one name:
		// refused before MaterialX reads the document (which would keep the first, W153).
		for (const auto& [text, message] : { std::pair<std::string, const char*>{ "<materialx><nodedef name=\"a\">", "the provider library does not read" },
				 { "<materialx>\n<nodedef name=\"a\"></implementation>\n</materialx>", "the provider library does not read" },
				 { "<document/>", "the provider library does not read" },
				 { Wrap(std::string(kRippleDef) + kRippleDef), "appears twice among the children of <materialx>" } }) {
			const materials::ProviderLibrary library = materials::mtlx::ParseProviderLibrary(text, "TestHost/", "bad.mtlx");
			Require(Has(library.diagnostics, DiagnosticCode::LoadFailed, Severity::Error, message) && library.providers.empty(),
				std::string("a document MaterialX refuses does not report '") + message + "':\n" + FormatDiagnostics(library.diagnostics));
		}
#endif
		{
			const materials::ProviderLibrary library = materials::BuildProviderLibrary({ "document", {}, {} }, "", "root");
			Require(Has(library.diagnostics, DiagnosticCode::LoadFailed, Severity::Error, "the root element is <document>"), "another root element");
		}
		ExpectRejected(Wrap(std::string(kRippleDef) + R"(<implementation name="I" nodedef="ND_missing" target="brhlsl" file="f" function="F" />)"),
			DiagnosticCode::ProviderInvalid, "names node definition 'ND_missing'");
		// A nodegraph's children are their own siblings; two definitions of one name in elements a host builds in code are refused.
		{
			(void)library_text::Read(Wrap(std::string(kRippleDef) +
				R"(<nodegraph name="NG_a"><add name="ND_r" type="float" /></nodegraph><nodegraph name="NG_b"><add name="ND_r" type="float" /></nodegraph>)"));
			materials::LibraryElement root = library_text::Read(Wrap(kRippleDef));
			Require(root.children.size() == 1u, "one definition reads");
			root.children.push_back(root.children.front());
			const materials::ProviderLibrary library = materials::BuildProviderLibrary(root, "", "twice");
			Require(Has(library.diagnostics, DiagnosticCode::ProviderDuplicate, Severity::Error, "node definition ND_r appears twice"),
				"two definitions of one name built in code:\n" + FormatDiagnostics(library.diagnostics));
		}
		ExpectRejected(Wrap(std::string(kRippleDef) + R"(<implementation name="I" nodedef="ND_r" target="brhlsl" file="f" />)"),
			DiagnosticCode::ProviderInvalid, "bad.mtlx: implementation I: implementation of ND_r needs a file and a function");
		ExpectRejected(Wrap(std::string(kRippleDef) + R"(<implementation name="I" nodedef="ND_r" target="brhlsl" file="f" function="F" brrequires="position, wind" />)"),
			DiagnosticCode::ProviderInvalid, "unknown requirement 'wind'");
		ExpectRejected(Wrap(std::string(kRippleDef) + R"(<implementation name="I" nodedef="ND_r" target="brhlsl" file="f" function="F" brversion="0" />)"),
			DiagnosticCode::ProviderInvalid, "brversion '0' is not a positive integer");
		ExpectRejected(Wrap(std::string(kRippleDef) + R"(<implementation name="I" nodedef="ND_r" target="brhlsl" file="f" function="F" brpure="yes" />)"),
			DiagnosticCode::ProviderInvalid, "brpure is 'yes'");
		ExpectRejected(Wrap(R"(<nodedef name="ND_s" node="s"><output name="out" type="brsurface" /></nodedef>
<implementation name="I" nodedef="ND_s" target="brhlsl" file="f" function="F" />)"),
			DiagnosticCode::ProviderInvalid, "surface node ND_s declares no brshape");
		ExpectRejected(Wrap(R"(<nodedef name="ND_t" node="t"><input name="x" type="float3" /><output name="out" type="float" /></nodedef>
<implementation name="I" nodedef="ND_t" target="brhlsl" file="f" function="F" />)"),
			DiagnosticCode::ProviderInvalid, "bad.mtlx: nodedef ND_t/input x: input x has unknown type 'float3'"); // the element's path (W152)
		ExpectRejected(Wrap(R"(<br_external name="e" type="float"><input name="default" type="float" value="0" /></br_external>)"),
			DiagnosticCode::ProviderInvalid, "has no name input");
		ExpectRejected(Wrap(R"(<br_external name="e" type="float" brdomain="sky"><input name="name" type="string" value="x.y" /></br_external>)"),
			DiagnosticCode::ProviderInvalid, "unknown brdomain 'sky'");
		ExpectRejected(Wrap(R"(<br_external name="e" type="float" brslot="always"><input name="name" type="string" value="x.y" /></br_external>)"),
			DiagnosticCode::ProviderInvalid, "unknown brslot 'always'");
		ExpectRejected(Wrap(R"(<br_external name="e" type="float" brshape="view" brfallback="f" braddressing="planar"><input name="name" type="string" value="x.y" /></br_external>)"),
			DiagnosticCode::ProviderInvalid, "unknown braddressing 'planar'");

		// A definition with no brhlsl implementation is a warning: it provides nothing, and the rest registers.
		const auto warned = library_text::Parse(Wrap(kRippleDef), "", "warn.mtlx");
		Require(!warned.HasErrors() && Has(warned.diagnostics, DiagnosticCode::ProviderInvalid, Severity::Warning, "has no brhlsl implementation")
				&& warned.providers.empty(),
			"a definition without an implementation");
		// A missing file.
		const auto missing = materials::LoadProviderLibrary("no/such/library.mtlx", "");
		Require(Has(missing.diagnostics, DiagnosticCode::LoadFailed, Severity::Error, "does not read"), "a missing library file");
	}

	// A graph whose surface reads one custom node, `def`, of no file of its own (it binds by name).
	MaterialGraph RippleGraph(const CustomNodeDef& def, double scale) {
		MaterialGraphBuilder b("ripple_" + std::to_string(scale));
		const uint32_t d = b.AddCustomDef(def);
		const NodeId ripple = b.Custom(d, { Arg("scale", scale) }, "ripple");
		const NodeId s = b.Closure("br_slab", { Arg("roughness", MaterialGraphBuilder::Out(ripple)), Arg("diffuse_albedo", Value::Color3(0.5, 0.5, 0.5)) });
		b.Outputs().surface = MaterialGraphBuilder::Out(s);
		return b.Build();
	}

	MaterialGraph PlainGraph() {
		MaterialGraphBuilder b("plain");
		const NodeId s = b.Closure("br_slab", { Arg("roughness", 0.4), Arg("diffuse_albedo", Value::Color3(0.6, 0.3, 0.2)) });
		b.Outputs().surface = MaterialGraphBuilder::Out(s);
		return b.Build();
	}

	void TestLateRegistration() {
		const materials::ProviderLibrary library = library_text::Parse(kLibrary, "TestHost/", "test.mtlx");
		const CustomNodeDef ripple = *library.FindNode("ND_test_ripple");

		materials::ProviderSet set;
		{
			ProviderRegistry host;
			RegisterHostProviders(host);
			Require(set.Register(host).Ok(), "the host's providers register");
		}
		const uint64_t hostRevision = set.Revision();

		// Two materials compile with the library not registered: the ripple's program leaves its name unbound (its proxy); the plain
		// one binds everything. The host notes each by its key.
		materials::ProviderDependents dependents;
		std::map<uint64_t, MaterialGraph> materials{ { 1u, RippleGraph(ripple, 2.0) }, { 2u, PlainGraph() }, { 3u, RippleGraph(ripple, 4.0) } };
		std::map<uint64_t, uint32_t> compiles;
		std::map<uint64_t, CompileResult> results;
		const auto compile = [&](uint64_t key) {
			const auto registry = set.Snapshot();
			results[key] = CompileMaterial(materials.at(key), *registry);
			++compiles[key];
			dependents.Note(key, results[key].unboundNames);
		};
		for (const auto& [key, graph] : materials) compile(key);
		Require(results[1].proxy && Has(results[1].diagnostics, DiagnosticCode::CustomUnresolved, Severity::Error)
				&& results[1].unboundNames == std::vector<std::string>({ "ND_test_ripple" }),
			"the ripple's program before its library: the proxy, the name unbound");
		Require(results[2].Ok() && !results[2].proxy && results[2].unboundNames.empty(), "the plain program binds everything");
		Require(dependents.Size() == 2u, "the dependents: the two ripple materials");

		// The registration: the listener hears the library's names, and exactly the materials that left one unbound recompile.
		std::vector<std::string> heard;
		const uint64_t listener = set.Listen([&](const std::vector<std::string>& names) { heard = names; });
		const auto registered = set.Register(library);
		Require(registered.Ok() && registered.names.size() == 3u && set.Revision() == hostRevision + 1u, "the library registers");
		Require(heard == registered.names, "the listener hears the registered names");
		const std::vector<uint64_t> invalidated = dependents.TakeInvalidated(heard);
		Require(invalidated == std::vector<uint64_t>({ 1u, 3u }), "exactly the materials with the name unbound are invalidated");
		for (const uint64_t key : invalidated) compile(key);
		Require(compiles[1] == 2u && compiles[2] == 1u && compiles[3] == 2u, "only those recompiled");
		Require(results[1].Ok() && !results[1].proxy && !HasErrors(results[1].diagnostics) && results[1].unboundNames.empty(),
			"the ripple's program after its library:\n" + FormatDiagnostics(results[1].diagnostics));
		Require(dependents.Size() == 0u, "no dependents left");
		// The program's HLSL includes the library's file, and records the resource sets its provider reads.
		const GeneratedProgram source = GenerateProgramHlsl(*results[1].program, *set.Snapshot());
		Require(source.ok && source.source.find("#include \"TestHost/test_ripple.hlsli\"") != std::string::npos, "the provider's file is included");
		Require(source.resources == std::vector<std::string>({ "test.atlas", "test.frame" }), "the program's resource sets");
		Require(GenerateProgramHlsl(*results[2].program, *set.Snapshot()).resources.empty(), "a program of no provider reads none");
		// The provider's version enters the program's identity.
		Require(std::find(results[1].program->providerVersions.begin(), results[1].program->providerVersions.end(),
					std::pair<std::string, uint32_t>("ND_test_ripple", 3u)) != results[1].program->providerVersions.end(),
			"the provider's version is in the program");

		// Registering the library again adds nothing: its names are taken, and the listener does not hear it.
		heard.clear();
		const auto again = set.Register(library);
		Require(!again.Ok() && Has(again.diagnostics, DiagnosticCode::ProviderDuplicate, Severity::Error) && heard.empty()
				&& set.Revision() == hostRevision + 1u,
			"a second registration of the same names");
		set.Unlisten(listener);
		ProviderRegistration late;
		late.name = "test.late";
		late.type = { BaseType::Float, Space::None };
		Require(set.Register(late).Ok() && heard.empty(), "an unlistened registration is not heard");
	}

	struct TempDir {
		std::filesystem::path path;
		TempDir() {
			path = std::filesystem::temp_directory_path() / ("ProviderLibraryTests_" + std::to_string(static_cast<size_t>(std::time(nullptr))));
			std::filesystem::remove_all(path);
			std::filesystem::create_directories(path);
		}
		~TempDir() {
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}
	};

	void TestResourceSets() {
		const materials::ProviderLibrary library = library_text::Parse(kLibrary, "TestHost/", "test.mtlx");
		ProviderRegistry registry;
		RegisterHostProviders(registry);
		for (const ProviderRegistration& p : library.providers) Require(registry.Register(p).empty(), "registers");
		const CompileResult ripple = CompileMaterial(RippleGraph(*library.FindNode("ND_test_ripple"), 2.0), registry);
		const CompileResult plain = CompileMaterial(PlainGraph(), registry);
		Require(ripple.Ok() && plain.Ok(), "the programs compile");
		const GeneratedProgram rippleSource = GenerateProgramHlsl(*ripple.program, registry);
		const GeneratedProgram plainSource = GenerateProgramHlsl(*plain.program, registry);

		TempDir temp;
		{
			materials::ProgramSourceStore store(temp.path / "generated", temp.path / "archive");
			Require(store.Resources()->names.empty() && store.Resources()->revision == 0u, "an empty store reads no resource set");
			Require(store.Ensure(plainSource).ok && store.Resources()->revision == 0u, "a program of no provider adds none");
			Require(store.Ensure(rippleSource).ok, "the ripple's program is written");
			const auto set = store.Resources();
			Require(set->revision == 1u && set->names == std::vector<std::string>({ "test.atlas", "test.frame" }), "the union after the ripple");
			Require(set->Covering(rippleSource.resources) == 1u && set->Covering(plainSource.resources) == 0u, "the revision covering a program");
			const std::vector<std::string> unknown{ "test.other" };
			Require(set->Covering(unknown) == 0u, "a set not in the union is covered by no revision");
			Require(store.AddResources(unknown) == 2u && store.Resources()->revision == 2u, "a set joins at the next revision");
			Require(store.AddResources(unknown) == 2u && store.Resources()->revision == 2u, "a set joins once");
			// The offline compile's set: the union over the programs it compiled.
			std::string error;
			Require(store.WriteResourceSet(std::vector<GeneratedProgram>{ plainSource, rippleSource }, error), "the resource set is written: " + error);
			const auto slots = store.WriteResourceSlots("// test.atlas test.frame\n", 2u, error);
			Require(slots && slots->includePath.starts_with(std::string(materials::kProgramsShaderPrefix) + "r_")
					&& std::filesystem::exists(store.ArchiveDirectory() / slots->includePath.substr(slots->includePath.find('/') + 1u)),
				"the resource slot file is written and archived");
		}
		{
			// A later launch starts from the offline compile's set.
			materials::ProgramSourceStore store(temp.path / "generated2", temp.path / "archive");
			const auto set = store.Resources();
			Require(set->revision == 1u && set->names == std::vector<std::string>({ "test.atlas", "test.frame" }), "the seeded set");
			Require(set->Covering(rippleSource.resources) == 1u, "the seed covers the offline compile's programs");
		}
	}

} // namespace

namespace {

	// Record lists (OP9.2; plan §11.5): a library's brrecord list, its record layout, the link's rules for list reads, the
	// generated accessor, and the reference's three missing cases (compile: unregistered; frame: no list at the sample; sample:
	// an index at or past the count), each its default.
	constexpr const char* kRecordLibrary = R"(<?xml version="1.0"?>
<materialx version="1.39">
  <br_external name="splats" brshape="view" brexport="Splats::Records" brstate="Splats::State" braddressing="world-planar"
               brresources="splats.frame" brrecord="center:vector2, radius:float, tint:color3, tex:filename, layer:integer">
    <input name="name" type="string" value="splats.list" />
  </br_external>
  <br_external name="height" type="float" brshape="host">
    <input name="name" type="string" value="splats.height" />
  </br_external>
</materialx>
)";

	void TestRecordLists() {
		// The schema and its layout: a field does not cross a row.
		const std::optional<std::vector<RecordField>> schema = ParseRecordSchema("a:float, b:vector3, c:filename, d:vector2, e:boolean");
		Require(schema && schema->size() == 5u, "the schema parses");
		std::vector<RecordField> laid = *schema;
		const uint32_t stride = LayoutRecord(laid);
		Require(laid[0].word == 0u && laid[1].word == 1u && laid[2].word == 4u && laid[3].word == 8u && laid[4].word == 10u && stride == 3u,
			"the layout: " + FormatRecordSchema(laid) + " stride " + std::to_string(stride));
		Require(!ParseRecordSchema("a:float, a:float") && !ParseRecordSchema("a:matrix44") && !ParseRecordSchema("a") && !ParseRecordSchema("a:surface"),
			"repeated names, matrices, untyped and surface fields do not parse");

		const materials::ProviderLibrary library = library_text::Parse(kRecordLibrary, "SplatsHost/", "splats.mtlx");
		Require(!library.HasErrors() && library.providers.size() == 2u, "the record library:\n" + FormatDiagnostics(library.diagnostics));
		const ProviderRegistration& list = library.providers[0];
		Require(list.IsRecordList() && list.type.base == BaseType::Integer && list.record.size() == 5u && list.FindField("tex")
				&& list.FindField("tex")->type == BaseType::Filename && (list.requirements.bits & kRequirePosition) != 0u,
			"the record list: " + FormatRecordSchema(list.record));
		ExpectRejected(Wrap(R"(<br_external name="e" brshape="host" brrecord="a:float"><input name="name" type="string" value="x.y" /></br_external>)"),
			DiagnosticCode::ProviderInvalid, "a brrecord list is a view");
		ExpectRejected(Wrap(R"(<br_external name="e" brshape="view" brrecord="a:float3"><input name="name" type="string" value="x.y" /></br_external>)"),
			DiagnosticCode::ProviderInvalid, "brrecord 'a:float3' does not parse");
		ProviderRegistry registry;
		RegisterHostProviders(registry);
		for (const ProviderRegistration& p : library.providers) Require(registry.Register(p).empty(), "registers " + p.name);
		Require(registry.Find("splats.list")->recordStride == 4u, "the registered stride");
		{
			ProviderRegistration noState = list;
			noState.name = "splats.nostate";
			noState.stateResource.clear();
			Require(Has(registry.Register(noState), DiagnosticCode::ProviderInvalid, Severity::Error, "no export or no state"), "a list without a state");
		}

		// A graph: the count, a tint at an index, a texture handle an image samples, and reads of an unregistered list.
		const auto build = [](int32_t index) {
			MaterialGraphBuilder b("splats_" + std::to_string(index));
			const NodeId count = b.ListCount("splats.list", MissingPolicy::Default, "count");
			const NodeId tint = b.ListGet("splats.list", "tint", BaseType::Color3, index, Value::Color3(0.2, 0.3, 0.4), MissingPolicy::Default, kWorkingColorSpace, "tint");
			const NodeId tex = b.ListGet("splats.list", "tex", BaseType::Filename, index, std::nullopt, MissingPolicy::Default, kWorkingColorSpace, "tex");
			const NodeId image = b.Node("image", BaseType::Color3, { Arg("file", MaterialGraphBuilder::Out(tex)), Arg("default", Value::Color3(0.9, 0.1, 0.1)) }, "image");
			const NodeId gone = b.ListCount("splats.gone", MissingPolicy::Default, "gone");
			const NodeId goneTint = b.ListGet("splats.gone", "tint", BaseType::Color3, 0, Value::Color3(0.7, 0.6, 0.5), MissingPolicy::Default, kWorkingColorSpace, "gone_tint");
			const NodeId albedo = b.Node("multiply", BaseType::Color3, { Arg("in1", MaterialGraphBuilder::Out(tint)), Arg("in2", MaterialGraphBuilder::Out(image)) });
			const NodeId s = b.Closure("br_slab", { Arg("diffuse_albedo", MaterialGraphBuilder::Out(albedo)), Arg("roughness", 0.5) });
			b.Outputs().surface = MaterialGraphBuilder::Out(s);
			MaterialGraph g = b.Build();
			g.outputs.blend.push_back({ "count", MaterialGraphBuilder::Out(count) });
			g.outputs.blend.push_back({ "tint", MaterialGraphBuilder::Out(tint) });
			g.outputs.blend.push_back({ "image", MaterialGraphBuilder::Out(image) });
			g.outputs.blend.push_back({ "gone", MaterialGraphBuilder::Out(gone) });
			g.outputs.blend.push_back({ "gone_tint", MaterialGraphBuilder::Out(goneTint) });
			return g;
		};
		const MaterialGraph graph = build(1);
		const LinkResult link = Link(graph, registry);
		Require(!HasErrors(link.diagnostics) && Has(link.diagnostics, DiagnosticCode::MissingProvider, Severity::Warning, "splats.gone"),
			"the link: the unregistered list is missing (a warning)\n" + FormatDiagnostics(link.diagnostics));
		ReferenceInputs inputs;
		inputs.texels = [](const TextureQuery& q) -> std::optional<std::array<double, 4>> {
			return q.file == "C:/t/b.png" ? std::optional<std::array<double, 4>>({ 0.5, 0.25, 1.0, 1.0 }) : std::nullopt;
		};
		const auto record = [](double r, const char* tex) {
			return RecordValues{ { "tint", Value::Color3(r, 0.5, 0.5) }, { "tex", Value::Filename(tex) } };
		};
		const auto blend = [&](const MaterialGraph& g, const LinkResult& l, const ReferenceInputs& in, const char* name) {
			MaterialReference ref(g, l, in);
			for (const auto& [n, port] : g.outputs.blend) {
				if (n == name) return ref.Evaluate(port);
			}
			throw std::runtime_error(std::string("no blend output ") + name);
		};
		// Frame missing: no list at the sample.
		Require(blend(graph, link, inputs, "count") == Value::Integer(0) && blend(graph, link, inputs, "tint") == Value::Color3(0.2, 0.3, 0.4)
				&& blend(graph, link, inputs, "image") == Value::Color3(0.9, 0.1, 0.1),
			"frame missing: count 0, the defaults");
		// Present: record 1's tint and texture.
		inputs.sample.lists["splats.list"] = { record(0.1, "C:/t/a.png"), record(0.8, "C:/t/b.png") };
		Require(blend(graph, link, inputs, "count") == Value::Integer(2) && blend(graph, link, inputs, "tint") == Value::Color3(0.8, 0.5, 0.5)
				&& blend(graph, link, inputs, "image") == Value::Color3(0.5, 0.25, 1.0),
			"record 1's fields");
		// Compile missing: the unregistered list's count is 0 and its field the default.
		Require(blend(graph, link, inputs, "gone") == Value::Integer(0) && blend(graph, link, inputs, "gone_tint") == Value::Color3(0.7, 0.6, 0.5),
			"compile missing: count 0, the default");
		// Sample missing: an index at the count; and a record without a texture.
		const MaterialGraph past = build(2);
		const LinkResult pastLink = Link(past, registry);
		Require(blend(past, pastLink, inputs, "tint") == Value::Color3(0.2, 0.3, 0.4) && blend(past, pastLink, inputs, "image") == Value::Color3(0.9, 0.1, 0.1),
			"sample missing: the defaults");
		inputs.sample.lists["splats.list"] = { record(0.1, ""), record(0.3, "") };
		Require(blend(graph, link, inputs, "image") == Value::Color3(0.9, 0.1, 0.1), "a record without a texture: the image's default");

		// The link rejects a list read of a value provider, a value read of a list, an unknown field and a field of another type.
		{
			MaterialGraphBuilder b("wrong");
			const NodeId a = b.ListCount("splats.height", MissingPolicy::Default, "a");
			const NodeId c = b.External("splats.list", { BaseType::Integer, Space::None }, Value::Integer(0), MissingPolicy::Default, kWorkingColorSpace, "c");
			const NodeId d = b.ListGet("splats.list", "nope", BaseType::Float, 0, Value::Float(0.0), MissingPolicy::Default, kWorkingColorSpace, "d");
			const NodeId e = b.ListGet("splats.list", "radius", BaseType::Color3, 0, Value::Color3(0.0, 0.0, 0.0), MissingPolicy::Default, kWorkingColorSpace, "e");
			const NodeId s = b.Closure("br_slab", { Arg("roughness", 0.5) });
			b.Outputs().surface = MaterialGraphBuilder::Out(s);
			MaterialGraph g = b.Build();
			for (const NodeId n : { a, c, d, e }) g.outputs.blend.push_back({ "w" + std::to_string(n), MaterialGraphBuilder::Out(n) });
			const LinkResult l = Link(g, registry);
			Require(Has(l.diagnostics, DiagnosticCode::ProviderTypeMismatch, Severity::Error, "splats.height is not a record list")
					&& Has(l.diagnostics, DiagnosticCode::ProviderTypeMismatch, Severity::Error, "is a record list, read through br_list_count")
					&& Has(l.diagnostics, DiagnosticCode::ProviderTypeMismatch, Severity::Error, "has no field nope")
					&& Has(l.diagnostics, DiagnosticCode::ProviderTypeMismatch, Severity::Error, "field radius of splats.list is float"),
				"the link's list rules:\n" + FormatDiagnostics(l.diagnostics));
		}

		// Generated: the accessor over the export and the state, the handle as data, the image sampling it as MATERIALS_ROLE_DATA.
		MaterialGraph program = graph; // blend exports are float-valued: the counts are compared above, by the reference
		std::erase_if(program.outputs.blend, [](const BlendExport& b) { return b.name == "count" || b.name == "gone"; });
		const CompileResult compiled = CompileMaterial(program, registry);
		Require(compiled.Ok(), "the list program compiles:\n" + FormatDiagnostics(compiled.diagnostics));
		Require(compiled.program->roles.empty(), "a texture handle from data takes no binding role");
		const GeneratedProgram g = GenerateProgramHlsl(*compiled.program, registry);
		Require(g.ok, "the list program generates:\n" + FormatDiagnostics(g.diagnostics));
		const auto has = [&](const std::string& text) { return g.source.find(text) != std::string::npos; };
		Require(has("MaterialsListOpen(0u, c, OptionalResourceDescriptorIndex(Splats::Records), OptionalResourceDescriptorIndex(Splats::State), 4u)")
				&& has("MaterialsDataTexture(") && has("MaterialsTextureValid(") && has(".role, ") && has("MaterialsNullTexture()"),
			"the generated list reads:\n" + g.source);
		Require(g.lists.size() == 1u && g.lists[0].provider == "splats.list" && g.lists[0].stride == 4u && g.resources == std::vector<std::string>({ "splats.frame" }),
			"the program's lists and resource sets");
		Require(g.samples.size() == 1u && g.samples[0].data, "the image's sample is from data");
	}

	// The serialized form (W88, OP9.7b): the elements MaterialX reads, written and read back, give the same library; the module's
	// loader reads it without a reader and the document with one, alike; a changed document warns, another version fails.
	void TestSerializedForm() {
		const auto same = [](const materials::ProviderLibrary& a, const materials::ProviderLibrary& b) {
			if (a.providers.size() != b.providers.size() || a.nodes.size() != b.nodes.size()) return false;
			for (size_t i = 0; i < a.providers.size(); ++i) {
				const auto &p = a.providers[i], &q = b.providers[i];
				if (p.name != q.name || p.version != q.version || p.shape != q.shape || p.hlslFile != q.hlslFile || p.resources != q.resources
					|| p.requirements != q.requirements || p.record != q.record || p.type.base != q.type.base)
					return false;
			}
			for (size_t i = 0; i < a.nodes.size(); ++i) {
				if (a.nodes[i].name != b.nodes[i].name || a.nodes[i].inputs.size() != b.nodes[i].inputs.size()) return false;
			}
			return true;
		};
		for (const char* text : { kLibrary, kShapes, kRecordLibrary }) {
			std::string error;
			const materials::LibraryElement root = library_text::Read(text);
			const std::string bytes = materials::SerializeLibraryDocument(root, materials::LibrarySourceHash(text));
			const auto read = materials::DeserializeLibraryDocument(bytes, error);
			Require(read && read->root == root && read->sourceHash == materials::LibrarySourceHash(text), "the serialized elements read back: " + error);
			const auto direct = library_text::Parse(text, "TestHost/");
			const auto serial = materials::BuildProviderLibrary(read->root, "TestHost/");
			Require(!direct.HasErrors() && same(direct, serial), "the serialized form gives the document's library");
			std::string corrupt = bytes;
			corrupt[4] = 9; // the version
			Require(!materials::DeserializeLibraryDocument(corrupt, error) && error.find("version") != std::string::npos, "another version does not read");
		}
		// Through the loader, from files.
		const std::filesystem::path dir = std::filesystem::temp_directory_path() / ("ProviderLibraryTests_serial_" + std::to_string(static_cast<size_t>(std::time(nullptr))));
		std::filesystem::create_directories(dir);
		const std::filesystem::path document = dir / "test.mtlx";
		const auto write = [](const std::filesystem::path& path, const std::string& bytes) {
			std::ofstream out(path, std::ios::binary);
			out << bytes;
		};
		write(document, kLibrary);
		materials::SetLibraryDocumentReader(nullptr);
		Require(Has(materials::LoadProviderLibrary(document, "TestHost/").diagnostics, DiagnosticCode::LoadFailed, Severity::Error, "has no serialized form"),
			"a document without its serialized form and no reader");
		write(materials::SerializedLibraryPath(document),
			materials::SerializeLibraryDocument(library_text::Read(kLibrary), materials::LibrarySourceHash(kLibrary)));
		const auto fromSerial = materials::LoadProviderLibrary(document, "TestHost/");
#if MATERIALS_TESTS_MTLX
		materials::mtlx::InstallLibraryDocumentReader();
#else
		materials::SetLibraryDocumentReader([](const std::filesystem::path& path, std::string&) -> std::optional<materials::LibraryElement> {
			std::ifstream in(path, std::ios::binary);
			return library_text::Read(std::string(std::istreambuf_iterator<char>(in), {}));
		});
#endif
		Require(materials::HasLibraryDocumentReader(), "the reader is installed");
		const auto fromDocument = materials::LoadProviderLibrary(document, "TestHost/");
		materials::SetLibraryDocumentReader(nullptr);
		Require(!fromSerial.HasErrors() && fromSerial.diagnostics.empty() && same(fromSerial, fromDocument), "both forms through the loader give one library:\n" +
				FormatDiagnostics(fromSerial.diagnostics) + FormatDiagnostics(fromDocument.diagnostics));
		write(document, std::string(kLibrary) + "<!-- edited -->\n");
		const auto stale = materials::LoadProviderLibrary(document, "TestHost/");
		Require(!stale.HasErrors() && Has(stale.diagnostics, DiagnosticCode::ProviderInvalid, Severity::Warning, "another version of the document"),
			"a changed document warns:\n" + FormatDiagnostics(stale.diagnostics));
		std::error_code ec;
		std::filesystem::remove_all(dir, ec);
	}

} // namespace

int main() {
	try {
		TestParse();
		TestMalformed();
		TestProviderShapes();
		TestLateRegistration();
		TestResourceSets();
		TestRecordLists();
		TestSerializedForm();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "FAIL: %s\n", e.what());
		return 1;
	}
	std::printf("PASS: ProviderLibraryTests\n");
	return 0;
}
