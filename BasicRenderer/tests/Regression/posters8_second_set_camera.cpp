// posters-F2. Scene::SetCamera on an active scene that has a camera already replaces the primary camera. The snapshots must say so: the
// old camera is removed, or exported as no longer primary. ViewManager::CreateView throws for a second primary view, and
// SceneRenderBridge::IngestSnapshot ends the process for any exception after it began, so two primary cameras end the process.
// CPU only: exports snapshots of a scene without a renderer (as object_replaced_id_is_exported_as_new.cpp).
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <vector>

#include <flecs.h>

#include "BasicRenderer/Scene/Components.h"
#include "BasicRenderer/Scene/Scene.h"
#include "BasicRenderer/Scene/SceneRenderBridge.h"
#include "Runtime/Settings/SettingsManager.h"

namespace {

std::size_t PrimaryCameras(const br::render::SceneFrameSnapshot& snapshot) {
	return static_cast<std::size_t>(std::ranges::count_if(snapshot.changedCameras, [](const auto& camera) { return camera.primary; }));
}

int Run() {
	auto& settings = SettingsManager::GetInstance();
	settings.registerSetting<std::uint8_t>("numDirectionalLightCascades", 4);
	settings.registerSetting<std::vector<float>>("directionalLightCascadeSplits", {});

	Scene scene;
	scene.GetRoot().add<Components::ActiveScene>(); // as Renderer::SetCurrentScene does
	const auto setCamera = [&](float x) {
		scene.SetCamera({ x, 0.0f, 5.0f }, { x, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f }, 1.0f, 1.5f, 0.1f, 100.0f);
		return scene.GetPrimaryCamera().get<Components::StableSceneID>().value;
	};

	const br::render::SceneRenderBridge bridge;
	const std::uint64_t first = setCamera(0.0f);
	const auto before = bridge.ExportSnapshot(scene, 1, 1);
	if (PrimaryCameras(before) != 1 || before.primaryCameraStableID != first) {
		std::printf("CONTROL BROKEN: expected the first camera as the only primary one, got %zu\n", PrimaryCameras(before));
		return 2;
	}
	std::puts("CONTROL ok: the first camera is exported as the only primary one");

	const std::uint64_t second = setCamera(1.0f);
	const auto next = bridge.ExportSnapshot(scene, 2, 2);
	if (second == first || next.primaryCameraStableID != second) {
		std::puts("CONTROL BROKEN: the second camera is not the primary one of the next snapshot");
		return 2;
	}
	std::puts("CONTROL ok: the second camera is the primary one of the next snapshot");

	int result = 0;
	const bool removed = std::ranges::find(next.removedCameraIDs, first) != next.removedCameraIDs.end();
	const bool demoted = std::ranges::any_of(next.changedCameras, [&](const auto& camera) { return camera.stableID == first && !camera.primary; });
	if (!removed && !demoted) {
		std::puts("BUG posters-F2: expected the next snapshot to remove or demote the first camera, got neither");
		result = 1;
	}
	// What a renderer that takes the scene from here on gets (SetCurrentScene clears the bridge).
	const br::render::SceneRenderBridge other;
	if (const auto primaries = PrimaryCameras(other.ExportSnapshot(scene, 1, 1)); primaries != 1) {
		std::printf("BUG posters-F2: expected 1 primary camera in a full snapshot, got %zu\n", primaries);
		result = 1;
	}
	if (result == 0) std::puts("PASS");
	return result;
}

} // namespace

int main() {
	int result = 2;
	try {
		result = Run();
	} catch (const std::exception& e) {
		std::printf("CONTROL BROKEN: exception: %s\n", e.what());
	}
	// The scene world lives until the process ends, with its worker threads.
	std::fflush(nullptr);
	std::_Exit(result);
}
