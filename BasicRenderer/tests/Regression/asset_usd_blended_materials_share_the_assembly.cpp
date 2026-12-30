// A USD asset with opaque and blended materials is one mesh with a material slot for each (plan 9R): one draw record, in the draw lists of
// the transparent phase alone, whose clusters the culling walk routes by their own materials.

#include "asset_usd_support.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Pipeline/MeshDrawWorkload.h>

namespace {
namespace fs = std::filesystem;
using org::clod::CLOD_ROUTE_LATE_MASK;

std::string PreviewMaterial(const char* name, const char* opacity)
{
	const std::string path = std::string("/Root/") + name;
	return std::string("def Material \"") + name + "\"\n{\n    token outputs:surface.connect = <" + path + "/Surface.outputs:surface>\n"
		"    def Shader \"Surface\"\n    {\n        uniform token info:id = \"UsdPreviewSurface\"\n        float inputs:opacity = " + opacity +
		"\n        token outputs:surface\n    }\n}\n";
}

std::string Bind(const char* material) { return std::string("    rel material:binding = </Root/") + material + ">\n"; }

std::string Subset(const char* name, int firstFace, const char* material)
{
	std::string text = std::string("    def GeomSubset \"") + name + "\" (\n        prepend apiSchemas = [\"MaterialBindingAPI\"]\n    )\n    {\n"
		"        uniform token elementType = \"face\"\n        uniform token familyName = \"materialBind\"\n        int[] indices = [";
	for (int i = 0; i < 8; ++i) text += (i ? ", " : "") + std::to_string(firstFace + i);
	return text + "]\n    " + Bind(material) + "    }\n";
}

// A mesh of wood, and one with half of its faces in each of two materials.
std::string Model(const char* secondMaterial)
{
	const std::string open = " (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n)\n{\n", grid = asset::GridAttributes();
	return std::string(asset::kUsdHeader) + "def Xform \"Root\"\n{\n" + PreviewMaterial("Wood", "1") + PreviewMaterial("Paint", "1") +
		PreviewMaterial("Glass", "0.4") + "def Mesh \"Plain\"" + open + Bind("Wood") + grid + "}\n" + "def Mesh \"Mixed\"" + open + grid +
		Subset("A", 0, "Wood") + Subset("B", 8, secondMaterial) + "}\n}\n";
}

std::shared_ptr<Mesh> ImportAssembly(const char* name, const std::string& text, std::size_t& meshes)
{
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false;
	USDLoader::InMemoryStageOptions options;
	options.sourceIdentifier = name;
	options.layerIdentifierHint = name;
	options.allowWholeAssetAssembly = true;
	options.requireWholeAssetAssembly = true;
	const auto payload = USDLoader::LoadImportedAssetFromUsdBytes(text, options, settings);
	meshes = payload ? payload->meshes.size() : 0u;
	return meshes ? payload->meshes[0] : nullptr;
}

struct Drawn
{
	std::size_t slots = 0, late = 0, opaqueLists = 0, transparentLists = 0;
	bool operator==(const Drawn&) const = default;
};

Drawn Count(const Mesh& mesh)
{
	Drawn drawn;
	ForEachDrawnMaterial(mesh, *mesh.material, [&](const Material& material) {
		++drawn.slots;
		drawn.late += (MaterialRoutes(mesh, material) & CLOD_ROUTE_LATE_MASK) != 0u ? 1u : 0u;
	});
	ForEachMeshDrawWorkload(mesh, [&](const DrawWorkloadKey& key) {
		drawn.opaqueLists += key.clodOnly && key.renderPhase == Engine::Primary::GBufferPass ? 1u : 0u;
		drawn.transparentLists += key.clodOnly && key.renderPhase == Engine::Primary::CLodTransparentPass ? 1u : 0u;
	});
	return drawn;
}

int Expect(const char* what, const char* name, const char* secondMaterial, const Drawn& expected)
{
	// Built, then read back from its cache entry.
	for (const char* from : { "built", "cached" }) {
		std::size_t meshes = 0;
		const auto mesh = ImportAssembly(name, Model(secondMaterial), meshes);
		if (!rev::Control(mesh != nullptr, "the asset imports as an assembly")) return rev::kBroken;
		const Drawn drawn = Count(*mesh);
		if (meshes != 1u || !(drawn == expected)) {
			std::printf("BUG asset-9: %s (%s): expected 1 mesh with %zu slots, %zu late, in %zu opaque and %zu transparent lists; got %zu meshes, %zu, %zu, %zu, %zu\n",
				what, from, expected.slots, expected.late, expected.opaqueLists, expected.transparentLists, meshes, drawn.slots, drawn.late,
				drawn.opaqueLists, drawn.transparentLists);
			return rev::kBug;
		}
	}
	return rev::kPass;
}

int Run(const fs::path&)
{
	// Slots: Plain's wood, then Mixed's; its blended half is a part of its own with a slot after those of the others.
	if (const int result = Expect("opaque only", "asset_routes_opaque.usda", "Paint", { .slots = 3u, .late = 0u, .opaqueLists = 1u, .transparentLists = 0u })) return result;
	return Expect("opaque and blended", "asset_routes_blended.usda", "Glass", { .slots = 2u, .late = 1u, .opaqueLists = 0u, .transparentLists = 1u });
}
}

int main()
{
	return rev::Main("asset_usd_blended", Run);
}
