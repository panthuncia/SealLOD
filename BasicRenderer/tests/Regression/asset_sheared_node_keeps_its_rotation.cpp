// A glTF node rotated under a parent scaled along one axis is drawn with the file's own transform. The product is sheared, so no single
// translation, rotation and scale can stand for it.

#include "asset_scene_support.h"

#include <nlohmann/json.hpp>

#include <cstdlib>

namespace {
using namespace DirectX;
using nlohmann::json;
namespace fs = std::filesystem;

// The grid rotated by 45 degrees about z, under a parent of the given scale.
fs::path Write(const fs::path& path, json scale)
{
	json file = json::parse(rev::GridGltfJson("grid.bin", "[1,1,1,1]"));
	const double half = 0.38268343236508977, cosine = 0.9238795325112867;
	file["nodes"] = json::array({
		{ { "scale", std::move(scale) }, { "children", json::array({ 1 }) } },
		{ { "mesh", 0 }, { "rotation", json::array({ 0.0, 0.0, half, cosine }) } } });
	std::ofstream(path) << file.dump();
	return path;
}

int Run(const fs::path& root)
{
	rev::WriteGridBuffer(root / "grid.bin", false);
	const float s = 0.70710678f;
	const auto uniform = asset::DrawnMatrices(Write(root / "uniform.gltf", json::array({ 4, 4, 4 })), XMMatrixIdentity());
	if (!rev::Control(uniform && uniform->size() == 1u && asset::Near(asset::Transform({ 1, 0, 0 }, uniform->front()), { 4 * s, 4 * s, 0 }),
			"a rotated node under a uniformly scaled parent is drawn rotated")) return rev::kBroken;

	const auto sheared = asset::DrawnMatrices(Write(root / "sheared.gltf", json::array({ 4, 1, 1 })), XMMatrixIdentity());
	if (!sheared || sheared->size() != 1u) std::printf("sheared: %s, %zu drawn\n", sheared ? "loaded" : "not loaded", sheared ? sheared->size() : 0);
	if (!rev::Control(sheared && sheared->size() == 1u, "the node under a stretched parent is drawn")) return rev::kBroken;
	const XMFLOAT3 drawn = asset::Transform({ 1, 0, 0 }, sheared->front());
	if (!asset::Near(drawn, { 4 * s, s, 0 })) {
		std::printf("BUG asset-4: expected (1, 0, 0) at (%g, %g, 0), got (%g, %g, %g)\n", 4 * s, s, drawn.x, drawn.y, drawn.z);
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main()
{
	const int result = rev::Main("asset_sheared_node", Run);
	std::fflush(stdout);
	std::_Exit(result); // the scene world outlives the test; its teardown is not under test
}
