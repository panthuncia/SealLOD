// Provider libraries (Materials_Overhaul_Plan.md §11.4, OP8.2; Materials/ProviderLibrary.h): a library read into providers and
// custom node definitions; a malformed one's diagnostics, and nothing registered from it; a late registration that recompiles
// exactly the program whose link left the name unbound; the provider resource sets a program records and the store's union of
// them. CPU only: no host, no device.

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
		const materials::ProviderLibrary library = materials::ParseProviderLibrary(kLibrary, "TestHost/", "test.mtlx");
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
		const materials::ProviderLibrary library = materials::ParseProviderLibrary(kShapes, "ShapesHost/", "shapes.mtlx");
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
		const materials::ProviderLibrary library = materials::ParseProviderLibrary(text, "TestHost/", "bad.mtlx");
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
		ExpectRejected("<materialx><nodedef name=\"a\">", DiagnosticCode::LoadFailed, "line 1: <nodedef> is not closed");
		ExpectRejected("<materialx>\n<nodedef name=\"a\"></implementation>\n</materialx>", DiagnosticCode::LoadFailed, "line 2: </implementation> closes <nodedef>");
		ExpectRejected("<document/>", DiagnosticCode::LoadFailed, "not <materialx>");
		ExpectRejected(Wrap(std::string(kRippleDef) + R"(<implementation name="I" nodedef="ND_missing" target="brhlsl" file="f" function="F" />)"),
			DiagnosticCode::ProviderInvalid, "names node definition 'ND_missing'");
		ExpectRejected(Wrap(std::string(kRippleDef) + kRippleDef), DiagnosticCode::ProviderDuplicate, "node definition ND_r appears twice");
		ExpectRejected(Wrap(std::string(kRippleDef) + R"(<implementation name="I" nodedef="ND_r" target="brhlsl" file="f" />)"),
			DiagnosticCode::ProviderInvalid, "needs a file and a function");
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
			DiagnosticCode::ProviderInvalid, "input x has unknown type 'float3'");
		ExpectRejected(Wrap(R"(<br_external name="e" type="float"><input name="default" type="float" value="0" /></br_external>)"),
			DiagnosticCode::ProviderInvalid, "has no name input");
		ExpectRejected(Wrap(R"(<br_external name="e" type="float" brdomain="sky"><input name="name" type="string" value="x.y" /></br_external>)"),
			DiagnosticCode::ProviderInvalid, "unknown brdomain 'sky'");
		ExpectRejected(Wrap(R"(<br_external name="e" type="float" brslot="always"><input name="name" type="string" value="x.y" /></br_external>)"),
			DiagnosticCode::ProviderInvalid, "unknown brslot 'always'");
		ExpectRejected(Wrap(R"(<br_external name="e" type="float" brshape="view" brfallback="f" braddressing="planar"><input name="name" type="string" value="x.y" /></br_external>)"),
			DiagnosticCode::ProviderInvalid, "unknown braddressing 'planar'");
		ExpectRejected("<materialx attr=\"a &bogus; b\" />", DiagnosticCode::LoadFailed, "unknown entity &bogus;");

		// A definition with no brhlsl implementation is a warning: it provides nothing, and the rest registers.
		const auto warned = materials::ParseProviderLibrary(Wrap(kRippleDef), "", "warn.mtlx");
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
		const materials::ProviderLibrary library = materials::ParseProviderLibrary(kLibrary, "TestHost/", "test.mtlx");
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
		const materials::ProviderLibrary library = materials::ParseProviderLibrary(kLibrary, "TestHost/", "test.mtlx");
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

int main() {
	try {
		TestParse();
		TestMalformed();
		TestProviderShapes();
		TestLateRegistration();
		TestResourceSets();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "FAIL: %s\n", e.what());
		return 1;
	}
	std::printf("PASS: ProviderLibraryTests\n");
	return 0;
}
