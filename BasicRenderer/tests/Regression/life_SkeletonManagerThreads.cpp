// SkeletonManager from the two threads that use it. The template publication lane acquires the instance of a wind type, and releases and
// destroys it when a registration is refused or the last template is let go. Meanwhile the render thread uploads dirty palettes, lists
// the active instances, and acquires and releases posed objects.
// Without a lock this ends in a use after free or a broken table: a crash here, or a report when built with AddressSanitizer.
//
// CPU only, no device: the manager is compiled here against buffers that only keep their ranges (life_SkeletonManagerFakes.h).
// Returns 0 pass, 1 the bug is present, 2 a broken control.
#include "life_SkeletonManagerFakes.h"

#include "Animation/Skeletons/SkeletonManager.cpp"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <deque>
#include <memory>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t kBones = 4;
constexpr int kRegistrations = 20000, kMinimumFrames = 200;
constexpr size_t kLiveTypes = 24, kLivePoses = 6;

class DroppedUploads final : public org::runtime::IUploadService {
public:
	void PostTextureSubresources(org::runtime::UploadTarget, rhi::Format, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
		std::shared_ptr<const std::vector<rhi::helpers::SubresourceData>>, std::shared_ptr<const void>, const char*, int) override {}
	void Initialize() override {}
	void SetUploadResolveContext(org::runtime::UploadResolveContext) override {}
	std::shared_ptr<org::RenderPass> GetUploadPass() const override { return nullptr; }
	void UploadData(const void*, size_t, org::runtime::UploadTarget, size_t, const char*, int) override {}
	void UploadTextureSubresources(org::runtime::UploadTarget, rhi::Format, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t,
		const rhi::helpers::SubresourceData*, uint32_t, const char*, int) override {}
	void QueueResourceCopy(const std::shared_ptr<org::Resource>&, const std::shared_ptr<org::Resource>&, size_t) override {}
	void ProcessDeferredReleases(uint32_t) override {}
	std::shared_ptr<org::TrackedUploadTicket> QueueTrackedStreamingUploadSegments(std::span<const org::StreamingUploadSegment>, size_t,
		org::WorkerOwnedDestination, size_t) override { return nullptr; }
	void Cleanup() override {}
};

std::shared_ptr<Skeleton> MakeInstance(bool wind) {
	std::vector<std::string> names;
	std::vector<int32_t> parents;
	for (uint32_t bone = 0; bone < kBones; ++bone) {
		names.push_back("bone" + std::to_string(bone));
		parents.push_back(static_cast<int32_t>(bone) - 1);
	}
	const std::vector<DirectX::XMMATRIX> identity(kBones, DirectX::XMMatrixIdentity());
	const auto base = std::make_shared<Skeleton>(std::move(names), std::move(parents), identity, std::vector<Components::Transform>{}, identity,
		wind ? std::vector<uint32_t>(kBones, 0u) : std::vector<uint32_t>{});
	auto instance = base->CopySkeleton();
	instance->SetExternalPose(identity);
	return instance;
}

// Distinct slots, one per instance.
bool SlotsAreDistinct(const SkeletonManager& manager) {
	std::set<uint32_t> slots;
	const auto views = manager.GetActiveInstanceViews();
	for (const auto& view : views) slots.insert(view.instanceSlot);
	return slots.size() == views.size();
}

} // namespace

int main() {
	std::setvbuf(stdout, nullptr, _IONBF, 0);
	spdlog::set_level(spdlog::level::warn);
	TaskSchedulerManager::GetInstance().Initialize();
	const auto manager = SkeletonManager::CreateShared(std::make_shared<DroppedUploads>(), 1024);

	{
		const auto one = MakeInstance(true);
		const uint32_t slot = manager->AcquireSkinningInstances({ &one, 1u });
		const bool listed = manager->GetActiveInstanceViews().size() == 1 && one->GetSkinningInstanceSlot() == slot && one->IsPoseDirty();
		manager->UpdateAllDirtyInstances();
		const bool uploaded = !one->IsPoseDirty();
		manager->ReleaseSkinningInstance(one.get());
		if (!listed || !uploaded || !manager->GetActiveInstanceViews().empty()) {
			std::printf("CONTROL broken: listed %d, uploaded %d\n", listed, uploaded);
			return 2;
		}
		std::puts("CONTROL ok");
	}

	// The skeletons of one renderable have neighbouring slots in their order, also where single ones were freed before.
	{
		const auto refused = [&](std::vector<std::shared_ptr<Skeleton>> run) {
			try {
				manager->AcquireSkinningInstances(run);
			} catch (const std::logic_error&) {
				return true;
			}
			return false;
		};
		std::vector<std::shared_ptr<Skeleton>> singles, run;
		for (int i = 0; i < 5; ++i) singles.push_back(MakeInstance(false));
		for (int i = 0; i < 3; ++i) run.push_back(MakeInstance(i == 1));
		for (const auto& single : singles) manager->AcquireSkinningInstances({ &single, 1u });
		manager->ReleaseSkinningInstance(singles[1].get()); // a hole that is too small
		const uint32_t first = manager->AcquireSkinningInstances(run);
		bool ok = SlotsAreDistinct(*manager);
		for (uint32_t slot = 0; slot < run.size(); ++slot) ok = ok && run[slot]->GetSkinningInstanceSlot() == first + slot;
		ok = ok && manager->AcquireSkinningInstances(run) == first;
		ok = ok && refused({ run[1], run[0] }) && refused({ run[0], singles[1] }) && refused({ singles[1], run[1] }) && refused({ singles[1], singles[1] });
		for (int holder = 0; holder < 2; ++holder) {
			ok = ok && run[2]->GetSkinningInstanceSlot() == first + 2u;
			for (const auto& instance : run) manager->ReleaseSkinningInstance(instance.get());
		}
		ok = ok && manager->GetActiveInstanceViews().size() == 4u;
		for (int i : { 0, 2, 3, 4 }) manager->ReleaseSkinningInstance(singles[i].get());

		org::clod::ClusterLODAssemblyTransform here, there;
		here.row0.w = 2.0f;
		there.row0.w = 3.0f;
		const uint32_t a = manager->AcquireSlotTransform(here), b = manager->AcquireSlotTransform(there);
		ok = ok && a != b && manager->AcquireSlotTransform(here) == a;
		manager->ReleaseSlotTransform(a);
		ok = ok && manager->AcquireSlotTransform(here) == a;
		manager->ReleaseSlotTransform(a);
		manager->ReleaseSlotTransform(a);
		manager->ReleaseSlotTransform(b);
		if (!ok || !manager->GetActiveInstanceViews().empty()) {
			std::puts("BUG: the skeletons of one renderable do not have neighbouring slots of their own");
			return 1;
		}
	}

	std::atomic<bool> rendering = false, registered = false;
	std::deque<std::shared_ptr<Skeleton>> types;
	std::thread lane([&] {
		while (!rendering) std::this_thread::yield();
		for (int i = 0; i < kRegistrations; ++i) {
			types.push_back(MakeInstance(true));
			manager->AcquireSkinningInstances({ &types.back(), 1u });
			if (types.size() <= kLiveTypes) continue;
			manager->ReleaseSkinningInstance(types.front().get());
			types.pop_front();
		}
		registered = true;
	});

	std::deque<std::shared_ptr<Skeleton>> poses;
	const std::vector<DirectX::XMMATRIX> pose(kBones, DirectX::XMMatrixTranslation(1.0f, 2.0f, 3.0f));
	int frames = 0, sharedSlots = 0;
	for (; !registered || frames < kMinimumFrames; ++frames) {
		manager->BeginFrame(frames);
		rendering = true;
		poses.push_back(MakeInstance(false));
		manager->AcquireSkinningInstances({ &poses.back(), 1u });
		for (const auto& posed : poses) posed->SetExternalPose(pose);
		if (poses.size() > kLivePoses) {
			manager->ReleaseSkinningInstance(poses.front().get());
			poses.pop_front();
		}
		manager->TickAnimations(0.016f);
		manager->UpdateAllDirtyInstances();
		if (!SlotsAreDistinct(*manager)) ++sharedSlots;
	}
	lane.join();

	// The next frame uploads every instance that is left.
	manager->BeginFrame(frames);
	manager->UpdateAllDirtyInstances();
	int neverUploaded = 0;
	for (const auto* list : { &types, &poses })
		for (const auto& instance : *list) neverUploaded += instance->IsPoseDirty();
	const size_t listed = manager->GetActiveInstanceViews().size(), expected = types.size() + poses.size();
	for (auto* list : { &types, &poses })
		for (const auto& instance : *list) manager->ReleaseSkinningInstance(instance.get());
	const size_t left = manager->GetActiveInstanceViews().size();
	size_t ranges = 0;
	for (const auto key : { Builtin::SkeletonResources::InverseBindMatrices, Builtin::SkeletonResources::BoneTransforms, Builtin::SkeletonResources::InverseSkinMatrices })
		ranges += std::static_pointer_cast<org::DynamicBuffer>(manager->ProvideResource(key))->Ranges();
	TaskSchedulerManager::GetInstance().Cleanup();

	std::printf("%d frames; frames with a shared slot %d, bad buffer calls %d, never uploaded %d, listed %zu of %zu, left %zu, ranges left %zu\n",
		frames, sharedSlots, life::badBufferCalls.load(), neverUploaded, listed, expected, left, ranges);
	const bool good = sharedSlots == 0 && life::badBufferCalls == 0 && neverUploaded == 0 && listed == expected && left == 0 && ranges == 0;
	std::puts(good ? "PASS" : "BUG: the two threads break the manager's tables");
	return good ? 0 : 1;
}
