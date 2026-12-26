// A USD model with a render mesh and a proxy of it draws the render mesh alone, not both on top of each other: the proxy purpose is a
// stand-in for viewports.

#include "asset_usd_support.h"

namespace {
namespace fs = std::filesystem;

// The render mesh, with a second mesh of the given purpose, and with more prims.
std::string Model(const char* secondPurpose, const std::string& more = {})
{
	const std::string grid = asset::GridAttributes();
	std::string text = std::string(asset::kUsdHeader) + "def Xform \"Root\"\n{\n"
		"def Mesh \"Full\"\n{\n    uniform token purpose = \"render\"\n" + grid + "}\n";
	if (secondPurpose) text += std::string("def Mesh \"Second\"\n{\n    uniform token purpose = \"") + secondPurpose + "\"\n" + grid + "}\n";
	return text + more + "}\n";
}

int Run(const fs::path&)
{
	const auto one = asset::Import("asset_one.usda", Model(nullptr));
	if (!rev::Control(one && one->parts.size() == 1u, "a render mesh is drawn")) return rev::kBroken;
	const auto two = asset::Import("asset_two.usda", Model("render"));
	if (!rev::Control(two && two->parts.size() == 2u, "two render meshes are both drawn")) return rev::kBroken;
	const auto proxied = asset::Import("asset_proxied.usda", Model("proxy"));
	if (!rev::Control(proxied && !proxied->parts.empty(), "a render mesh with a proxy imports")) return rev::kBroken;
	if (proxied->parts.size() != 1u || proxied->parts[0].name != "Full") {
		std::printf("BUG asset-7: expected the render mesh alone, got %zu parts\n", proxied->parts.size());
		return rev::kBug;
	}

	// Purpose is inherited, and a prim below may state its own.
	const std::string grid = asset::GridAttributes();
	const auto guided = asset::Import("asset_guided.usda", Model("guide", "def Xform \"Guides\"\n{\n    uniform token purpose = \"guide\"\n"
		"def Mesh \"Inherits\"\n{\n" + grid + "}\ndef Mesh \"Kept\"\n{\n    uniform token purpose = \"render\"\n" + grid + "}\n}\n"));
	if (!rev::Control(guided && !guided->parts.empty(), "a render mesh with guides imports")) return rev::kBroken;
	if (guided->parts.size() != 2u || guided->parts[0].name != "Full" || guided->parts[1].name != "Kept") {
		std::printf("BUG asset-7: expected the two render meshes and no guide, got %zu parts\n", guided->parts.size());
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main()
{
	return rev::Main("asset_usd_proxy", Run);
}
