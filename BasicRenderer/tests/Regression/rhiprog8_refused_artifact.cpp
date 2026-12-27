// Round 8, area rhiprog (CPU, fake device and compiler): a stored shader artifact the device refuses, and the payload's hashes.
// rhiprog-F3: PipelineLibrary discards the artifact and builds from source once, and does neither when the device is lost.
// rhiprog-F4: the payload has hashes of its sources and bytecode.
// The argument picks the case. Returns 0 pass, 1 the bug is present, 2 a broken control or setup.
#include "Pipeline/PipelineState/PipelineLibrary.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <exception>
#include <memory>
#include <string>
#include <utility>

namespace {

constexpr auto kPrimary = org::DeviceInstanceId::Primary;
constexpr uint32_t kStored = 1, kFresh = 2, kOther = 3; // The bytecodes.

struct FakeDevice {
	uint32_t creates = 0;
	bool refuseAll = false;
	rhi::Result refusal = rhi::Result::InvalidArgument; // For the stored bytecode.
	uint32_t nextPipeline = 0;
};

const rhi::PipelineVTable& PipelineTable() {
	static const rhi::PipelineVTable table = [] {
		rhi::PipelineVTable made{};
		made.setName = [](rhi::Pipeline*, const char*) noexcept {};
		return made;
	}();
	return table;
}

rhi::Result CreatePipeline(rhi::Device* device, const rhi::PipelineStreamItem* items, uint32_t count, rhi::PipelinePtr& out) noexcept {
	auto& fake = *static_cast<FakeDevice*>(device->impl);
	++fake.creates;
	uint32_t code = 0;
	for (uint32_t i = 0; i < count; ++i) {
		if (items[i].type != rhi::PsoSubobj::Shader) continue;
		const auto& shader = *static_cast<const rhi::SubobjShader*>(items[i].data);
		std::memcpy(&code, shader.bytecode.data, sizeof(code));
	}
	if (fake.refuseAll || code == kStored) return fake.refusal;
	rhi::Pipeline pipeline(rhi::PipelineHandle{ fake.nextPipeline++, 1 });
	pipeline.impl = &fake;
	pipeline.vt = &PipelineTable();
	out = rhi::MakePipelinePtr(device, pipeline);
	return rhi::Result::Ok;
}

const rhi::DeviceVTable& DeviceTable() {
	static const rhi::DeviceVTable table = [] {
		rhi::DeviceVTable made{};
		made.createPipelineFromStream = &CreatePipeline;
		made.destroyPipeline = [](rhi::DeviceDeletionContext*, rhi::PipelineHandle) noexcept {};
		return made;
	}();
	return table;
}

// Answers from a store that holds kStored until it is discarded, then compiles `fresh`.
class Compiler final : public br::PipelineCompiler {
public:
	void Compile(const br::PipelineCompileRequest&, Completion completion) override {
		++compiles;
		auto code = std::make_shared<uint32_t>(stored ? kStored : fresh);
		br::CompiledPipeline compiled;
		compiled.stages.push_back(rhi::ShaderBinary{ code.get(), sizeof(uint32_t) });
		compiled.codeOwner = code;
		if (stored) compiled.discardStored = [this] { ++discards; stored = false; return true; };
		completion(std::move(compiled));
	}
	br::PipelineLayoutBinding StandardLayout(br::PipelineLayoutKind, org::DeviceInstanceId) override {
		return { rhi::PipelineLayoutHandle{ 0, 1 }, nullptr };
	}
	bool stored = false;
	uint32_t fresh = kFresh;
	uint32_t compiles = 0, discards = 0;
};

struct Outcome {
	bool ready = false;
	uint32_t compiles = 0, creates = 0, discards = 0;
	uint64_t source = 0, bytecode = 0;
	std::string error;
};

Outcome Build(bool stored, uint32_t fresh, const wchar_t* path, bool refuseAll = false, rhi::Result refusal = rhi::Result::InvalidArgument) {
	FakeDevice device;
	device.refuseAll = refuseAll;
	device.refusal = refusal;
	const auto compiler = std::make_shared<Compiler>();
	compiler->stored = stored;
	compiler->fresh = fresh;
	br::PipelineLibrary library(nullptr, compiler); // No task service: builds run in Request.
	library.RegisterDevice(kPrimary, rhi::Backend::D3D12, rhi::Device(&device, &DeviceTable()));
	br::ComputePipelineDesc desc;
	desc.name = "rhiprog";
	desc.shader = br::PipelineShaderSource{ path, L"CS", L"cs_6_6" };
	const auto entry = library.Acquire(br::PipelineDesc{ std::move(desc) });
	library.Request(entry, kPrimary);
	Outcome outcome;
	outcome.ready = library.Wait(entry, kPrimary) == br::PipelineBuildStatus::Ready;
	outcome.compiles = compiler->compiles;
	outcome.creates = device.creates;
	outcome.discards = compiler->discards;
	if (outcome.ready) {
		const auto payload = entry->State().GetPayload(kPrimary);
		outcome.source = payload->sourceHash;
		outcome.bytecode = payload->bytecodeHash;
	} else {
		outcome.error = entry->Error(kPrimary);
	}
	return outcome;
}

int Fail(const char* id, const char* expected, const Outcome& got) {
	std::printf("BUG %s: expected %s, got ready %d, %u compiles, %u creates, %u discards (%s)\n", id, expected, got.ready, got.compiles, got.creates,
		got.discards, got.error.c_str());
	return 1;
}

int Test(const std::string& id) {
	const auto plain = Build(false, kFresh, L"a.hlsl");
	if (!plain.ready || plain.compiles != 1 || plain.creates != 1) {
		std::printf("CONTROL broken: a shader built from source gives no pipeline (%s)\n", plain.error.c_str());
		return 2;
	}
	std::printf("CONTROL ok\n");
	if (id == "F3") {
		const auto refused = Build(true, kFresh, L"a.hlsl");
		if (!refused.ready || refused.discards != 1 || refused.compiles != 2) return Fail("rhiprog-F3", "one discard, a second compile and a pipeline", refused);
		const auto always = Build(true, kFresh, L"a.hlsl", true);
		if (always.ready || always.discards != 1 || always.creates != 2) return Fail("rhiprog-F3", "one retry, then a failed build", always);
		const auto lost = Build(true, kFresh, L"a.hlsl", true, rhi::Result::DeviceRemoved);
		if (lost.ready || lost.discards != 0 || lost.compiles != 1) return Fail("rhiprog-F3", "a lost device to discard nothing", lost);
	} else {
		const auto again = Build(false, kFresh, L"a.hlsl");
		const auto otherCode = Build(false, kOther, L"a.hlsl");
		const auto otherSource = Build(false, kFresh, L"b.hlsl");
		if (!plain.source || !plain.bytecode || again.source != plain.source || again.bytecode != plain.bytecode || otherCode.bytecode == plain.bytecode ||
			otherCode.source != plain.source || otherSource.source == plain.source || otherSource.bytecode != plain.bytecode) {
			std::printf("BUG rhiprog-F4: expected hashes that follow the source and the bytecode, got source %llx and bytecode %llx\n",
				static_cast<unsigned long long>(plain.source), static_cast<unsigned long long>(plain.bytecode));
			return 1;
		}
	}
	std::printf("PASS rhiprog-%s\n", id.c_str());
	return 0;
}

} // namespace

int main(int argc, char** argv) {
	try {
		const std::string id = argc > 1 ? argv[1] : "";
		if (id != "F3" && id != "F4") {
			std::printf("SETUP broken: the argument is F3 or F4\n");
			return 2;
		}
		return Test(id);
	} catch (const std::exception& e) {
		std::printf("SETUP broken: %s\n", e.what());
		return 2;
	}
}
