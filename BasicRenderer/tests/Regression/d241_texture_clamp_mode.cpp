// A NIF's texture clamp mode reaches its material: read from BRNifly's metadata, kept by the payload cache, and made a sampler.
// BRNifly is a separate program: this executable, started again with --stdio-json, stands in for it and returns the "NIF"'s text as
// USD. The value BRNifly itself reads from a NIF is not covered here.
#include "rev_test_support.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>
#include <BasicRenderer/Assets/Import/NifLoader.h>
#include <BasicRenderer/Assets/Material.h>
#include <BasicRenderer/Assets/Texture.h>

#include <nlohmann/json.hpp>

#include <iostream>
#include <string_view>

namespace {
namespace fs = std::filesystem;
using nlohmann::json;

int Serve()
{
	std::string line;
	while (std::getline(std::cin, line)) {
		const json request = json::parse(line);
		const std::string command = request.value("command", "");
		if (command == "shutdown") break;
		json response{ { "status", "ok" } };
		if (command == "describe-services") {
			response["services"] = json::array({ "nif.convert.usd" });
			response["supportedGames"] = json::array();
			response["diagnostics"] = json::array();
		}
		else if (command == "convert-usd") {
			std::ifstream in(request.value("path", ""), std::ios::binary);
			response["contentHash"] = std::to_string(std::hash<std::string>{}(request.value("path", "")));
			response["rootLayerText"] = std::string{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
			response["dependencies"] = json::array();
			response["textureSearchRoots"] = json::array();
			response["diagnostics"] = json::array();
			response["timings"] = json::object();
		}
		std::cout << response.dump() << std::endl;
	}
	return 0;
}

// The grid under a material, its metadata as BRNifly writes it.
std::string Grid(const std::string& shader)
{
	std::string text = rev::UsdGrid(1.0f);
	const std::string head = "def Mesh \"Grid\"\n{\n";
	const auto at = text.find(head);
	if (at == std::string::npos) return {};
	return text.replace(at, head.size(),
		"def Mesh \"Grid\" (\n    prepend apiSchemas = [\"MaterialBindingAPI\"]\n    customData = {\n        dictionary brnifly = {\n"
		"            string shader = " + json(shader).dump() + "\n        }\n    }\n)\n{\n"
		"    rel material:binding = </Grid/Surface>\n"
		"    def Material \"Surface\"\n    {\n        token outputs:surface.connect = </Grid/Surface/Preview.outputs:surface>\n"
		"        def Shader \"Preview\"\n        {\n            uniform token info:id = \"UsdPreviewSurface\"\n"
		"            token outputs:surface\n        }\n    }\n");
}

// The clamp mode of the material the payload cache gives back, or -1.
int ImportedMode(const fs::path& root, const std::string& name, const std::string& shader)
{
	const fs::path file = root / (name + ".nif");
	std::ofstream(file, std::ios::binary) << Grid(shader);
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false; // as SARP's preprocessor
	settings.sourceVersion = "clamp:1";
	const std::string gamePath = "meshes\\clamp\\" + name + ".nif";
	const auto imported = NifLoader::PreprocessNifWithCacheKey(file.string(), gamePath, settings);
	if (!imported.success) {
		std::printf("import of %s: %s\n", name.c_str(), imported.failureReason.c_str());
		return -1;
	}
	const auto cached = NifLoader::TryLoadCachedImportedAsset(gamePath, settings);
	if (!cached || cached->meshes.empty() || !cached->meshes[0] || !cached->meshes[0]->material) return -1;
	return cached->meshes[0]->material->ToCacheDescription().textureClampMode;
}

int Run(const fs::path& root)
{
	const auto mode = [&](const char* name, const char* shader) { return ImportedMode(root, name, shader); };
	const int unsaid = mode("unsaid", R"({"shaderFlags2":17,"lightingShader":{"alpha":1.0}})");
	if (!rev::Control(unsaid == 3, "a shader that names no mode wraps")) return rev::kBroken;
	int result = rev::kPass;
	const auto expect = [&](int got, int wanted, const char* what) {
		if (got == wanted) return;
		std::printf("BUG %s: expected clamp mode %d, got %d\n", what, wanted, got);
		result = rev::kBug;
	};
	expect(mode("clamped", R"({"shaderFlags2":17,"lightingShader":{"textureClampMode":0}})"), 0, "a lighting shader that clamps");
	expect(mode("clamped_u", R"({"shaderFlags2":17,"lightingShader":{"textureClampMode":1}})"), 1, "a lighting shader that clamps u");
	expect(mode("effect", R"({"shaderFlags2":17,"effectShader":{"textureClampMode":2}})"), 2, "an effect shader that clamps v");
	expect(mode("damaged", R"({"shaderFlags2":17,"lightingShader":{"textureClampMode":77}})"), 3, "a mode that does not exist");

	if (TextureClampModeSampler(3)) std::printf("BUG two wrapped axes are not the default sampler\n"), result = rev::kBug;
	const auto clampU = TextureClampModeSampler(1);
	if (!clampU || clampU->GetDesc().addressU != rhi::AddressMode::Clamp || clampU->GetDesc().addressV != rhi::AddressMode::Wrap ||
		clampU != TextureClampModeSampler(1)) {
		std::printf("BUG mode 1 is one sampler that clamps u and wraps v\n");
		result = rev::kBug;
	}
	return result;
}
}

int main(int argc, char** argv)
{
	if (argc > 1 && std::string_view(argv[1]) == "--stdio-json") return Serve();
	char* self = nullptr;
	if (_get_pgmptr(&self) != 0 || !self) return rev::kBroken;
	_putenv_s("BRNIFLY_EXE", self);
	return rev::Main("texture_clamp_mode", Run);
}
