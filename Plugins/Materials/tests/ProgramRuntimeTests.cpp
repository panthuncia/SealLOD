// The program runtime with no host (Materials_Overhaul_Plan.md §11.1, OP6b.2): programs registered by content key, instances
// bound, released, reused after their grace, dynamic and per-instance values packed, programs retired.

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "Materials/MaterialDynamicRecord.h"
#include "Materials/ProgramRuntime.h"
#include "SlabCore/MaterialCompiler.h"
#include "SlabCore/MaterialGraph.h"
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
			return r;
		}();
		return registry;
	}

	materials::ProgramSource Make(const MaterialGraph &graph, const std::string &material) {
		CompileResult compiled = CompileMaterial(graph, Host());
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

	const materials::ResolveProgramTexture kResolve = [](uint32_t, const RoleBinding &) { return materials::ProgramTextureBinding{}; };

	uint32_t Bind(materials::ProgramRuntime &runtime, uint32_t program) {
		const auto &entry = runtime.Program(program);
		const uint32_t row = runtime.AddInstance(program, entry.source.instance, entry.source.source.streams, kResolve);
		runtime.Retain(row);
		return row;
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

		const uint32_t a0 = Bind(runtime, a), a1 = Bind(runtime, a), b0 = Bind(runtime, b);
		Require(runtime.ProgramOf(a0) == a && runtime.ProgramOf(a1) == a && runtime.ProgramOf(b0) == b, "instance programs");
		Require(runtime.Program(a).instances == 2u && runtime.Program(b).instances == 1u, "instance counts");
		materials::ProgramStorage storage;
		runtime.BuildStorage(storage);
		Require(storage.rows.size() == 3u && storage.rows[a0].program == a && storage.rows[b0].program == b, "rows");
		Require(storage.rows[a0].constantOffset != storage.rows[a1].constantOffset, "each instance has its own block");
		Require(storage.constants.size() * 16u == runtime.Instances().Constants().size(), "the constant pool");

		// A second handle keeps the row; the last release frees it, and the next instance of its layout reuses it.
		runtime.Retain(a1);
		runtime.Release(a1);
		Require(runtime.Instances().FreeRows() == 0u, "a held row is not freed");
		runtime.Release(a1);
		Require(runtime.Instances().FreeRows() == 1u && runtime.Program(a).instances == 1u, "the last release frees the row");
		Require(Bind(runtime, a) == a1, "a freed row is reused by its layout");
		bool threw = false;
		try {
			runtime.Release(b0);
			runtime.Release(b0);
		} catch (const std::logic_error &) {
			threw = true;
		}
		Require(threw, "a row released more often than retained throws");
	}

	void TestValues() {
		materials::ProgramRuntime runtime;
		const uint32_t a = runtime.Add(Valued());
		const uint32_t b = runtime.Add(Plain());
		const uint32_t a0 = Bind(runtime, a), b0 = Bind(runtime, b);
		runtime.SetDynamicValues({ { a0, { { "material.fade", { 0.3f, 0, 0, 0 } } } }, { b0, { { "material.fade", { 0.6f, 0, 0, 0 } } } } });
		runtime.SetObjectValue(42u, "instance.tint", std::array<float, 4>{ 0.9f, 0.5f, 0.2f, 0.0f });
		materials::ProgramStorage storage;
		runtime.BuildStorage(storage);
		Require(storage.dynamicOffsets.size() >= 64u && storage.dynamicOffsets[b0] == UINT32_MAX, "a program without the slot has no record");
		const uint32_t first = storage.dynamicOffsets[a0];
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
		const uint32_t a0 = Bind(runtime, a);
		const uint32_t b0 = Bind(runtime, b);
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

} // namespace

int main() {
	try {
		TestProgramsAndInstances();
		TestValues();
		TestGraceAndRetirement();
	} catch (const std::exception &e) {
		std::fprintf(stderr, "FAIL: %s\n", e.what());
		return 1;
	}
	std::printf("PASS: ProgramRuntimeTests\n");
	return 0;
}
