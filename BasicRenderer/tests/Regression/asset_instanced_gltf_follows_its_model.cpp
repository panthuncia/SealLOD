// A model placed in a scene takes every one of its parts with it, also a glTF node with EXT_mesh_gpu_instancing: each instance is drawn
// at its placement within the file, then the model's.

#include "asset_scene_support.h"

#include <nlohmann/json.hpp>

#include <cstdlib>

namespace {
using namespace DirectX;
using nlohmann::json;
namespace fs = std::filesystem;

int Run(const fs::path& root)
{
	rev::WriteGridBuffer(root / "grid.bin", false);
	const json plain = json::parse(rev::GridGltfJson("grid.bin", "[1,1,1,1]"));
	std::ofstream(root / "plain.gltf") << plain.dump();

	// The same grid at x = 0 and x = 3.
	const float offsets[6] = { 0, 0, 0, 3, 0, 0 };
	std::ofstream(root / "instances.bin", std::ios::binary).write(reinterpret_cast<const char*>(offsets), sizeof(offsets));
	json instanced = plain;
	instanced["extensionsUsed"] = json::array({ "EXT_mesh_gpu_instancing" });
	instanced["buffers"].push_back({ { "uri", "instances.bin" }, { "byteLength", sizeof(offsets) } });
	instanced["bufferViews"].push_back({ { "buffer", 1 }, { "byteOffset", 0 }, { "byteLength", sizeof(offsets) } });
	instanced["accessors"].push_back({ { "bufferView", 3 }, { "componentType", 5126 }, { "count", 2 }, { "type", "VEC3" } });
	instanced["nodes"][0]["extensions"]["EXT_mesh_gpu_instancing"]["attributes"]["TRANSLATION"] = 3;
	std::ofstream(root / "instanced.gltf") << instanced.dump();

	const XMMATRIX world = XMMatrixTranslation(100.0f, 0.0f, 0.0f);
	const auto one = asset::DrawnMatrices(root / "plain.gltf", world);
	if (!rev::Control(one && one->size() == 1u && asset::Near(asset::Transform({ 0, 0, 0 }, one->front()), { 100, 0, 0 }),
			"a part without instances is drawn where the model is placed")) return rev::kBroken;
	const auto two = asset::DrawnMatrices(root / "instanced.gltf", world);
	if (!two || two->size() != 2u) std::printf("instanced: %s, %zu drawn\n", two ? "loaded" : "not loaded", two ? two->size() : 0);
	if (!rev::Control(two && two->size() == 2u, "an instanced part is drawn once per instance")) return rev::kBroken;

	const XMFLOAT3 first = asset::Transform({ 0, 0, 0 }, (*two)[0]), second = asset::Transform({ 0, 0, 0 }, (*two)[1]);
	if (!asset::Near(first, { 100, 0, 0 }) || !asset::Near(second, { 103, 0, 0 })) {
		std::printf("BUG asset-3: expected the instances at x = 100 and 103, got %g and %g\n", first.x, second.x);
		return rev::kBug;
	}

	// Moved again, they go with it: their placements are not added up.
	const auto moved = asset::DrawnMatrices(root / "instanced.gltf", world, XMFLOAT3{ 200, 0, 0 });
	if (!rev::Control(moved && moved->size() == 2u, "a moved instanced part is drawn once per instance")) return rev::kBroken;
	const XMFLOAT3 movedFirst = asset::Transform({ 0, 0, 0 }, (*moved)[0]), movedSecond = asset::Transform({ 0, 0, 0 }, (*moved)[1]);
	if (!asset::Near(movedFirst, { 200, 0, 0 }) || !asset::Near(movedSecond, { 203, 0, 0 })) {
		std::printf("BUG asset-3: expected the moved instances at x = 200 and 203, got %g and %g\n", movedFirst.x, movedSecond.x);
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main()
{
	const int result = rev::Main("asset_instanced_gltf", Run);
	std::fflush(stdout);
	std::_Exit(result); // the scene world outlives the test; its teardown is not under test
}
