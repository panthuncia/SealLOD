// What a mesh instance holds in the renderer's stores must be given back exactly once, and only when no frame can read it any more.
//
// The scene's instance and the renderer's frozen copies share it (MeshInstance::GetMaterialUse). Releasing twice would free a row that has a
// new owner; releasing while the draw set still has the object, or while frames in flight read it, would let a new object take a row that is
// being drawn. The clock and sequences here are made up: SceneRetirementQueue only compares them. CPU only.
// Returns 0 pass, 1 bug, 2 broken control or setup.
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <memory>
#include <optional>
#include <vector>

#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "Scene/Ingestion/MeshMaterialUse.h"
#include "Scene/Ingestion/SceneRetirementQueue.h"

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

int failures = 0;

void Expect(const char* what, int expected, int actual) {
	if (expected == actual) return;
	std::printf("BUG residency_released_once: %s: expected %d, got %d\n", what, expected, actual);
	++failures;
}

int Run() {
	const auto mesh = SphereMesh(NamedMaterial("material"));
	const auto queue = std::make_shared<br::render::SceneRetirementQueue>();
	int held = 0, releases = 0;
	const auto run = [&](std::uint64_t written, std::optional<std::uint64_t> published, std::uint64_t completed, std::uint64_t safeAt) {
		for (const auto& release : queue->TakeReady([&] { return written; }, published, completed, safeAt)) release();
	};
	const auto spawn = [&] {
		auto instance = MeshInstance::CreateShared(mesh);
		++held;
		instance->SetMaterialUse(std::shared_ptr<br::render::MeshMaterialUse>(new br::render::MeshMaterialUse{}, [&](br::render::MeshMaterialUse* use) {
			delete use;
			queue->Retire([&] { --held; ++releases; });
		}));
		return instance;
	};

	// One object: scene instance, the renderer's copy, removal, then the draw set and the frames that follow.
	auto instance = spawn();
	auto copy = MeshInstance::CreateFrozenCopy(*instance);
	if (held != 1 || !instance->GetMaterialUse() || copy->GetMaterialUse() != instance->GetMaterialUse()) {
		std::puts("CONTROL broken: the copy does not share the instance's use");
		return 2;
	}
	instance->ReleaseResidency();
	instance->ReleaseResidency();
	instance.reset();
	run(5, 5, 100, 107);
	run(5, 5, 200, 207);
	Expect("releases while the renderer's copy remains", 0, releases);
	copy.reset();                 // removed from the draw set at write 6
	run(6, 5, 300, 307);          // the published draw set still has it
	run(7, 5, 400, 407);          // a later write must not move its sequence
	Expect("releases while the published draw set has the object", 0, releases);
	run(7, 6, 500, 507);          // covered from here on
	run(7, 6, 506, 513);          // frames of 500 are in flight
	Expect("releases while frames are in flight", 0, releases);
	run(7, 6, 507, 514);
	run(7, 6, 600, 607);
	Expect("releases of one object", 1, releases);

	// Spawned and removed over and over, in the order of a scene that is deactivated and of one that destroys the object.
	releases = 0;
	std::uint64_t clock = 1000;
	for (int i = 0; i < 32; ++i, clock += 10) {
		auto object = spawn();
		auto drawn = MeshInstance::CreateFrozenCopy(*object);
		if (i % 2 == 0) object->ReleaseResidency();
		object.reset();
		drawn.reset();
		run(10 + i, 10 + i, clock, clock + 7);
	}
	run(100, 100, clock, clock + 7);
	Expect("releases of 32 objects", 32, releases);
	Expect("uses held at the end", 0, held);

	// What still waits at shutdown is given back too, whether or not a frame looked at it.
	spawn().reset();
	run(101, 100, clock, clock + 7);
	spawn().reset();
	for (const auto& release : queue->TakeAll()) release();
	Expect("uses held after shutdown", 0, held);

	if (failures != 0) return 1;
	std::puts("PASS: each use is given back once, after the last copy, the draw set and the frames in flight");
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
	std::fflush(nullptr);
	std::_Exit(result);
}
