// bruse-F2 (CPU, no device). A live recompile of a described pipeline (PSOManager::RequestRecompile, the control pipe's
// pso.recompile) that a shader reload supersedes. PipelineLibrary::Rebuild drops the superseded rebuild without calling
// `completed`, the only place PSOManager ends the job. Expected value: LiveJobState's terminal states; a job whose compile
// ended is not Compiling, and its pipeline can be recompiled again.
// No device is registered with the library, so every build ends with an error, as when the edited shader does not compile.
#include "Pipeline/PipelineState/PSOManager.h"
#include "Pipeline/PipelineState/PipelineLibrary.h"
#include "Render/Runtime/ITaskService.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>

#include "bruse6_test_support.h"

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

class Scope final : public org::runtime::ITaskScope {
public:
	void Cancel() noexcept override {}
	void Wait() override {}
	void CancelAndWait() override {}
	bool Idle() const noexcept override { return true; }
};

// Runs each build at once, or holds it until the test releases it (a compile that takes a while).
class Tasks final : public org::runtime::ITaskService {
public:
	void ParallelFor(std::string_view, size_t count, std::function<void(size_t)> body) override {
		for (size_t i = 0; i < count; ++i) body(i);
	}
	void ParallelForLimited(std::string_view name, size_t count, size_t, std::function<void(size_t)> body) override {
		ParallelFor(name, count, std::move(body));
	}
	std::shared_ptr<org::runtime::ITaskScope> CreateScope(std::string_view) override { return std::make_shared<Scope>(); }
	bool Submit(const std::shared_ptr<org::runtime::ITaskScope>&, org::runtime::TaskPriority, std::string_view,
		std::function<void()>&& body) override {
		if (hold) held.push_back(std::move(body));
		else body();
		return true;
	}
	bool ScheduleAfter(const std::shared_ptr<org::runtime::ITaskScope>&, std::chrono::steady_clock::duration,
		org::runtime::TaskPriority, std::string_view, std::function<void()>&&) override { return false; }

	bool hold = false;
	std::vector<std::function<void()>> held;
};

class NoCompiler final : public br::PipelineCompiler {
public:
	void Compile(const br::PipelineCompileRequest&, Completion completion) override {
		br::CompiledPipeline result;
		result.error = "no compiler in this test";
		completion(std::move(result));
	}
	br::PipelineLayoutBinding StandardLayout(br::PipelineLayoutKind, org::DeviceInstanceId) override { return {}; }
};

br::PipelineLibraryEntryPtr Declare(br::PipelineLibrary& library, const char* name, const wchar_t* path) {
	br::ComputePipelineDesc desc;
	desc.name = name;
	desc.shader = br::PipelineShaderSource{ path, L"CS", L"cs_6_6" };
	auto entry = library.Acquire(br::PipelineDesc{ std::move(desc) });
	library.Request(entry, org::DeviceInstanceId::Primary);
	return entry;
}

// The job's state once it left Queued and Compiling, or what it still is after 3 s of frames.
br::diagnostics::LiveJobState Settle(PSOManager& manager, uint64_t job) {
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
	for (;;) {
		manager.PublishPendingLivePipelines();
		const auto info = manager.GetLiveJob(job);
		const auto state = info ? info->state : br::diagnostics::LiveJobState::Queued;
		if ((state != br::diagnostics::LiveJobState::Queued && state != br::diagnostics::LiveJobState::Compiling)
			|| std::chrono::steady_clock::now() > deadline) return state;
		std::this_thread::sleep_for(std::chrono::milliseconds(2));
	}
}

int Check(PSOManager& manager, br::PipelineLibrary& library, Tasks& tasks) {
	using br::diagnostics::LiveJobState;
	const auto plain = Declare(library, "bruse.plain", L"plain.hlsl");
	const auto edited = Declare(library, "bruse.edited", L"edited.hlsl");
	if (!bruse::Control(plain->Status(org::DeviceInstanceId::Primary) == br::PipelineBuildStatus::Failed,
			"the first build ended (with an error: no device)")) return bruse::kBroken;

	const auto alone = manager.RequestRecompile("bruse.plain");
	if (!bruse::Control(Settle(manager, alone) == LiveJobState::Failed, "a recompile without a reload ends its job")) return bruse::kBroken;
	bool again = true;
	try { (void)Settle(manager, manager.RequestRecompile("bruse.plain")); } catch (const std::exception&) { again = false; }
	if (!bruse::Control(again, "and the pipeline can be recompiled again")) return bruse::kBroken;

	// The compile is still running when the user reloads all shaders.
	tasks.hold = true;
	const auto job = manager.RequestRecompile("bruse.edited");
	tasks.hold = false;
	if (!bruse::Control(tasks.held.size() == 1, "the recompile is in flight")) return bruse::kBroken;
	std::string error;
	(void)manager.RebuildAllPipelines(error);
	for (auto& build : tasks.held) build();
	tasks.held.clear();

	const auto state = Settle(manager, job);
	std::string refused;
	try { (void)Settle(manager, manager.RequestRecompile("bruse.edited")); } catch (const std::exception& e) { refused = e.what(); }
	if (state == LiveJobState::Compiling || !refused.empty()) {
		std::printf("BUG F2: expected the superseded recompile's job to end, got state %d (1 = compiling); the next recompile: %s\n",
			static_cast<int>(state), refused.empty() ? "accepted" : refused.c_str());
		return bruse::kBug;
	}
	return bruse::kPass;
}

int Test() {
	auto& scheduler = br::TaskSchedulerManager::GetInstance();
	scheduler.InitializeForPlugin(2);
	const auto tasks = std::make_shared<Tasks>();
	const auto library = std::make_shared<br::PipelineLibrary>(tasks, std::make_shared<NoCompiler>());
	auto& manager = PSOManager::GetInstance();
	manager.SetPipelineLibrary(library);
	const int result = Check(manager, *library, *tasks);
	scheduler.Cleanup();
	manager.SetPipelineLibrary(nullptr);
	return result;
}

} // namespace

int main() { return bruse::Run(&Test); }
