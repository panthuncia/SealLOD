// An object that is destroyed and created again under the same stable ID between two snapshots must reach the renderer as a new one.
//
// Games reuse IDs (a reference whose 3D is reloaded keeps its form ID). The replacement starts at the generation the old object had, so
// comparing generations alone finds nothing to export. SceneRenderBridge::IngestSnapshot removes before it adds, so the snapshot must hold
// the ID in both lists, with the new object's content. Runs on a scene that is not active, so no device is needed.
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <vector>

#include <flecs.h>

#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "BasicRenderer/Scene/Components.h"
#include "BasicRenderer/Scene/Scene.h"
#include "BasicRenderer/Scene/SceneRenderBridge.h"
#include "Runtime/Settings/SettingsManager.h"

namespace {

std::shared_ptr<Material> NamedMaterial(const char* name) {
	MaterialDescription description;
	description.name = name;
	return Material::CreateShared(description);
}

std::shared_ptr<Mesh> SphereMesh(const std::shared_ptr<Material>& material) {
	org::clod::ClusterLODPrebuiltData data;
	data.objectBoundingSphere.sphere = { 0.0f, 0.0f, 0.0f, 1.0f };
	return Mesh::CreateShared(std::make_unique<std::vector<std::byte>>(), 12u, std::nullopt, 0u, std::vector<UINT32>{}, std::vector<MeshUvSetData>{},
		material, 0u, std::move(data));
}

// The material the snapshot gives the object, or null when the snapshot does not mention the object.
std::shared_ptr<Material> ExportedMaterial(const br::render::SceneFrameSnapshot& snapshot, std::uint64_t id) {
	for (const auto& renderable : snapshot.changedRenderables) {
		if (renderable.stableID == id && !renderable.meshInstances.meshInstances.empty())
			return renderable.meshInstances.meshInstances.front()->GetEffectiveMaterial();
	}
	return nullptr;
}

int Run() {
	auto& settings = SettingsManager::GetInstance();
	settings.registerSetting<std::uint8_t>("numDirectionalLightCascades", 4);
	settings.registerSetting<std::vector<float>>("directionalLightCascadeSplits", {});

	const auto before = NamedMaterial("before"), after = NamedMaterial("after");
	constexpr std::uint64_t kReplaced = 0x5A5A0001ull, kRemoved = 0x5A5A0002ull;

	Scene scene;
	const br::render::SceneRenderBridge bridge;
	const auto create = [&](std::uint64_t id, const std::shared_ptr<Material>& material) {
		auto entity = scene.CreateRenderableEntityECS({ SphereMesh(material) }, L"object", id, DirectX::XMMatrixIdentity());
		entity.add<Components::Active>();
		return entity;
	};
	const auto isRemoved = [](const br::render::SceneFrameSnapshot& snapshot, std::uint64_t id) {
		return std::ranges::find(snapshot.removedRenderableIDs, id) != snapshot.removedRenderableIDs.end();
	};
	auto replaced = create(kReplaced, before);
	auto removed = create(kRemoved, before);

	std::uint64_t frame = 1;
	const auto first = bridge.ExportSnapshot(scene, frame, frame);
	++frame;
	const auto still = bridge.ExportSnapshot(scene, frame, frame);
	++frame;
	scene.ReleaseRenderableEntityECS(removed);
	scene.ReleaseRenderableEntityECS(replaced);
	create(kReplaced, after);
	const auto both = bridge.ExportSnapshot(scene, frame, frame);
	++frame;
	const auto stillAgain = bridge.ExportSnapshot(scene, frame, frame);
	if (ExportedMaterial(first, kReplaced) != before || ExportedMaterial(first, kRemoved) != before || !still.changedRenderables.empty()
		|| !isRemoved(both, kRemoved) || ExportedMaterial(both, kRemoved)) {
		std::puts("CONTROL broken: new, still or removed objects are not exported as such");
		return 2;
	}
	std::puts("CONTROL ok: new objects are exported once, a removed one is only in the removal list");

	if (!isRemoved(both, kReplaced) || ExportedMaterial(both, kReplaced) != after) {
		std::printf("BUG replaced_id_is_exported_as_new: expected the ID removed and present with the new content, got removed %d, present %d\n",
			isRemoved(both, kReplaced), ExportedMaterial(both, kReplaced) == after);
		return 1;
	}
	if (isRemoved(stillAgain, kReplaced) || !stillAgain.changedRenderables.empty()) {
		std::puts("BUG replaced_id_is_exported_as_new: the replacement was removed or exported again in the next snapshot");
		return 1;
	}
	std::puts("PASS: the replaced object is removed and exported as new in one snapshot, and stays");
	return 0;
}

} // namespace

int main() {
	int result = 2;
	try {
		result = Run();
	} catch (const std::exception& e) {
		std::fprintf(stderr, "setup failed: %s\n", e.what());
	}
	// The scene world lives until the process ends, with its worker threads.
	std::fflush(nullptr);
	std::_Exit(result);
}
