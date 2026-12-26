// A USD scene that references assets from other folders: each asset's materials read the textures beside the asset's own layer, as USD
// resolves a relative asset path (against the layer that authored it), also when the scene's folder has a file of the same relative name.
// The same for the texture paths the headless converter stores (USDMaterialCache::ExtractMaterialDescription) and inside a usdz package.
//
// Exit codes: 0 pass, 1 the bug is there, 2 the setup or a control is broken. CPU only: the textures are requested, never loaded.

#include "rev_test_support.h"

#include "Assets/Import/USD/USDImportState.h"
#include "Assets/Import/USD/USDMaterialNetwork.h"
#include "Assets/Import/USD/USDMaterialShaders.h"

#include <BasicRenderer/Assets/Import/USDMaterialCache.h>
#include <BasicRenderer/Assets/TexturePipeline.h>

#include <pxr/usd/sdf/zipFile.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/material.h>

#include <array>
#include <optional>

namespace {
namespace fs = std::filesystem;

// The header of an 8-bit RGB PNG. No pixels: only headers are read here.
void WritePngHeader(const fs::path& path)
{
	constexpr std::array<unsigned char, 33> kPng{ 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 4, 0, 0, 0, 4, 8, 2,
		0, 0, 0, 0, 0, 0, 0 };
	fs::create_directories(path.parent_path());
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out.write(reinterpret_cast<const char*>(kPng.data()), static_cast<std::streamsize>(kPng.size()));
}

// A prim with one UsdPreviewSurface material whose diffuse colour reads `file`.
std::string Asset(const std::string& name, const std::string& file)
{
	const std::string material = "/" + name + "/M";
	return "def Xform \"" + name + "\"\n{\n    def Material \"M\"\n    {\n"
		"        token outputs:surface.connect = <" + material + "/S.outputs:surface>\n"
		"        def Shader \"S\"\n        {\n            uniform token info:id = \"UsdPreviewSurface\"\n"
		"            color3f inputs:diffuseColor.connect = <" + material + "/T.outputs:rgb>\n            token outputs:surface\n        }\n"
		"        def Shader \"T\"\n        {\n            uniform token info:id = \"UsdUVTexture\"\n"
		"            asset inputs:file = @" + file + "@\n            float3 outputs:rgb\n        }\n    }\n}\n";
}

void WriteLayer(const fs::path& path, const std::string& defaultPrim, const std::string& body)
{
	fs::create_directories(path.parent_path());
	std::ofstream(path, std::ios::trunc) << "#usda 1.0\n(\n    defaultPrim = \"" << defaultPrim << "\"\n)\n\n" << body;
}

// The file the material's only texture is loaded from; empty when it loads none.
std::string TextureOf(const pxr::UsdStageRefPtr& stage, const char* material)
{
	std::string why;
	std::optional<MaterialGraphSource> source = USDLoader::ReadMaterialNetwork(pxr::UsdShadeMaterial(stage->GetPrimAtPath(pxr::SdfPath(material))), &why);
	if (!source) throw std::runtime_error(std::string(material) + " does not read as a network: " + why);
	USDLoader::LoadMaterialGraphSourceTextures(*source, stage, true);
	if (source->textures.empty()) return {};
	const auto& texture = source->textures.begin()->second;
	return texture && texture->PipelineRequest() ? texture->PipelineRequest()->source.identity : std::string();
}

// The scene and its referenced chair in one package, each layer with its own textures/color.png.
bool WritePackage(const fs::path& root, const fs::path& package)
{
	WriteLayer(root / "package.usda", "Room", Asset("Room", "./textures/color.png") +
		"def \"Chair\" (\n    references = @./chair/chair.usda@\n)\n{\n}\n");
	pxr::SdfZipFileWriter writer = pxr::SdfZipFileWriter::CreateNew(package.generic_string());
	for (const char* file : { "package.usda", "textures/color.png", "chair/chair.usda", "chair/textures/color.png" }) {
		if (writer.AddFile((root / file).generic_string(), file).empty()) return false;
	}
	return writer.Save();
}

bool SameFile(const std::string& file, const fs::path& expected)
{
	std::error_code ec;
	return !file.empty() && fs::equivalent(fs::path(file), expected, ec) && !ec;
}

int Run(const fs::path& root)
{
	WritePngHeader(root / "textures" / "color.png");
	WritePngHeader(root / "chair" / "textures" / "color.png");
	WritePngHeader(root / "table" / "textures" / "wood.png");
	WriteLayer(root / "chair" / "chair.usda", "Chair", Asset("Chair", "./textures/color.png"));
	WriteLayer(root / "table" / "table.usda", "Table", Asset("Table", "./textures/wood.png"));
	WriteLayer(root / "scene.usda", "Room", Asset("Room", "./textures/color.png") +
		"def \"Chair\" (\n    references = @./chair/chair.usda@\n)\n{\n}\ndef \"Table\" (\n    references = @./table/table.usda@\n)\n{\n}\n");

	const pxr::UsdStageRefPtr stage = pxr::UsdStage::Open((root / "scene.usda").generic_string());
	if (!rev::Control(static_cast<bool>(stage), "the scene opens")) return rev::kBroken;
	// As LoadImportedAssetFromStage sets it for a file: the scene's folder.
	USDLoader::loadingCache.Clear();
	USDLoader::loadingCache.textureSearchRoots = { root.string() };

	const std::string room = TextureOf(stage, "/Room/M");
	const std::string chair = TextureOf(stage, "/Chair/M");
	const std::string table = TextureOf(stage, "/Table/M");
	const std::string stored = USDMaterialCache::ExtractMaterialDescription(pxr::UsdShadeMaterial(stage->GetPrimAtPath(pxr::SdfPath("/Chair/M")))).baseColor.sourcePath;
	const pxr::UsdStageRefPtr packaged = WritePackage(root, root / "room.usdz") ? pxr::UsdStage::Open((root / "room.usdz").generic_string()) : pxr::UsdStageRefPtr();
	if (!rev::Control(static_cast<bool>(packaged), "the package opens")) return rev::kBroken;
	const std::string packagedRoom = TextureOf(packaged, "/Room/M");
	const std::string packagedChair = TextureOf(packaged, "/Chair/M");
	USDLoader::loadingCache.Clear();
	if (!rev::Control(SameFile(room, root / "textures" / "color.png"), "a texture named by the scene's own layer is the one beside it")) return rev::kBroken;

	int result = rev::kPass;
	const auto expect = [&](const char* what, const std::string& got, const fs::path& expected) {
		if (SameFile(got, expected)) return;
		std::printf("BUG material-1: %s: expected %s, got %s\n", what, expected.generic_string().c_str(), got.empty() ? "no texture" : got.c_str());
		result = rev::kBug;
	};
	expect("a referenced asset whose texture's relative name the scene's folder has too", chair, root / "chair" / "textures" / "color.png");
	expect("a referenced asset with a texture of its own", table, root / "table" / "textures" / "wood.png");
	expect("the texture path stored for the referenced asset", stored, root / "chair" / "textures" / "color.png");
	const auto expectPackaged = [&](const char* what, const std::string& got, const char* inner) {
		if (got.ends_with(std::string("room.usdz[") + inner + "]")) return;
		std::printf("BUG material-1: %s: expected room.usdz[%s], got %s\n", what, inner, got.empty() ? "no texture" : got.c_str());
		result = rev::kBug;
	};
	expectPackaged("a texture of the package's own layer", packagedRoom, "textures/color.png");
	expectPackaged("a texture of an asset inside the package", packagedChair, "chair/textures/color.png");
	return result;
}
}

int main() { return rev::Main("material_usd_textures", Run); }
