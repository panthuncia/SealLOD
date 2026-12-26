// Giving a placed object another material must reach the renderer in the next snapshot, also when nothing else in the scene moves.
//
// Scene::SetMeshInstanceMaterialOverride is how a material that finished loading late replaces the one an object was created with.
// The renderer only learns of it through SceneRenderBridge::ExportSnapshot, whose changedRenderables carry the copies it draws.
// Expected value: the material passed to the call, which returned true. Runs on a scene that is not active, so no device is needed;
// the part of the call that marks the change for the export is the same for both.
// Returns 0 pass, 1 bug, 2 broken control or setup.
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

	const auto placeholder = NamedMaterial("placeholder"), loaded = NamedMaterial("loaded");
	const auto mesh = SphereMesh(placeholder);
	constexpr std::uint64_t kID = 0x5A5A0001ull;

	Scene scene;
	const br::render::SceneRenderBridge bridge;
	auto entity = scene.CreateRenderableEntityECS({ mesh }, L"object", kID, DirectX::XMMatrixIdentity());
	entity.add<Components::Active>();

	std::uint64_t frame = 1;
	const auto first = ExportedMaterial(bridge.ExportSnapshot(scene, frame, frame), kID);
	++frame;
	const auto still = ExportedMaterial(bridge.ExportSnapshot(scene, frame, frame), kID);
	++frame;
	// A renderable change that is announced arrives, and the scene is still again afterwards.
	Components::MeshInstances changed = entity.get<Components::MeshInstances>();
	changed.BumpGeneration();
	entity.set<Components::MeshInstances>(changed);
	const auto announced = ExportedMaterial(bridge.ExportSnapshot(scene, frame, frame), kID);
	++frame;
	const auto stillAgain = ExportedMaterial(bridge.ExportSnapshot(scene, frame, frame), kID);
	++frame;
	if (first != placeholder || still || announced != placeholder || stillAgain) {
		std::printf("CONTROL broken: new %d, still %d, changed %d, still again %d\n", first == placeholder, !still, announced == placeholder, !stillAgain);
		return 2;
	}
	std::puts("CONTROL ok: a new or changed object is exported once with its material, an unchanged one is not");

	if (!scene.SetMeshInstanceMaterialOverride(entity, 0, loaded)) {
		std::puts("CONTROL broken: the material was not accepted");
		return 2;
	}
	for (int later = 0; later < 3; ++later, ++frame) {
		const auto material = ExportedMaterial(bridge.ExportSnapshot(scene, frame, frame), kID);
		if (material == loaded) {
			std::printf("PASS: the new material is in export %d after the change\n", later);
			return later == 0 ? 0 : 1;
		}
	}
	std::puts("BUG material_change_in_still_scene: expected the object with its new material in the next snapshot, got none in three snapshots");
	return 1;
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
