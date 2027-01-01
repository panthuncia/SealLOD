// FrameReadbackCaptures: the same capture, asked for again and again across graph rebuilds, keeps one capture site.
// The CLod telemetry sample asked for buffers that every graph makes anew. The running graph's copy pass held its buffer, so
// the site of that buffer outlived the graph, the next graph got a copy of it too, and each sample added passes for ever.
//   object      each sample asks for the running graph's buffer. Expected: one copy pass in each graph, one site.
//   identifier  each sample asks by identifier. Expected: one rebuild in all, one copy pass in each graph, and the contents of the
//               buffer of the graph that runs.
//   names       CLod's identifiers of its diagnostic buffers, and the lookup of them in a graph under construction.
// GPU (WARP, and no other adapter): each graph has one 256-byte copy for the anchor pass and the captures' copies.
// Returns 0: passed, 1: the bug, 2: a control or the setup failed, 77: no WARP adapter.

#include "Runtime/IO/ReadbackCaptureService.h"

#include <ORGClusterLOD/Runtime/CLodBuildContext.h>
#include <ORGClusterLOD/Runtime/CLodDiagnostics.h>

#include <OpenRenderGraph/GraphHost.h>
#include <OpenRenderGraph/Runtime.h>

#include "../../../OpenRenderGraph/tests/TestTaskService.h"
#include "Render/PassBuilders.h"
#include "Render/PassExecutionContext.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "Render/RenderGraph/RenderGraphExtension.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/Buffers/Buffer.h"

#include <rhi.h>

#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {

#define SETUP(condition) do { if (!(condition)) { std::printf("SETUP FAILED %s:%d: %s\n", __FILE__, __LINE__, #condition); return 2; } } while (false)

constexpr const char* kAnchor = "WriteList";
constexpr const char* kListName = "test.list";
constexpr uint32_t kSamples = 6;

struct Bindings {
	org::ResourceBindingToken from, to;
};

class CopyPass final : public org::TypedRenderGraphPass<CopyPass, org::EmptyPassFrameData, Bindings> {
public:
	CopyPass(std::shared_ptr<org::Buffer> from, std::shared_ptr<org::Buffer> to) : m_from(std::move(from)), m_to(std::move(to)) {}
	void Revision(std::vector<uint64_t>&) const {}
	Bindings Declare(org::PassBuilder& builder) {
		builder.PreferQueue(org::QueueKind::Graphics);
		Bindings bindings;
		bindings.from = builder.CopySource(m_from);
		bindings.to = builder.CopyDestination(m_to);
		return bindings;
	}
	static void Record(const Bindings& bindings, org::PassRecordContext& recording) {
		recording.Commands().CopyBufferRegion(recording.Resolve(bindings.to).GetHandle(), 0, recording.Resolve(bindings.from).GetHandle(), 0, 256);
	}

private:
	std::shared_ptr<org::Buffer> m_from, m_to;
};

struct State {
	std::shared_ptr<org::Buffer> list; // of the graph built last
	uint32_t builds = 0;
	size_t capturePasses = 0; // in the graph built last
};

std::shared_ptr<org::Buffer> MakeSource(uint32_t word) {
	auto buffer = org::Buffer::CreateShared(rhi::ContentLifetime::Persistent, rhi::HeapType::Upload, 256);
	void* mapped = nullptr;
	buffer->GetAPIResource().Map(&mapped);
	if (!mapped) throw std::runtime_error("could not map the source");
	std::memcpy(mapped, &word, sizeof(word));
	buffer->GetAPIResource().Unmap(0, 256);
	return buffer;
}

// A new list in each graph, whose first word is the number of the build, and then the captures.
class Extension final : public org::IRenderGraphExtension {
public:
	Extension(State& state, std::unique_ptr<org::IRenderGraphExtension> captures) : m_state(state), m_captures(std::move(captures)) {}
	void GatherStructuralPasses(org::RenderGraph& graph, std::vector<org::ExternalPassDesc>& out) override {
		m_state.list = org::Buffer::CreateShared(rhi::ContentLifetime::Persistent, rhi::HeapType::DeviceLocal, 256);
		m_state.list->SetName(kListName);
		out.push_back(org::ExternalPassDesc::Copy(kAnchor, std::make_shared<CopyPass>(MakeSource(++m_state.builds), m_state.list))
			.At(org::ExternalInsertPoint::Begin()).PreferQueue(org::QueueKind::Graphics));
		const size_t before = out.size();
		m_captures->GatherStructuralPasses(graph, out);
		m_state.capturePasses = out.size() - before;
	}

private:
	State& m_state;
	std::unique_ptr<org::IRenderGraphExtension> m_captures;
};

int Case(const std::shared_ptr<org::Runtime>& runtime, rhi::Device device, bool byIdentifier) {
	const char* name = byIdentifier ? "identifier" : "object";
	State state;
	br::FrameReadbackCaptures captures;
	org::GraphHost host(org::GraphHost::Desc{ .runtime = runtime, .framesInFlight = 2, .epochOrder = { 0 } });
	host.AddExtension("test", [&] {
		return std::make_unique<Extension>(state, captures.CreateExtension([&state](const std::string& identifier) -> std::shared_ptr<org::Resource> {
			return identifier == kListName ? state.list : nullptr;
		}));
	});
	rhi::TimelinePtr fence;
	SETUP(!rhi::Failed(device.CreateTimeline(fence, 1)));
	uint32_t captureRebuilds = 0;
	// What Renderer does each frame. The GPU is idle before the captures are answered, so a fence that is already reached will do.
	const auto frame = [&] {
		if (captures.ConsumeRebuildRequest()) {
			++captureRebuilds;
			host.RequestRebuild("readback capture site added");
		}
		host.ExecuteFrame();
		(void)device.WaitIdle();
		captures.NoteFrameSubmitted(fence.Get(), 1);
		captures.ProcessCompleted();
	};
	frame();
	SETUP(state.builds == 1 && state.capturePasses == 0);

	size_t mostPasses = 0, mostSites = 0;
	uint32_t answered = 0, stale = 0;
	for (uint32_t sample = 0; sample < kSamples; ++sample) {
		const auto answer = [&](br::ReadbackCaptureResult&& result) {
			uint32_t word = 0;
			if (result.data.size() >= sizeof(word)) std::memcpy(&word, result.data.data(), sizeof(word));
			++answered;
			if (word != state.builds) ++stale;
		};
		if (byIdentifier) captures.RequestGraphResourceCapture(kAnchor, kListName, {}, answer);
		else captures.RequestReadbackCapture(kAnchor, state.list.get(), {}, answer);
		for (uint32_t i = 0; i < 3; ++i) {
			frame();
			mostPasses = (std::max)(mostPasses, state.capturePasses);
			mostSites = (std::max)(mostSites, captures.SiteCount());
		}
		// A rebuild for another reason between two samples.
		host.RequestRebuild("test: something else changed");
		frame();
		mostPasses = (std::max)(mostPasses, state.capturePasses);
	}
	const uint32_t builds = state.builds;
	(void)device.WaitIdle();
	host.DestroyGraph();
	captures.Shutdown();
	std::printf("%s: %u samples, %u answered, %u builds, %u of them for captures, at most %zu copy passes in a graph and %zu sites, %u stale\n", name,
		kSamples, answered, builds, captureRebuilds, mostPasses, mostSites, stale);
	SETUP(answered == kSamples);
	SETUP(builds == 1 + kSamples + captureRebuilds);
	int bugs = 0;
	if (mostPasses != 1 || mostSites != 1) {
		std::printf("BUG %s: expected one copy pass and one site, got %zu and %zu\n", name, mostPasses, mostSites);
		++bugs;
	}
	// A capture of an object copies that object, which the new graph no longer writes: only the identifier follows the graph.
	if (byIdentifier && (captureRebuilds != 1 || stale != 0)) {
		std::printf("BUG identifier: expected 1 rebuild and no stale contents, got %u and %u\n", captureRebuilds, stale);
		++bugs;
	}
	return bugs ? 1 : 0;
}

int Names() {
	using enum org::clod::CLodDiagnosticBuffer;
	using org::clod::CLodDiagnosticVariant;
	int bugs = 0;
	for (uint32_t variant = 0; variant <= static_cast<uint32_t>(CLodDiagnosticVariant::RayTracing); ++variant)
		for (uint32_t buffer = 0; buffer <= static_cast<uint32_t>(VirtualShadowFrame); ++buffer) {
			const auto identifier = org::clod::CLodDiagnosticBufferIdentifier(static_cast<CLodDiagnosticVariant>(variant), static_cast<org::clod::CLodDiagnosticBuffer>(buffer));
			const auto parsed = org::clod::ParseCLodDiagnosticBufferIdentifier(identifier);
			if (!parsed || static_cast<uint32_t>(parsed->variant) != variant || static_cast<uint32_t>(parsed->buffer) != buffer) {
				std::printf("BUG names: '%s' does not name variant %u, buffer %u\n", identifier.c_str(), variant, buffer);
				++bugs;
			}
		}
	for (const char* other : { "", "test.list", "CLod::Diagnostics/", "CLod::Diagnostics/0", "CLod::Diagnostics/0/99", "CLod::Diagnostics/9/0", "CLod::Diagnostics/0/0x" })
		if (org::clod::ParseCLodDiagnosticBufferIdentifier(other)) {
			std::printf("BUG names: '%s' was taken for a diagnostic buffer\n", other);
			++bugs;
		}

	// A build's own buffer, and not the one it replaced.
	org::clod::CLodBuildContext build;
	build.Begin({});
	const auto record = [&](std::shared_ptr<org::Resource> resource) {
		org::clod::CLodDiagnosticRecord made;
		made.resource = std::move(resource);
		made.buffers = org::clod::CLodDiagnosticBufferBit(VisibleClusters);
		made.key = "visible clusters";
		build.RecordDiagnostic(std::move(made));
	};
	const auto find = [&](org::clod::CLodDiagnosticBuffer buffer) { return build.RecordedDiagnostic(CLodDiagnosticVariant::VisibilityBuffer, buffer); };
	const auto first = org::Buffer::CreateSharedUnmaterialized(rhi::ContentLifetime::Persistent, rhi::HeapType::DeviceLocal, 256);
	const auto second = org::Buffer::CreateSharedUnmaterialized(rhi::ContentLifetime::Persistent, rhi::HeapType::DeviceLocal, 256);
	const bool none = !find(VisibleClusters);
	record(first);
	const bool one = find(VisibleClusters) == first;
	record(second);
	const bool two = find(VisibleClusters) == second;
	if (!none || !one || !two || find(VisibleClustersCounter)) {
		std::puts("BUG names: the build's record of a buffer was not found as it stands");
		++bugs;
	}
	build.End();
	return bugs ? 1 : 0;
}

int Run(rhi::Device device) {
	const auto runtime = org::Runtime::Create({ .device = device, .backend = rhi::Backend::D3D12, .tasks = std::make_shared<org::test::TestTaskService>(2) });
	SETUP(runtime);
	const int object = Case(runtime, device, false), identifier = Case(runtime, device, true), names = Names();
	const int result = object == 2 || identifier == 2 || names == 2 ? 2 : object | identifier | names;
	if (!result) std::puts("PASS");
	return result;
}

} // namespace

int main() {
	Microsoft::WRL::ComPtr<IDXGIFactory4> factory;
	Microsoft::WRL::ComPtr<IDXGIAdapter1> warp;
	if (FAILED(CreateDXGIFactory2(0, IID_PPV_ARGS(&factory))) || FAILED(factory->EnumWarpAdapter(IID_PPV_ARGS(&warp)))) {
		std::puts("SKIPPED: no WARP adapter");
		return 77;
	}
	rhi::DeviceCreateInfo create{};
	create.backend = rhi::Backend::D3D12;
	create.nativeAdapter = warp.Get();
	create.framesInFlight = 2;
	rhi::DevicePtr device;
	SETUP(!rhi::Failed(rhi::CreateD3D12Device(create, device)) && device);
	int result = 2;
	try {
		result = Run(device.Get());
	} catch (const std::exception& error) {
		std::printf("SETUP FAILED: %s\n", error.what());
	}
	// The verdict is known; static destruction in this order isn't what is tested.
	(void)device->WaitIdle();
	std::fflush(nullptr);
	std::_Exit(result);
}
