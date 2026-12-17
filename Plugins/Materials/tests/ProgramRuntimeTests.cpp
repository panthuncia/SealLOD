// The program runtime with no host (Materials_Overhaul_Plan.md §11.1, OP6b.2): programs registered by content key, instances
// bound, released, reused after their grace, dynamic and per-instance values packed, programs retired. OP6b.2c: program files and
// their archive, the displacement dispatch, the proxy program, coalescing, footprint feedback, the record pool's growth and the
// record words per bin.

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cmath>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

#include "Materials/ComposePlans.h"
#include "Materials/MaterialDynamicRecord.h"
#include "Materials/OverlaySources.h"
#include "Materials/ProgramFeedback.h"
#include "Materials/ProgramRuntime.h"
#include "Materials/ProgramSourceStore.h"
#include "Materials/ProxyProgram.h"
#include "Materials/SurfaceContract.h"
#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialGraph.h"
#include "SlabCore/MaterialGraphSerial.h"
#include "SlabCore/MaterialHlsl.h"
#include "SlabCore/MaterialLibrary.h"
#include "SlabCore/MaterialProviders.h"

using namespace slab::mg;

namespace {

	void Require(bool condition, const std::string &message) {
		if (!condition) throw std::runtime_error(message);
	}

	ProviderRegistry &Host() {
		static ProviderRegistry registry = [] {
			ProviderRegistry r;
			RegisterHostProviders(r);
			ProviderRegistration scale; // a host's displacement scale (W37)
			scale.name = "test.displacement_scale";
			scale.type = { BaseType::Float, Space::None };
			scale.domain = ProviderDomain::Field;
			r.Register(std::move(scale));
			return r;
		}();
		return registry;
	}

	materials::ProgramSource Make(const MaterialGraph &graph, const std::string &material, const CompileOptions &options = {}) {
		CompileResult compiled = CompileMaterial(graph, Host(), options);
		Require(compiled.Ok() && !HasErrors(compiled.diagnostics), material + " does not compile:\n" + FormatDiagnostics(compiled.diagnostics));
		Require(compiled.program->fitted && !compiled.program->fits.empty(), material + " has no fit plans");
		materials::ProgramSource source;
		source.material = material;
		source.program = compiled.program;
		source.instance = compiled.instance;
		source.source = GenerateProgramHlsl(*compiled.program, Host());
		Require(source.source.ok, material + " does not generate");
		return source;
	}

	// A program with a per-frame slot (material.fade) and a per-instance slot (instance.tint).
	materials::ProgramSource Valued() {
		MaterialGraphBuilder b("runtime_valued");
		const NodeId tint = b.External("instance.tint", { BaseType::Color3, Space::None }, Value::Color3(1, 1, 1));
		const NodeId fade = b.External("material.fade", { BaseType::Float, Space::None }, Value::Float(1.0));
		const NodeId albedo = b.Node("multiply", BaseType::Color3, { Arg("in1", MaterialGraphBuilder::Out(tint)), Arg("in2", Value::Color3(0.5, 0.4, 0.3)) }, "albedo");
		const NodeId s = b.Closure("br_slab", { Arg("diffuse_albedo", MaterialGraphBuilder::Out(albedo)), Arg("roughness", MaterialGraphBuilder::Out(fade)),
											   Arg("diffuse_roughness", 0.25) }, "s");
		b.Outputs().surface = MaterialGraphBuilder::Out(s);
		return Make(b.Build(), "valued");
	}

	materials::ProgramSource Plain() {
		library::OpenPBRSurfaceArguments arguments;
		arguments.name = "runtime_plain";
		arguments.baseColor = { 0.7, 0.2, 0.1 };
		return Make(library::BuildOpenPBRSurface(arguments), "plain");
	}

	const CompileOptions &FamilyOptions() {
		static const CompileOptions options = [] {
			CompileOptions o;
			o.families.push_back(library::OpenPBRSurfaceFamily());
			return o;
		}();
		return options;
	}

	// A texture read as the family's canonical slot reads (MaterialLibrary.cpp: colour slots sRGB, roughness from green), so
	// members differ only in which slots are bound.
	library::TextureSlot Texture(const std::string &file, ColorSpace space = ColorSpace::SrgbRec709, uint8_t channel = 0) {
		library::TextureSlot slot;
		slot.file = file;
		slot.colorSpace = space;
		slot.channels = { channel, 1, 2, 3 };
		return slot;
	}

	// Members of the OpenPBR family: a textured base colour (the child), and textured base colour and roughness (its parent).
	materials::ProgramSource FamilyChild() {
		library::OpenPBRSurfaceArguments arguments;
		arguments.name = "runtime_family";
		arguments.baseColorTexture = Texture("child_base.png");
		return Make(library::BuildOpenPBRSurface(arguments), "child", FamilyOptions());
	}
	materials::ProgramSource FamilyParent() {
		library::OpenPBRSurfaceArguments arguments;
		arguments.name = "runtime_family";
		arguments.baseColorTexture = Texture("parent_base.png");
		arguments.roughnessTexture = Texture("parent_rough.png", ColorSpace::Data, 1);
		return Make(library::BuildOpenPBRSurface(arguments), "parent", FamilyOptions());
	}
	// A displacing program: its height texture drives the displacement output.
	materials::ProgramSource Displacing() {
		library::OpenPBRSurfaceArguments arguments;
		arguments.name = "runtime_displacing";
		arguments.heightTexture = Texture("height.png");
		arguments.displacement = true;
		arguments.displacementMax = 0.25;
		return Make(library::BuildOpenPBRSurface(arguments), "displacing");
	}
	// The same displacement under another surface (a metallic, rough base): another program, an equal displacement slice.
	materials::ProgramSource DisplacingMetal() {
		library::OpenPBRSurfaceArguments arguments;
		arguments.name = "runtime_displacing_metal";
		arguments.heightTexture = Texture("height.png");
		arguments.displacement = true;
		arguments.displacementMax = 0.25;
		arguments.metalness = 1.0;
		arguments.roughnessTexture = Texture("rough.png", ColorSpace::Data, 1);
		return Make(library::BuildOpenPBRSurface(arguments), "displacing_metal");
	}

	// A programmable coverage (class 3): coverage from time, in mask mode.
	materials::ProgramSource Dissolving() {
		MaterialGraphBuilder b("runtime_dissolving");
		const NodeId t = b.Node("time", BaseType::Float, {}, "t");
		const NodeId c = b.Node("sin", BaseType::Float, { Arg("in", MaterialGraphBuilder::Out(t)) }, "c");
		const NodeId s = b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0.5, 0.5, 0.5)) }, "s");
		b.Outputs().surface = MaterialGraphBuilder::Out(s);
		b.Outputs().coverage = MaterialGraphBuilder::Out(c);
		b.Outputs().alphaMode = AlphaMode::Mask;
		b.Outputs().alphaCutoff = b.Float(0.5);
		return Make(b.Build(), "dissolving");
	}

	// Every texture is streamed, its streaming id 100 + its role.
	const materials::ResolveProgramTexture kStreamed = [](uint32_t role, const RoleBinding &) {
		materials::ProgramTextureBinding t;
		t.descriptorIndex = role;
		t.streamingTextureID = 100u + role;
		return t;
	};

	const materials::ResolveProgramTexture kResolve = [](uint32_t, const RoleBinding &) { return materials::ProgramTextureBinding{}; };

	materials::InstanceHandle Bind(materials::ProgramRuntime &runtime, uint32_t program) {
		const auto &entry = runtime.Program(program);
		const materials::InstanceHandle handle = runtime.AddInstance(program, entry.source.instance, kResolve);
		runtime.Retain(handle);
		return handle;
	}

	void TestProgramsAndInstances() {
		materials::ProgramRuntime runtime;
		const auto valued = Valued();
		const auto plain = Plain();
		Require(runtime.Find(valued.source.fileName) == materials::kNoProgram, "an empty runtime finds nothing");
		const uint32_t a = runtime.Add(valued);
		const uint32_t b = runtime.Add(plain);
		Require(a == 0u && b == 1u && runtime.Find(valued.source.fileName) == a && runtime.Find(plain.source.fileName) == b, "programs by key");
		Require(runtime.Program(a).dynamicLayout.slots.size() == 1u && runtime.Program(a).instanceLayout.slots.size() == 1u, "the value layouts");
		Require(runtime.Program(b).dynamicLayout.slots.empty(), "the plain program has no per-frame slot");

		const materials::InstanceHandle a0 = Bind(runtime, a), a1 = Bind(runtime, a), b0 = Bind(runtime, b);
		Require(runtime.ProgramOf(a0) == a && runtime.ProgramOf(a1) == a && runtime.ProgramOf(b0) == b, "instance programs");
		Require(runtime.Program(a).instances == 2u && runtime.Program(b).instances == 1u, "instance counts");
		materials::ProgramStorage storage;
		runtime.BuildStorage(storage);
		Require(storage.rows.size() == 3u && storage.rows[a0.Row()].program == a && storage.rows[b0.Row()].program == b, "rows");
		Require(storage.rows[a0.Row()].constantOffset != storage.rows[a1.Row()].constantOffset, "each instance has its own block");
		Require(storage.constants.size() * 16u == runtime.Instances().Constants().size(), "the constant pool");

		// A second handle keeps the row; the last release frees it, and the next instance of its layout reuses it.
		runtime.Retain(a1);
		runtime.Release(a1);
		Require(runtime.Instances().FreeRows() == 0u, "a held row is not freed");
		runtime.Release(a1);
		Require(runtime.Instances().FreeRows() == 1u && runtime.Program(a).instances == 1u, "the last release frees the row");
		const materials::InstanceHandle a2 = Bind(runtime, a);
		Require(a2.Row() == a1.Row() && a2 != a1, "a freed row is reused by its layout, under a new generation");
		// Releasing past the last use: the freed instance's handle is stale, so the extra release is refused, not counted (W8).
		Require(runtime.Release(b0) && !runtime.Release(b0) && runtime.Program(b).instances == 0u, "a release past the last is refused");

		// Held in its grace (instanceGraceCommits): live without uses, so a further release is a caller's error and throws.
		materials::ProgramRuntime::Config graceConfig;
		graceConfig.instanceGraceCommits = 2u;
		materials::ProgramRuntime graced(graceConfig);
		const materials::InstanceHandle g = Bind(graced, graced.Add(Plain()));
		Require(graced.Release(g) && graced.IsLive(g), "a released instance stays live through its grace");
		bool threw = false;
		try {
			graced.Release(g);
		} catch (const std::logic_error &) {
			threw = true;
		}
		Require(threw, "a live instance released more often than retained throws");
	}

	// W8: a handle kept past its instance's release is refused by every call, also after another instance took its row, and the
	// row's new instance is untouched by it.
	void TestStaleHandles() {
		materials::ProgramRuntime runtime;
		const uint32_t a = runtime.Add(Valued());
		const materials::InstanceHandle old = Bind(runtime, a);
		Require(runtime.IsLive(old) && old.Valid() && !materials::InstanceHandle{}.Valid(), "a live handle; a default one names nothing");
		Require(runtime.Release(old) && !runtime.IsLive(old), "the last release makes the handle stale");
		const materials::InstanceHandle taker = Bind(runtime, a);
		Require(taker.Row() == old.Row() && taker.Generation() != old.Generation(), "another instance takes the row");
		Require(!runtime.IsLive(old) && runtime.IsLive(taker), "the old handle stays stale");
		Require(!runtime.Retain(old) && !runtime.Release(old), "a stale handle is refused (retain, release)");
		Require(runtime.ProgramOf(old) == materials::kNoProgram && runtime.Uses(old) == 0u, "a stale handle names no program and has no use");
		Require(!runtime.ReplaceInstance(old, a, runtime.Program(a).source.instance, kResolve), "a stale handle cannot repack the row");
		Require(!runtime.CopyInstance(old, a).Valid() && runtime.DisplacementTextures(old).empty() && !runtime.HasFamilyData(old),
				"nor be copied or read");
		Require(!runtime.AddFamilyInstance(a, old) && !runtime.ReplaceWithFamilyInstance(taker, a, old), "nor lend its family data");
		runtime.SetDynamicValues({ { old, { { "material.fade", { 0.7f, 0, 0, 0 } } } } });
		materials::ProgramStorage storage;
		runtime.BuildStorage(storage);
		Require(storage.dynamicOffsets[taker.Row()] == UINT32_MAX, "values set through a stale handle do not reach the row's new instance");
		Require(runtime.Uses(taker) == 1u && runtime.Release(taker) && runtime.Instances().FreeRows() == 1u, "the new instance's uses are its own");
	}

	void TestValues() {
		materials::ProgramRuntime runtime;
		const uint32_t a = runtime.Add(Valued());
		const uint32_t b = runtime.Add(Plain());
		const materials::InstanceHandle a0 = Bind(runtime, a), b0 = Bind(runtime, b);
		runtime.SetDynamicValues({ { a0, { { "material.fade", { 0.3f, 0, 0, 0 } } } }, { b0, { { "material.fade", { 0.6f, 0, 0, 0 } } } } });
		runtime.SetObjectValue(42u, "instance.tint", std::array<float, 4>{ 0.9f, 0.5f, 0.2f, 0.0f });
		materials::ProgramStorage storage;
		runtime.BuildStorage(storage);
		Require(storage.dynamicOffsets.size() >= 64u && storage.dynamicOffsets[b0.Row()] == UINT32_MAX, "a program without the slot has no record");
		const uint32_t first = storage.dynamicOffsets[a0.Row()];
		Require(first != UINT32_MAX && first >= 1u, "the per-frame record");
		std::vector<std::optional<Value>> slots{ Value::Float(0.3) };
		const auto expected = materials::PackDynamicRecord(runtime.Program(a).dynamicLayout, slots);
		Require(first + expected.size() <= storage.dynamic.size(), "the record fits the pool");
		for (size_t r = 0; r < expected.size(); ++r) Require(storage.dynamic[first + r] == expected[r], "the per-frame record's words");
		const uint32_t record = materials::FindInstanceRecord(storage.instanceRecords, 42u, a);
		Require(record != materials::kInstanceRecordEmpty && record < storage.dynamic.size(), "the object's record for the program with the slot");
		Require(materials::FindInstanceRecord(storage.instanceRecords, 42u, b) == materials::kInstanceRecordEmpty, "none for the program without it");
		runtime.SetObjectValue(42u, "instance.tint", std::nullopt);
		runtime.BuildStorage(storage);
		Require(materials::FindInstanceRecord(storage.instanceRecords, 42u, a) == materials::kInstanceRecordEmpty, "a cleared value has no record");
	}

	void TestGraceAndRetirement() {
		materials::ProgramRuntime runtime({ .retireIdleCommits = 3u, .instanceGraceCommits = 2u });
		const auto plain = Plain();
		const uint32_t a = runtime.Add(Valued());
		const uint32_t b = runtime.Add(plain);
		const materials::InstanceHandle a0 = Bind(runtime, a);
		const materials::InstanceHandle b0 = Bind(runtime, b);
		runtime.Release(b0);
		Require(runtime.Instances().FreeRows() == 0u && runtime.Program(b).instances == 1u, "a released row waits for its grace");
		runtime.Tick();
		runtime.Tick();
		Require(runtime.Instances().FreeRows() == 0u, "still in its grace after two commits");
		runtime.Tick();
		Require(runtime.Instances().FreeRows() == 1u && runtime.Program(b).instances == 0u, "freed after the grace");
		// Idle since the free: retired after three commits with no instance, unless kept.
		const uint32_t kept[] = { b };
		Require(runtime.Tick(kept).empty() && runtime.Tick(kept).empty() && runtime.Tick(kept).empty(), "a kept program does not retire");
		Require(runtime.Tick().empty() && runtime.Tick().empty(), "idle for two commits");
		const auto retired = runtime.Tick();
		Require(retired.size() == 1u && retired[0] == b && runtime.Program(b).retired, "retired after three idle commits");
		Require(!runtime.Program(a).retired && runtime.ProgramOf(a0) == a, "a program with an instance stays");
		Require(runtime.Find(plain.source.fileName) == materials::kNoProgram && runtime.Add(plain) == 2u, "a retired key makes a new entry");
		// Retained again within its grace: not freed.
		runtime.Release(a0);
		runtime.Retain(a0);
		for (int i = 0; i < 4; ++i) runtime.Tick();
		Require(runtime.Program(a).instances == 1u && !runtime.Program(a).retired, "a row retained in its grace is kept");
	}

	struct TempDir {
		std::filesystem::path path;
		TempDir() {
			path = std::filesystem::temp_directory_path() / ("ProgramRuntimeTests_" + std::to_string(std::hash<std::filesystem::path>{}(std::filesystem::current_path()) ^
																						   static_cast<size_t>(std::time(nullptr))));
			std::filesystem::remove_all(path);
			std::filesystem::create_directories(path);
		}
		~TempDir() {
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}
	};

	std::string ReadText(const std::filesystem::path &file) {
		std::ifstream in(file, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
	}

	void TestSourcesAndDisplacement() {
		TempDir temp;
		std::vector<std::string> logs;
		materials::ProgramSourceStore store(temp.path / "generated", temp.path / "archive", [&](materials::LogLevel, const std::string &m) { logs.push_back(m); });
		materials::ProgramRuntime runtime;
		const auto plain = Plain();
		const auto first = runtime.Register(plain, store);
		Require(first.program == 0u && first.added && first.error.empty(), "a program registers");
		Require(runtime.Register(plain, store).program == 0u && !runtime.Register(plain, store).added, "registered again: the same entry");
		const std::string fileName = plain.source.fileName;
		Require(runtime.Program(0).includePath == std::string(materials::kProgramsShaderPrefix) + fileName, "the include path");
		Require(ReadText(store.GeneratedDirectory() / fileName) == plain.source.source && ReadText(store.ArchiveDirectory() / fileName) == plain.source.source,
				"the file and its archive copy");
		Require(runtime.Program(0).displacementCase == 0u && materials::DisplacementCase(plain.source) == 0u, "a plain program is no displacement case");

		// The displacement case joins the dispatch, whose file names the program's.
		const auto displacing = Displacing();
		const uint32_t caseId = materials::DisplacementCase(displacing.source);
		Require(caseId != 0u, "a displacing program is a case");
		const auto d = runtime.Register(displacing, store);
		Require(d.program == 1u && runtime.Program(1).displacementCase == caseId, "the registered case");
		const auto target = store.DisplacementTarget();
		Require(target && target->cases == std::vector<uint32_t>{ caseId }, "the dispatch over the case");
		const std::string dispatchFile = target->includePath.substr(target->includePath.find_last_of('/') + 1u);
		const std::string dispatch = ReadText(store.GeneratedDirectory() / dispatchFile);
		Require(dispatch.find(displacing.source.includePath) != std::string::npos && dispatch.find(displacing.source.ns + "::EvaluateDisplacement") != std::string::npos,
				"the dispatch includes and calls the program");
		Require(store.DisplacementDispatchById(target->id) == target && !store.DisplacementDispatchById(target->id + 1u), "dispatches by id");

		// Another program with an equal displacement slice shares the case (OP6.4): no new dispatch.
		const auto metal = DisplacingMetal();
		Require(metal.source.key != displacing.source.key, "the metal program is another program");
		Require(metal.source.displacementKey == displacing.source.displacementKey && materials::DisplacementCase(metal.source) == caseId,
				"an equal displacement slice is the same case");
		const auto m = runtime.Register(metal, store);
		Require(runtime.Program(m.program).displacementCase == caseId && m.notes.empty(), "the metal program shares the case");
		Require(store.DisplacementTarget()->id == target->id, "sharing a case keeps the dispatch");
		Require(plain.source.displacementKey == 0u, "no displacement output, no slice key");

		// A displacing instance reads its height at the finest footprint at once (D13).
		const materials::InstanceHandle row = runtime.AddInstance(1u, displacing.instance, kStreamed);
		runtime.Retain(row);
		const auto heights = runtime.DisplacementTextures(row);
		Require(!heights.empty() && heights.front().second == materials::kFinestFootprint && heights.front().first >= 100u, "the height's textures at the finest footprint");
		// Its displacement bound is the program's own (W18): mix(0, 0.25, clamp(h, 0, 1)) over the instance's values, no host's.
		{
			const std::optional<float> bound = runtime.DisplacementBound(row);
			Require(bound && std::abs(*bound - 0.25f) < 1e-6f, "the displacing instance's bound is its slice's range");
			Require(!runtime.DisplacementBound(runtime.AddInstance(0u, plain.instance, kResolve)), "a program without displacement has no bound");
			library::OpenPBRSurfaceArguments wider;
			wider.name = "runtime_displacing";
			wider.heightTexture = Texture("height.png");
			wider.displacement = true;
			wider.displacementMin = -0.5;
			wider.displacementMax = 0.25;
			const materials::ProgramSource other = Make(library::BuildOpenPBRSurface(wider), "wider");
			Require(other.source.key == displacing.source.key, "other range values are the same program");
			const std::optional<double> otherBound = DisplacementBound(*other.program, other.instance);
			Require(otherBound && std::abs(*otherBound - 0.5) < 1e-6, "another instance's bound follows its values");
			// A slice that reads a host value (a renderer's displacement scale, W37) is bounded by the range the host states for it,
			// and a live instance's bound follows a change of the range.
			library::OpenPBRSurfaceArguments scaled = wider;
			scaled.name = "runtime_scaled";
			scaled.displacementScaleInput = "test.displacement_scale";
			const materials::ProgramSource scaledSource = Make(library::BuildOpenPBRSurface(scaled), "scaled");
			Require(!DisplacementBound(*scaledSource.program, scaledSource.instance), "an unknown host value has no bound");
			materials::ProgramRuntime host;
			Require(!host.SetHostValueRanges({ { "test.displacement_scale", { 2.0, 2.0 } } }), "no instance: no bound changed");
			const auto registered = host.Register(scaledSource, store);
			Require(registered.notes.empty(), "a slice of a known host value has a bound");
			const materials::InstanceHandle scaledRow = host.AddInstance(registered.program, scaledSource.instance, kStreamed);
			host.Retain(scaledRow);
			Require(std::abs(host.DisplacementBound(scaledRow).value_or(0.0f) - 1.0f) < 1e-6f, "the bound times the host's scale");
			Require(host.SetHostValueRanges({ { "test.displacement_scale", { 0.0, 4.0 } } }), "a new range changes the bound");
			Require(std::abs(host.DisplacementBound(scaledRow).value_or(0.0f) - 2.0f) < 1e-6f, "the bound over the new range");
			Require(!host.SetHostValueRanges({ { "test.displacement_scale", { 0.0, 4.0 } } }), "the same range changes nothing");
			host.Release(scaledRow);
			// An unclamped texel has no bound.
			MaterialGraphBuilder b("runtime_unbounded");
			const NodeId image = b.Node("image", BaseType::Float, { Arg("file", Value::Filename("height.png")) }, "h");
			const NodeId s = b.Closure("br_slab", { Arg("diffuse_albedo", Value::Color3(0.5, 0.5, 0.5)) }, "s");
			b.Outputs().surface = MaterialGraphBuilder::Out(s);
			b.Outputs().displacement = MaterialGraphBuilder::Out(image);
			Require(!DisplacementBound(b.Build()), "an unclamped texel's displacement has no bound");
		}

		// A copy of the row (OP7.4: a compose variant's instance) is a new row of the given program with the row's data and no use.
		const materials::InstanceHandle copy = runtime.CopyInstance(row, 1u);
		Require(copy.Row() != row.Row() && runtime.ProgramOf(copy) == 1u && runtime.Uses(copy) == 0u, "a copied row");
		Require(runtime.FeedbackOffsets(copy.Row()) && runtime.FeedbackOffsets(row.Row()) && *runtime.FeedbackOffsets(copy.Row()) == *runtime.FeedbackOffsets(row.Row()),
				"the copy keeps the footprint offsets");
		Require(runtime.DisplacementTextures(copy) == heights, "the copy reads the row's textures");

		// The offline compile's set seeds a new process's store: its first target already holds the case.
		std::string error;
		const std::vector<GeneratedProgram> sources{ plain.source, displacing.source, metal.source };
		const auto written = store.WriteDisplacementSet(sources, error);
		Require(written && error.empty() && written->cases == target->cases && written->id == target->id, "the offline set");
		materials::ProgramSourceStore next(temp.path / "generated2", temp.path / "archive");
		const auto seeded = next.DisplacementTarget();
		Require(seeded && seeded->id == target->id && std::filesystem::exists(next.GeneratedDirectory() / dispatchFile), "a new store starts from the set");
		// RestoreArchived copies the archive's programs into another generated folder.
		Require(next.RestoreArchived() >= 1u && ReadText(next.GeneratedDirectory() / fileName) == plain.source.source, "archived files restored");

		// A programmable coverage is a coverage case: its dispatch calls its coverage against its cutoff. No case, no dispatch.
		Require(!store.CoverageTarget(), "no coverage dispatch without a case");
		const auto dissolving = Dissolving();
		Require(dissolving.program->coverage.cls == CoverageClass::Programmable, "the dissolve is class 3");
		const uint32_t coverageCase = materials::CoverageCase(*dissolving.program, dissolving.source);
		Require(coverageCase != 0u && materials::CoverageCase(*plain.program, plain.source) == 0u, "a class 3 mask is a coverage case, a plain one is not");
		const auto c = runtime.Register(dissolving, store);
		Require(runtime.Program(c.program).coverageCase == coverageCase, "the registered coverage case");
		const auto coverage = store.CoverageTarget();
		Require(coverage && coverage->cases == std::vector<uint32_t>{ coverageCase } && coverage->includePath.find("/c_") != std::string::npos, "the coverage dispatch");
		const std::string coverageText = ReadText(store.GeneratedDirectory() / coverage->includePath.substr(coverage->includePath.find_last_of('/') + 1u));
		Require(coverageText.find(dissolving.source.ns + "::EvaluateCoverage") != std::string::npos
					&& coverageText.find("MaterialsCoverageDispatch") != std::string::npos,
				"the coverage dispatch calls the program");
		const std::vector<GeneratedProgram> coverageSources{ dissolving.source };
		const auto coverageWritten = store.WriteCoverageSet(coverageSources, error);
		Require(coverageWritten && coverageWritten->id == coverage->id, "the offline coverage set");
		materials::ProgramSourceStore third(temp.path / "generated3", temp.path / "archive");
		Require(third.CoverageTarget() && third.CoverageTarget()->id == coverage->id, "a new store starts from the coverage set");
		Require(!store.WriteCoverageSet({}, error) && error.empty(), "an empty coverage set writes no dispatch");
		materials::ProgramSourceStore fourth(temp.path / "generated4", temp.path / "archive");
		Require(!fourth.CoverageTarget(), "a new store after an empty set has none");
	}

	// OP9.7: the program-set archive. A material graph serializes and reads back to the same program (family members included);
	// the archive keeps the sets and the program entries, a stale one is rejected (its sets unused), and usage files are taken
	// once.
	void TestProgramSetArchive() {
		{
			library::OpenPBRSurfaceArguments arguments;
			arguments.name = "archive_family";
			arguments.baseColorTexture = Texture("parent_base.png");
			arguments.roughnessTexture = Texture("parent_rough.png", ColorSpace::Data, 1);
			arguments.heightTexture = Texture("height.png");
			arguments.displacement = true;
			arguments.displacementMax = 0.25;
			const MaterialGraph family = library::BuildOpenPBRSurface(arguments);
			MaterialGraphBuilder b("archive_valued");
			const NodeId tint = b.External("instance.tint", { BaseType::Color3, Space::None }, Value::Color3(1, 1, 1));
			const NodeId albedo = b.Node("multiply", BaseType::Color3, { Arg("in1", MaterialGraphBuilder::Out(tint)), Arg("in2", Value::Color3(0.5, 0.4, 0.3)) }, "albedo");
			const NodeId s = b.Closure("br_slab", { Arg("diffuse_albedo", MaterialGraphBuilder::Out(albedo)), Arg("diffuse_roughness", 0.25) }, "s");
			b.Outputs().surface = MaterialGraphBuilder::Out(s);
			const MaterialGraph valued = b.Build();
			static const CompileOptions plainOptions;
			for (const auto &[graph, options] : { std::pair{ &family, &FamilyOptions() }, std::pair{ &valued, &FamilyOptions() }, std::pair{ &family, &plainOptions } }) {
				const std::string bytes = SerializeMaterialGraph(*graph);
				std::string error;
				const auto read = DeserializeMaterialGraph(bytes, error);
				Require(read && error.empty(), "a serialized graph reads back: " + error);
				Require(SerializeMaterialGraph(*read) == bytes, "it serializes to the same bytes");
				Require(Make(*read, "read", *options).source.program.value == Make(*graph, "original", *options).source.program.value,
						"the read graph compiles to the same program");
				std::string truncatedError;
				Require(!DeserializeMaterialGraph(std::string_view(bytes).substr(0, bytes.size() / 2u), truncatedError) && !truncatedError.empty(),
						"a truncated graph is rejected");
			}
		}

		TempDir temp;
		std::vector<std::string> logs;
		materials::ProgramSourceStore store(temp.path / "generated", temp.path / "archive", [&](materials::LogLevel, const std::string &m) { logs.push_back(m); });
		const auto displacing = Displacing();
		materials::ProgramRuntime programs;
		Require(programs.Register(displacing, store).error.empty(), "the displacing program registers (its archived file)");
		std::string error;
		const std::vector<GeneratedProgram> sources{ displacing.source };
		const auto written = store.WriteDisplacementSet(sources, error);
		Require(written && error.empty(), "the displacement set");
		Require(std::filesystem::exists(store.ArchiveFile()) && !std::filesystem::exists(store.ArchiveDirectory() / "displacement_set.txt"),
				"the set lives in the archive");
		materials::ProgramSetEntry entry;
		entry.identity = displacing.source.program.value;
		entry.fileName = displacing.source.fileName;
		entry.ns = displacing.source.ns;
		entry.name = "displacing";
		entry.options = "content";
		entry.source = "graph";
		entry.variants = materials::kProgramVariantReyes;
		Require(store.WriteProgramEntries({ entry }, 3u, { "base@1" }, error), "the program entries: " + error);
		const auto read = store.ReadArchive();
		Require(read.Accepted() && read.archive->programs.size() == 1u && read.archive->generation == 3u && !read.archive->displacementSet.empty(),
				"the archive keeps the entries and the set");
		Require(materials::ProgramSourceStore(temp.path / "generated2", temp.path / "archive").DisplacementTarget()->id == written->id,
				"a new store seeds from the archive");

		// The archive's resource union seeds a store; a host's filter keeps the sets its registered providers read (OP9.7).
		{
			materials::ProgramSetArchive withSets = *store.ReadArchive().archive;
			withSets.resources = { "a.set", "b.set" };
			Require(materials::WriteProgramSetArchive(store.ArchiveFile(), withSets, error), "the archive with resource sets");
			materials::ProgramSourceStore all(temp.path / "generated_all", temp.path / "archive");
			Require(all.Resources()->names == std::vector<std::string>{ "a.set", "b.set" }, "every archived set seeds an unfiltered store");
			materials::ProgramSourceStore filtered(temp.path / "generated_filtered", temp.path / "archive");
			filtered.SetResourceFilter([](std::string_view set) { return set == "b.set"; });
			Require(filtered.Resources()->names == std::vector<std::string>{ "b.set" }, "a filtered store seeds the sets its host reads");
		}

		// Usage: recorded once per program, taken once.
		materials::ProgramSourceStore runtime(temp.path / "generated3", temp.path / "archive");
		runtime.RecordUsage(entry);
		runtime.RecordUsage(entry);
		size_t unreadable = 0;
		const auto usage = store.TakeUsage(&unreadable);
		Require(usage.size() == 1u && unreadable == 0u && usage.front().identity == entry.identity && usage.front().source == "graph", "the usage file");
		Require(store.TakeUsage().empty(), "usage is taken once");

		// An entry carries its program's link (W148): written and read back, and it picks the registry that binds exactly it.
		{
			materials::ProgramSetEntry linked = entry;
			linked.bound = { { "time", 1u } };
			linked.unbound = { "demo.absent" };
			Require(store.WriteProgramEntries({ linked }, 4u, { "base@1" }, error), "the linked entry: " + error);
			const auto again = store.ReadArchive();
			Require(again.Accepted() && again.archive->programs.size() == 1u && again.archive->programs.front().bound == linked.bound &&
						again.archive->programs.front().unbound == linked.unbound,
					"the archive keeps an entry's link");
			Require(Host().Find("time") && materials::ProgramSetLinkMatches(linked, Host()), "the host registry binds the link");
			materials::ProgramSetEntry otherVersion = linked;
			otherVersion.bound = { { "time", Host().Find("time")->version + 1u } };
			Require(!materials::ProgramSetLinkMatches(otherVersion, Host()), "another provider version does not bind the link");
			materials::ProgramSetEntry boundHere = linked;
			boundHere.unbound = { "time" };
			Require(!materials::ProgramSetLinkMatches(boundHere, Host()), "a registry that binds an unbound name does not bind the link");
			const materials::ProgramSource made = Displacing();
			materials::ProgramSetEntry fromProgram;
			materials::SetProgramSetLink(fromProgram, *made.program);
			Require(fromProgram.bound == made.program->providerVersions && fromProgram.unbound == made.program->unboundProviders,
					"an entry's link is its program's");
			Require(materials::ProgramSetLinkMatches(fromProgram, Host()), "a program's own registry binds its link");
		}

		// When an unused entry goes (D108): one the content gave after kProgramSetKeepGenerations generations without it; one only
		// runtimes register after kProgramSetKeepUsageDays besides, however many generations passed.
		{
			materials::ProgramSetEntry content;
			content.lastSeen = 5u;
			content.lastSeenDay = 1000u;
			content.lastContent = 5u;
			Require(!materials::ProgramSetEntryExpired(content, 8u, 2000u) && materials::ProgramSetEntryExpired(content, 9u, 1000u),
					"a content entry goes by generations alone");
			materials::ProgramSetEntry used = content;
			used.lastContent = 0u;
			Require(!materials::ProgramSetEntryExpired(used, 50u, 1029u) && materials::ProgramSetEntryExpired(used, 9u, 1030u),
					"a runtime's entry stays for kProgramSetKeepUsageDays whatever the generations");
			Require(!materials::ProgramSetEntryExpired(used, 8u, 5000u), "... and for kProgramSetKeepGenerations whatever the days");
			used.lastSeenDay = 0u;
			Require(!materials::ProgramSetEntryExpired(used, 50u, 5000u), "an entry of unknown day stays");
		}

		// The version 3 fields round-trip, and a version 2 file (without them) is read with both at 0.
		{
			materials::ProgramSetEntry dated = entry;
			dated.lastSeen = 7u;
			dated.lastSeenDay = 20000u;
			dated.lastContent = 6u;
			const std::string bytes = materials::SerializeProgramUsage(dated, materials::CurrentProgramSetIdentity());
			materials::ProgramSetIdentity identity;
			std::string why;
			const auto now = materials::DeserializeProgramUsage(bytes, identity, why);
			Require(now && now->lastSeen == 7u && now->lastSeenDay == 20000u && now->lastContent == 6u, "the version 3 fields round-trip: " + why);
			// The entry has no link, so its last 16 bytes are the two new fields and the link's two zero counts.
			std::string old = bytes;
			old.erase(old.size() - 16u, 8u);
			const uint32_t two = 2u;
			std::memcpy(old.data() + 4u, &two, sizeof(two));
			const auto before = materials::DeserializeProgramUsage(old, identity, why);
			Require(before && before->lastSeen == 7u && before->lastSeenDay == 0u && before->lastContent == 0u && before->source == dated.source,
					"a version 2 entry is read: " + why);
		}

		// Register records known usage when the source names its graph (W150), for any host.
		{
			TempDir usageTemp;
			materials::ProgramSourceStore usageStore(usageTemp.path / "generated", usageTemp.path / "archive");
			library::OpenPBRSurfaceArguments arguments;
			arguments.name = "runtime_usage";
			arguments.baseColor = { 0.3, 0.6, 0.2 };
			const MaterialGraph graph = library::BuildOpenPBRSurface(arguments);
			materials::ProgramSource withGraph = Make(graph, "usage");
			withGraph.graph = std::make_shared<const MaterialGraph>(graph);
			withGraph.options = "content";
			materials::ProgramRuntime other;
			Require(other.Register(Displacing(), usageStore).added && usageStore.TakeUsage().empty(), "a source without its graph records no usage");
			materials::ProgramRuntime host;
			Require(host.Register(withGraph, usageStore).added, "the program with its graph registers");
			const auto recorded = usageStore.TakeUsage();
			Require(recorded.size() == 1u && recorded.front().identity == withGraph.program->hash.value && recorded.front().options == "content" &&
						recorded.front().source == SerializeMaterialGraph(graph) && recorded.front().bound == withGraph.program->providerVersions,
					"Register records the program's usage with its link");
			// A contributor's entry (RegisterContributorProgram, W155) is the same entry under its own name and options name.
			const materials::ProgramSetEntry contributor = materials::ProgramSourceStore::MakeUsage(*withGraph.program, withGraph.source, graph,
				"contributor", "content", false);
			usageStore.RecordUsage(contributor);
			const auto taken = usageStore.TakeUsage();
			Require(taken.size() == 1u && taken.front().name == "contributor" && taken.front().identity == recorded.front().identity &&
						taken.front().fileName == withGraph.source.fileName && taken.front().ns == withGraph.source.ns &&
						taken.front().source == recorded.front().source && taken.front().bound == recorded.front().bound && !taken.front().hostDebug,
					"a contributor's usage entry is its program's");
		}

		// Another build's archive (another generator) is rejected: its sets are not used, and it is never misread.
		materials::ProgramSetArchive stale = *read.archive;
		stale.identity.generator += 1u;
		Require(materials::WriteProgramSetArchive(store.ArchiveFile(), stale, error), "the stale archive is written");
		std::vector<std::string> staleLogs;
		materials::ProgramSourceStore rejected(temp.path / "generated4", temp.path / "archive", [&](materials::LogLevel, const std::string &m) { staleLogs.push_back(m); });
		const auto unseeded = rejected.DisplacementTarget();
		Require(!unseeded || unseeded->id != written->id, "a stale archive's set is not used");
		Require(!rejected.ReadArchive().Accepted() && !rejected.ReadArchive().rejected.empty(), "a stale archive is rejected");
		Require(std::ranges::any_of(staleLogs, [](const std::string &m) { return m.find("not this build's") != std::string::npos; }), "the rejection is logged");
		std::ofstream(store.ArchiveFile(), std::ios::binary | std::ios::trunc) << "BRPS garbage";
		Require(!materials::ProgramSourceStore(temp.path / "generated5", temp.path / "archive").ReadArchive().Accepted(), "a damaged archive is rejected");
	}

	void TestProxy() {
		const materials::ProxyProgram proxy(Host(), FamilyOptions());
		Require(proxy.Ok(), "the proxy compiles: " + proxy.Error());
		Require(proxy.Unslotted().empty(), "every proxy argument has a slot");
		Require(proxy.Source().material == "br.proxy" && proxy.Source().source.ok, "the proxy's source");
		library::OpenPBRSurfaceArguments material;
		material.baseColor = { 0.5, 0.25, 1.0 };
		material.baseColorTexture = Texture("base.png");
		material.metalness = 0.6;
		const auto instance = proxy.MakeInstance(material);
		Require(instance && instance->familyBlock.empty() && instance->block.size() == proxy.Source().instance.block.size(), "a proxy instance");
		bool base = false, metal = false;
		for (const Value &v : instance->values) {
			base |= v.Components() >= 3u && std::abs(v.f[0] - 0.1) < 1e-9 && std::abs(v.f[1] - 0.05) < 1e-9 && std::abs(v.f[2] - 0.2) < 1e-9;
			metal |= std::abs(v.f[0] - 0.6) < 1e-9;
		}
		Require(base && metal, "a textured base colour at 0.2 of its factor; an untextured metalness as given");
	}

	void TestCoalescing() {
		materials::ProgramRuntime runtime;
		const uint32_t child = runtime.Add(FamilyChild());
		const uint32_t parent = runtime.Add(FamilyParent());
		Require(runtime.Program(child).InFamily() && runtime.Program(parent).InFamily(), "family members");
		const auto &childSource = runtime.Program(child).source;
		Require(!childSource.instance.familyBlock.empty(), "the child's instance has a family block");
		const materials::InstanceHandle childRow = runtime.AddInstance(child, childSource.instance, kStreamed);
		runtime.Retain(childRow);
		Require(runtime.HasFamilyData(childRow), "the child's instance keeps its family data");
		const auto all = [](uint32_t) { return true; };
		const auto &cf = runtime.Program(child).source.program->family;
		const auto &pf = runtime.Program(parent).source.program->family;
		Require(runtime.FindFamilyParent(child, all) == parent && runtime.FindFamilyParent(parent, all) == materials::kNoProgram,
				std::format("the parent is a superset (child family {:x} mask {:x}, parent family {:x} mask {:x}; found {} and {})", cf.id, cf.presentMask, pf.id,
							pf.presentMask, runtime.FindFamilyParent(child, all), runtime.FindFamilyParent(parent, all)));
		Require(runtime.FindFamilyParent(child, [&](uint32_t p) { return p != parent; }) == materials::kNoProgram, "a parent must be live");
		Require(runtime.FindFamilyParent(child, all, [](uint32_t, uint32_t) { return false; }) == materials::kNoProgram, "nor one that cannot run the child");
		runtime.MarkProxy(parent);
		Require(runtime.FindFamilyParent(child, all) == materials::kNoProgram, "the proxy parents nothing");
		materials::ProgramRuntime fresh;
		const uint32_t c = fresh.Add(FamilyChild());
		const uint32_t p = fresh.Add(FamilyParent());
		const materials::InstanceHandle cRow = fresh.AddInstance(c, fresh.Program(c).source.instance, kStreamed);
		fresh.Retain(cRow);
		const materials::ProgramRuntime::CoalesceConfig config{ .pixels = 100u };
		std::vector<uint32_t> pixels{ 50u, 5000u };
		Require(fresh.Coalesce(pixels, config, all, {}).empty(), "one readback under the threshold is not enough");
		const auto made = fresh.Coalesce(pixels, config, all, {});
		Require(made.size() == 1u && made[0].program == c && made[0].parent == p && made[0].pixels == 50u && fresh.Program(c).coalescedInto == p,
				"two readbacks under it coalesce the child");
		Require(fresh.Stats().coalescedPrograms == 1u, "the stats count it");
		// The parent's instance from the child's family data: the parent's block is the family block's first bytes; the child's
		// textures by family role.
		const auto parentRow = fresh.AddFamilyInstance(p, cRow);
		Require(parentRow && fresh.ProgramOf(*parentRow) == p, "an instance of the parent");
		const auto &rows = fresh.Instances().Rows();
		const auto &constants = fresh.Instances().Constants();
		const auto &familyBlock = fresh.Program(c).source.instance.familyBlock;
		const size_t parentBytes = fresh.Program(p).source.program->Constants().size;
		Require(parentBytes <= familyBlock.size() && std::memcmp(constants.data() + rows[parentRow->Row()].constantOffset, familyBlock.data(), parentBytes) == 0,
				"the parent's block from the family block");
		Require(!fresh.AddFamilyInstance(p, *parentRow), "a parent's instance has no family data");
	}

	void TestFeedbackAndPool() {
		materials::ProgramRuntime runtime({ .instanceGraceCommits = 0u });
		const uint32_t child = runtime.Add(FamilyChild());
		const auto &source = runtime.Program(child).source;
		const materials::InstanceHandle handle = runtime.AddInstance(child, source.instance, kStreamed);
		runtime.Retain(handle);
		const uint32_t row = handle.Row();
		Require(runtime.ReadsStreamedTextures(row) && runtime.FeedbackOffsets(row) != nullptr, "a streamed instance with its offsets");

		// A host readback that answers at once with the words `next` holds.
		std::vector<uint32_t> next;
		uint32_t asked = 0;
		const materials::WordsReadback::Request request = [&](materials::WordsReadback::Answer answer) {
			++asked;
			answer(next);
			return true;
		};
		materials::FootprintFeedback feedback;
		Require(!feedback.Grow(runtime) && feedback.Words() == materials::FootprintFeedback::kInitialRows * materials::FootprintFeedback::kBases, "the initial words");
		feedback.NoteLive(row, runtime);
		Require(feedback.AwaitingRows() == 1u, "a live streamed instance awaits its first footprint");
		next.assign(feedback.Words(), kFootprintNone);
		const auto &plan = runtime.Program(child).feedback;
		Require(!plan.bases.empty(), "the child reports through a base");
		const uint32_t encoded = static_cast<uint32_t>((-6.0f + kFootprintOffset) * kFootprintScale); // log2 footprint -6
		next[size_t{ row } * materials::FootprintFeedback::kBases] = encoded;
		for (int commit = 0; commit < 7; ++commit) feedback.Tick(request);
		std::vector<materials::TextureFootprint> reports;
		uint32_t awaitingAtSink = 0;
		const materials::FootprintFeedback::Sink sink = [&](std::span<const materials::TextureFootprint> r) {
			reports.assign(r.begin(), r.end());
			awaitingAtSink = feedback.AwaitingRows();
		};
		Require(asked == 0u && !feedback.Take(runtime, sink), "no readback before 8 commits");
		// A request the host cannot make keeps the cadence: the next commit asks.
		feedback.Tick([](materials::WordsReadback::Answer) { return false; });
		Require(asked == 0u && !feedback.Take(runtime, sink), "a refused request");
		feedback.Tick(request);
		Require(asked == 1u, "asked at the next commit");
		Require(feedback.Take(runtime, sink) && !reports.empty(), "the footprints");
		// The base's footprint plus the role's offset (0 for a texture read at the plain UV).
		for (const auto &[texture, value] : reports) Require(texture >= 100u && std::abs(value + 6.0f) < 1e-3f, "a texture's footprint");
		Require(awaitingAtSink == 1u && feedback.AwaitingRows() == 0u, "the row awaits until the sink has its footprint");
		Require(!feedback.Take(runtime, sink), "an answer is taken once");

		// The record pool grows to RecordPoolWordsFor the demand read back; an implausible demand is refused, once reported.
		materials::RecordPoolGrowth pool;
		next = { 100000u, 0u, 0u, 0u };
		for (int commit = 0; commit < 8; ++commit) pool.Tick(request);
		const auto step = pool.Commit(materials::surface::kRecordPoolInitialWords);
		Require(step.demand == 100000u && step.growTo == materials::surface::RecordPoolWordsFor(100000u), "the pool grows to the demand");
		Require(pool.Commit(step.growTo).growTo == 0u, "a pool that holds the demand stays");
		next = { 0xE0000000u };
		for (int commit = 0; commit < 8; ++commit) pool.Tick(request);
		const auto bad = pool.Commit(step.growTo);
		Require(bad.growTo == 0u && bad.implausible && !pool.Commit(step.growTo).implausible, "an implausible demand is refused and reported once");

		// Record words per bin, from the host's bins.
		std::vector<uint32_t> words(8u, 7u);
		const materials::ProgramRuntime::BinProgram bins[] = { { 3u, child }, { 9u, child } };
		runtime.BinRecordWords(bins, words);
		Require(words[3] == runtime.Program(child).recordWords && words[0] == 0u && words[7] == 0u, "bin record words");
	}

	// Overlay sources (OP7.1): the registry, an instance's opt-in record through the per-instance table, the dispatch's text and
	// file, and the weight policies' CPU twin.
	void TestOverlaySources() {
		materials::OverlaySourceSet set;
		std::string error;
		Require(set.Add(materials::PlaneOverlaySource("ground"), &error), "a source registers");
		Require(!set.Add(materials::PlaneOverlaySource("ground"), &error) && !error.empty(), "a name registers once");
		materials::OverlaySourceDesc other = materials::PlaneOverlaySource("other", slab::OverlayOperator::LayerOver);
		other.include = "Test/other.hlsli";
		other.distanceFunction = "TestOtherDistance";
		other.surfaceFunction = "TestOtherSurface";
		other.nearLimit = 64.0f;
		Require(set.Add(other, &error), "a second source registers");
		materials::OverlaySourceDesc empty = materials::PlaneOverlaySource("empty");
		empty.shape.closures.clear();
		Require(!set.Add(empty, &error), "an empty shape is refused");
		materials::OverlaySourceDesc nearless = materials::PlaneOverlaySource("nearless");
		nearless.nearLimit = 0.0f;
		Require(!set.Add(nearless, &error), "a source without a near limit is refused");
		Require(set.Find("other") && !set.Find("missing") && set.Find("ground")->nearLimit == 1024.0f, "find by name; the default near limit");
		Require(materials::OverlaySourceId("a") == 0xe40c292cu, "the id: FNV-1a 32 of the name");
		const std::string text = set.DispatchText();
		const std::string groundCase = std::format("case 0x{:08x}u", materials::OverlaySourceId("ground"));
		const std::string otherCase = std::format("case 0x{:08x}u", materials::OverlaySourceId("other"));
		const size_t nearAt = text.find("float MaterialsOverlayNearLimit(uint sourceId)");
		const size_t distanceAt = text.find("bool MaterialsOverlayDistance(uint sourceId");
		const size_t surfaceAt = text.find("bool MaterialsOverlaySurface(uint sourceId");
		Require(text.find("#include \"MaterialsShaders/include/overlayPlane.hlsli\"") < nearAt && text.find("#include \"Test/other.hlsli\"") < nearAt &&
					nearAt < distanceAt && distanceAt < surfaceAt && surfaceAt != std::string::npos && text.find(groundCase) != std::string::npos &&
					text.find(std::format("asfloat(0x{:08x}u)", std::bit_cast<uint32_t>(64.0f))) < distanceAt &&
					text.find("TestOtherDistance(q, r, distance, normal)") > text.find(otherCase, distanceAt) &&
					text.find("TestOtherSurface(q, r, t)") > text.find(otherCase, surfaceAt) && text.find("MATERIALS_OVERLAY_SCREEN") == std::string::npos,
				"the dispatch: each source's near limit, distance (with its operator) and surface");

		TempDir temp;
		materials::ProgramSourceStore store(temp.path / "generated", temp.path / "archive");
		const auto dispatch = store.WriteOverlayDispatch(text, set.Sources().size(), error);
		Require(dispatch && dispatch->includePath.find("/o_") != std::string::npos, "the overlay dispatch's file");
		const std::string file = dispatch->includePath.substr(dispatch->includePath.find_last_of('/') + 1u);
		Require(ReadText(store.GeneratedDirectory() / file).find(text) != std::string::npos && ReadText(store.ArchiveDirectory() / file) == ReadText(store.GeneratedDirectory() / file),
				"the dispatch and its archive copy");
		Require(store.WriteOverlayDispatch(text, set.Sources().size(), error)->id == dispatch->id, "named by content");

		materials::OverlayBinding binding;
		binding.source = "ground";
		binding.policy = materials::OverlayPolicy::Height;
		binding.weight = 0.75f;
		binding.offset = -0.1f;
		binding.band = 0.2f;
		binding.thickness = 0.01f;
		binding.sourceA = { 0.5f, 0.4f, 1.0f, 0.0f };
		binding.sourceB = { 0.3f, 0.2f, 0.1f, 0.0f };
		const auto record = materials::PackOverlayRecord(binding);
		Require(record.size() == materials::kOverlayRecordRows && record[0][0] == materials::OverlaySourceId("ground") && record[0][1] == 1u &&
					std::bit_cast<float>(record[1][2]) == 0.2f && std::bit_cast<float>(record[3][0]) == 0.3f,
				"the record's rows");
		materials::ProgramRuntime runtime;
		const uint32_t a = runtime.Add(Valued());
		Bind(runtime, a);
		runtime.SetObjectValue(42u, "instance.tint", std::array<float, 4>{ 0.9f, 0.5f, 0.2f, 0.0f });
		runtime.SetObjectOverlay(42u, record);
		runtime.SetObjectOverlay(43u, record);
		materials::ProgramStorage storage;
		runtime.BuildStorage(storage);
		const uint32_t first = materials::FindInstanceRecord(storage.instanceRecords, 42u, materials::kOverlayRecordProgram);
		Require(first != materials::kInstanceRecordEmpty && first + record.size() <= storage.dynamic.size(), "the opt-in's record");
		for (size_t r = 0; r < record.size(); ++r) Require(storage.dynamic[first + r] == record[r], "the opt-in's words");
		Require(materials::FindInstanceRecord(storage.instanceRecords, 42u, a) != materials::kInstanceRecordEmpty, "beside the object's values");
		runtime.SetObjectOverlay(42u, {});
		runtime.BuildStorage(storage);
		Require(materials::FindInstanceRecord(storage.instanceRecords, 42u, materials::kOverlayRecordProgram) == materials::kInstanceRecordEmpty &&
					materials::FindInstanceRecord(storage.instanceRecords, 43u, materials::kOverlayRecordProgram) != materials::kInstanceRecordEmpty,
				"a cleared opt-in has no record");

		// Policies: constant is the weight; height ramps over the band from the offset, a step without a band, 0 and 1 at the
		// band's ends, and continuous inside.
		using materials::OverlayPolicy;
		using materials::OverlayWeight;
		Require(OverlayWeight(OverlayPolicy::Constant, 0.4f, 9, 9, -100) == 0.4f && OverlayWeight(OverlayPolicy::Constant, 2.0f, 0, 0, 0) == 1.0f,
				"constant");
		Require(OverlayWeight(OverlayPolicy::Height, 1, 0, 10, 0) == 0.0f && OverlayWeight(OverlayPolicy::Height, 1, 0, 10, 10) == 1.0f &&
					OverlayWeight(OverlayPolicy::Height, 1, 0, 10, 5) == 0.5f,
				"height: the band's ends and middle (Community Shaders' offset 0)");
		Require(OverlayWeight(OverlayPolicy::Height, 1, -0.2f, 0.2f, 0.0f) == 1.0f && OverlayWeight(OverlayPolicy::Height, 1, -0.2f, 0.2f, -0.2f) == 0.0f,
				"height: a deposit above the surface (offset -band)");
		Require(OverlayWeight(OverlayPolicy::Height, 0.5f, 0.5f, 1, 1.5f) == 0.5f && OverlayWeight(OverlayPolicy::Height, 1, 0.5f, 1, 0.4f) == 0.0f,
				"height: the offset raises the threshold");
		Require(OverlayWeight(OverlayPolicy::Height, 1, 0, 0, 0.0f) == 1.0f && OverlayWeight(OverlayPolicy::Height, 1, 0, 0, -1e-6f) == 0.0f,
				"height: a step without a band");
		float previous = 0.0f, largest = 0.0f;
		for (int k = 0; k <= 1000; ++k) {
			const float w = OverlayWeight(OverlayPolicy::Height, 1, 0, 10, -1.0f + 12.0f * k / 1000.0f);
			largest = (std::max)(largest, std::abs(w - previous));
			previous = w;
		}
		Require(largest <= 12.0f / 1000.0f / 10.0f + 1e-5f, "height: continuous (step at most distance step / band)");

		// View depth (OP7.6b, R4): the same ramp of the distance along the view ray. Flat source (n = +Y): looking straight down
		// the view distance is the vertical one; at 60 degrees from the normal it is twice it. A slope seen along its normal: the
		// perpendicular depth d n.y. Other policies read d unchanged.
		using materials::OverlayPolicyDistance;
		const std::array<float, 3> up{0.0f, 1.0f, 0.0f}, down{0.0f, 1.0f, 0.0f}, grazing{std::sqrt(0.75f), 0.5f, 0.0f};
		Require(OverlayPolicyDistance(OverlayPolicy::ViewDepth, 0.3f, up, down) == 0.3f &&
					std::abs(OverlayPolicyDistance(OverlayPolicy::ViewDepth, 0.3f, up, grazing) - 0.6f) < 1e-6f,
				"view depth: flat source, straight down and at 60 degrees");
		const std::array<float, 3> slope{0.6f, 0.8f, 0.0f};
		Require(std::abs(OverlayPolicyDistance(OverlayPolicy::ViewDepth, 0.5f, slope, slope) - 0.4f) < 1e-6f, "view depth: a slope seen along its normal");
		Require(OverlayPolicyDistance(OverlayPolicy::Height, 0.3f, up, grazing) == 0.3f, "view depth: height reads d unchanged");
		Require(OverlayPolicyDistance(OverlayPolicy::ViewDepth, 0.1f, up, std::array<float, 3>{1.0f, 0.0f, 0.0f}) > 50.0f,
				"view depth: a ray that never meets the source is deep behind it");
		Require(OverlayWeight(OverlayPolicy::ViewDepth, 1, 0, 10, 0) == 0.0f && OverlayWeight(OverlayPolicy::ViewDepth, 1, 0, 10, 10) == 1.0f &&
					OverlayWeight(OverlayPolicy::ViewDepth, 1, 0, 10, -3) == 0.0f,
				"view depth: CS's ramp (0 at the surface and above it, 1 a band behind)");
		Require(materials::PackOverlayRecord({.source = "s", .policy = OverlayPolicy::ViewDepth, .flags = materials::kOverlayFlagLightAtSource})[0][2] ==
					materials::kOverlayFlagLightAtSource,
				"view depth: the record carries the flags");
	}

	// The compose pass's plans (OP7.5, ComposePlans.h): none for a program whose pixels are simple; one per operator for a coated,
	// fuzzed program; the table's entries point at their ops.
	void TestComposePlans() {
		using namespace materials;
		const slab::NormalForm slabShape = OverlaySlabShape();
		const uint32_t field = OverlaySourceId("field");
		Require(ProgramComposePlans(*Plain().program, field, slabShape).empty(), "compose plans: a simple program has none");

		library::OpenPBRSurfaceArguments arguments;
		arguments.name = "runtime_coated";
		arguments.coat = true;
		arguments.coatWeight = 0.5;
		arguments.fuzz = true;
		arguments.fuzzWeight = 0.5;
		const ProgramSource coated = Make(library::BuildOpenPBRSurface(arguments), "coated");
		const std::vector<ComposePlan> plans = ProgramComposePlans(*coated.program, field, slabShape);
		Require(plans.size() == 2, std::format("compose plans: a coated, fuzzed program has one per operator (got {})", plans.size()));
		const uint32_t closures = plans[0].key.flags & 7u;
		Require(closures >= 2 && closures <= 4, "compose plans: the key counts the stored closures");
		Require(plans[0].key.shape == plans[1].key.shape && ((plans[0].key.flags ^ plans[1].key.flags) == (1u << 5)),
			"compose plans: the operators' keys differ in the operator bit only");

		std::vector<ComposePlan> twice = plans;
		twice.insert(twice.end(), plans.begin(), plans.end());
		const slab::FitBudget budget{ 4, 2, 96 };
		const std::vector<uint32_t> table = ComposePlanTable(twice, budget);
		Require(table.size() >= kComposeTableHeaderWords && table[0] == 2u, "compose plans: the table deduplicates by key and source");
		Require(table[1] == budget.closures && table[2] == budget.covers && table[3] == budget.recordBytes, "compose plans: the table's budget");
		size_t ops = 0;
		for (uint32_t e = 0; e < table[0]; ++e) {
			const uint32_t *entry = &table[kComposeTableHeaderWords + kComposeEntryWords * e];
			const uint32_t first = entry[3] & 0xFFFFu, count = entry[3] >> 16;
			Require(entry[0] == plans[e].key.shape && entry[1] == plans[e].key.flags && entry[2] == field, "compose plans: an entry's key");
			Require(count == plans[e].ops.size() && first + count <= table.size(), "compose plans: an entry's ops");
			Require(std::equal(plans[e].ops.begin(), plans[e].ops.end(), table.begin() + first), "compose plans: an entry's op words");
			ops += count;
		}
		Require(table.size() == kComposeTableHeaderWords + kComposeEntryWords * 2u + ops, "compose plans: the table's size");

		// Plans per source (OP7.6): a runtime makes each program's plans for every source it composes, under the source's id,
		// and a change of sources remakes them.
		ProgramRuntime runtime;
		const uint32_t program = runtime.Add(coated);
		Require(runtime.Program(program).composePlans.empty(), "compose plans: none without sources");
		const uint32_t other = OverlaySourceId("other");
		runtime.SetComposeSources({ { field, slabShape }, { other, slabShape } });
		const auto &perSource = runtime.Program(program).composePlans;
		Require(perSource.size() == 2u * plans.size() && perSource[0].source == field && perSource[plans.size()].source == other &&
					perSource[plans.size()].key.shape == plans[0].key.shape,
				"compose plans: per source, under its id");
		ProgramStorage storage;
		runtime.BuildStorage(storage);
		Require(storage.composePlans.size() > kComposeTableHeaderWords && storage.composePlans[0] == 2u * plans.size(), "compose plans: both sources in the table");
		runtime.SetComposeSources({});
		Require(runtime.Program(program).composePlans.empty(), "compose plans: remade when the sources change");
	}

} // namespace

int main() {
	try {
		TestProgramsAndInstances();
		TestStaleHandles();
		TestValues();
		TestOverlaySources();
		TestGraceAndRetirement();
		TestSourcesAndDisplacement();
		TestProgramSetArchive();
		TestProxy();
		TestCoalescing();
		TestFeedbackAndPool();
		TestComposePlans();
	} catch (const std::exception &e) {
		std::fprintf(stderr, "FAIL: %s\n", e.what());
		return 1;
	}
	std::printf("PASS: ProgramRuntimeTests\n");
	return 0;
}
