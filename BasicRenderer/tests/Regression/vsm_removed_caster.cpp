// Review 2026-12-26, area vsm, F1: a rigid shadow caster that leaves the scene (removed, deactivated, or switched to
// SkipShadowPass) must have the shadow pages under it invalidated, or its shadow stays in the cached static layer.
//
// BasicRenderer tells CLod's page invalidation about casters through ICLodInstanceChanges, which this test drives as the
// renderer does (BeginFrame, then ForEachMovedShadowCaster). A caster that left has no draw records to report there, so its last
// world bounds must arrive on the VSM's InvalidationQueue: in every frame up to the first whose published draw set lacks it, and
// not after. The same for a caster whose mesh is replaced.
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include <cstdint>
#include <cstdio>
#include <exception>
#include <functional>
#include <memory>
#include <vector>

#include <flecs.h>

#include <ORGVirtualShadowMaps/VsmTypes.h>

#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "BasicRenderer/Scene/Components.h"
#include "BasicRenderer/Scene/RendererComponents.h"
#include "Integrations/CLod/BrCLodInstanceChanges.h"
#include "Scene/ECS/RendererECSManager.h"

namespace {

using Changes = br::render::BrCLodInstanceChanges;

struct Reports {
	uint32_t moved = 0, settled = 0;
	uint32_t Total() const { return moved + settled; }
};

constexpr float kMeshRadius = 2.0f, kScale = 3.0f, kX = 100.0f;

std::shared_ptr<Mesh> SphereMesh() {
	org::clod::ClusterLODPrebuiltData data;
	data.objectBoundingSphere.sphere = { 1.0f, 0.0f, 0.0f, kMeshRadius };
	return Mesh::CreateShared(std::make_unique<std::vector<std::byte>>(), 12u, std::nullopt, 0u, std::vector<UINT32>{}, std::vector<MeshUvSetData>{},
		nullptr, 0u, std::move(data));
}

// Whether the queue got the caster's world bounds (the mesh sphere's centre at x = 1, scaled by 3 and moved to x = 100).
uint32_t DrainCaster(org::vsm::InvalidationQueue& queue) {
	uint32_t found = 0;
	for (const auto& bounds : queue.Drain(0u).bounds) {
		const float dx = bounds.center[0] - (kX + kScale);
		if (dx * dx + bounds.center[1] * bounds.center[1] + bounds.center[2] * bounds.center[2] < 1e-4f &&
			bounds.radius > kMeshRadius * kScale * 0.999f && bounds.radius < kMeshRadius * kScale * 1.01f && bounds.clipmapMask == 0xFFFFFFFFu) ++found;
	}
	return found;
}

// One frame: the published version holds every write.
Reports Frame(Changes& changes, std::uint64_t written, uint32_t record, std::uint64_t drawSet) {
	changes.BeginFrame(written, Changes::MaterialFrame{}, drawSet);
	Reports reports;
	changes.ForEachMovedShadowCaster([&](const org::clod::CLodInstanceChange& change) {
		for (const auto instance : change.instances) {
			if (instance != record) continue;
			((change.flags & org::clod::CLodInstanceSettled) != 0u ? reports.settled : reports.moved) += 1;
		}
	});
	return reports;
}

int Run() {
	flecs::world& world = RendererECSManager::GetInstance().GetWorld();
	std::uint64_t written = 1;
	std::uint64_t removals = 1;
	const auto queue = std::make_shared<org::vsm::InvalidationQueue>();
	Changes changes(Changes::MakeMovedShadowCasterQuery(), [&written] { return written; }, {}, { queue, [&removals] { return removals; } });
	const auto mesh = SphereMesh();

	struct Case {
		const char* name;
		std::function<void(flecs::entity)> leave;
	};
	const std::vector<Case> cases = {
		{ "removed", [](flecs::entity entity) { entity.destruct(); } },
		{ "its draw records removed", [](flecs::entity entity) { entity.remove<Components::ObjectDrawInfo>(); } },
		{ "deactivated", [](flecs::entity entity) { entity.remove<Components::Active>(); } },
		{ "kept out of the shadow pass", [](flecs::entity entity) { entity.add<Components::SkipShadowPass>(); } },
	};
	int bugs = 0;
	uint32_t record = 40;
	for (const Case& test : cases) {
		++record;
		// A caster arrives (its transform is new), settles, and stands still.
		flecs::entity caster = world.entity();
		Components::ObjectDrawInfo drawInfo{};
		drawInfo.instanceDrawRecordIndices = { record };
		PerObjectCB object{};
		object.modelMatrix = DirectX::XMMatrixScaling(kScale, kScale, kScale) * DirectX::XMMatrixTranslation(kX, 0.0f, 0.0f);
		object.prevModelMatrix = object.modelMatrix;
		caster.set<Components::RenderableObject>(Components::RenderableObject(object));
		caster.set<Components::MeshInstances>(Components::MeshInstances({ MeshInstance::CreateShared(mesh) }));
		caster.set<Components::ObjectDrawInfo>(drawInfo);
		caster.add<Components::Active>();
		caster.add<Components::RenderTransformUpdated>();
		++written;
		const Reports arrived = Frame(changes, written, record, removals);
		caster.remove<Components::RenderTransformUpdated>();
		const Reports settled = Frame(changes, written, record, removals);
		const Reports still = Frame(changes, written, record, removals);
		if (arrived.moved != 1 || settled.settled != 1 || still.Total() != 0) {
			std::printf("CONTROL failed (%s): moved %u, settled %u, still %u; expected 1, 1, 0\n", test.name, arrived.moved, settled.settled, still.Total());
			return 2;
		}
		if (const uint32_t early = DrainCaster(*queue); early != 0) {
			std::printf("CONTROL failed (%s): %u invalidations while the caster still stands, expected 0\n", test.name, early);
			return 2;
		}
		std::printf("CONTROL ok (%s): reported moved, settled, then not at all\n", test.name);
		test.leave(caster);
		++written;
		// Two frames whose published draw set still holds the caster, the first that lacks it, and two more.
		const std::uint64_t before = removals++;
		const bool expected[5] = { true, true, true, false, false };
		for (int frame = 0; frame < 5; ++frame) {
			Frame(changes, written, record, frame < 2 ? before : removals);
			const bool invalidated = DrainCaster(*queue) != 0;
			if (invalidated == expected[frame]) continue;
			std::printf("BUG F1 (%s): frame %d after the caster left: expected its last bounds %s, got %s\n", test.name, frame,
				expected[frame] ? "invalidated" : "not invalidated", invalidated ? "them" : "none");
			++bugs;
		}
		if (caster.is_alive()) caster.destruct();
	}
	if (bugs == 0) std::puts("PASS F1");
	return bugs == 0 ? 0 : 1;
}

} // namespace

int main() {
	try {
		RendererECSManager::GetInstance().Initialize();
		const int result = Run(); // its query goes before the world
		RendererECSManager::GetInstance().Cleanup();
		return result;
	} catch (const std::exception& e) {
		std::fprintf(stderr, "setup failed: %s\n", e.what());
		return 2;
	}
}
