// matcore-3. Property: a material's texture slot reads the channel it states, whichever other slots read the same image. The importer
// loads one asset per use (an occlusion map keeps its red channel only), so each slot must reach its own asset.
// Expected value: thicknessFactor 0.4 times the image's green 0.5 = 0.2 (KHR_materials_volume), with and without an occlusionTexture of
// the same image (glTF: occlusion reads red, thickness green, "so that the textures can be packed").
// The texel fixture gives what the bound asset's format keeps: red alone for an unpacked scalar (TextureProcessingManager.cpp, BC4 / R8).
// Exit codes: 0 pass, 1 the bug is there, 2 the setup or a control is broken. CPU only.
#include "rev_test_support.h"

#include "Assets/Import/USD/USDImportState.h"
#include "Assets/Import/USD/USDMaterialNetwork.h"
#include "Assets/Import/USD/USDMaterialShaders.h"
#include "Assets/Import/GlTF/GlTFLoader.h"
#include "Integrations/Materials/MaterialDescriptionGraph.h"

#include <BasicRenderer/Assets/Material.h>
#include <BasicRenderer/Assets/Texture.h>

#include <ORGMaterials/Graph/MaterialProviders.h>
#include <ORGMaterials/Graph/MaterialReference.h>
#include <ORGMaterials/MaterialKinds.h>
#include <ORGMaterials/Slab/SlabKinds.h>
#include <ORGMaterials/Slab/SlabTables.h>

#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdShade/material.h>

#include <array>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace {
namespace fs = std::filesystem;
namespace graph = org::materials::graph;
namespace slab = org::materials::slab;

void Replace(std::string& text, const std::string& from, const std::string& to)
{
	const std::size_t at = text.find(from);
	if (at == std::string::npos) throw std::runtime_error("the grid's JSON has no " + from);
	text.replace(at, from.size(), to);
}

bool KeepsRedOnly(const TextureAsset& asset)
{
	const auto& processing = asset.Meta().processing;
	if (processing.preservePackedChannels) return false;
	switch (processing.semantic) {
	case TextureSemantic::Height:
	case TextureSemantic::AO:
	case TextureSemantic::Opacity:
	case TextureSemantic::Metallic:
	case TextureSemantic::Roughness:
	case TextureSemantic::OpenPBRScalar: return true;
	default: return false;
	}
}

double Thickness(const fs::path& path, bool occlusion)
{
	std::string json = rev::GridGltfJson(path.stem().string() + ".bin", "[0.5,0.5,0.5,1]");
	Replace(json, "\"metallicFactor\":0}}]", std::string("\"metallicFactor\":0},") + (occlusion ? "\"occlusionTexture\":{\"index\":0}," : "") +
		"\"extensions\":{\"KHR_materials_transmission\":{\"transmissionFactor\":1},\"KHR_materials_volume\":{\"thicknessFactor\":0.4,"
		"\"attenuationDistance\":1,\"attenuationColor\":[0.5,0.8,0.9],\"thicknessTexture\":{\"index\":0}}}}]");
	Replace(json, "\"scene\":0,", "\"scene\":0,\"textures\":[{\"source\":0}],\"images\":[{\"uri\":\"packed.png\"}],");
	std::ofstream(path, std::ios::trunc) << json;
	rev::WriteGridBuffer(path.parent_path() / (path.stem().string() + ".bin"), false);
	// The header of an 8-bit RGB PNG. No pixels: only headers are read here.
	constexpr std::array<unsigned char, 33> kPng{ 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 4, 0, 0, 0, 4, 8, 2,
		0, 0, 0, 0, 0, 0, 0 };
	std::ofstream(path.parent_path() / "packed.png", std::ios::binary | std::ios::trunc)
		.write(reinterpret_cast<const char*>(kPng.data()), static_cast<std::streamsize>(kPng.size()));

	const std::vector<MaterialGraphSource> sources = GlTFLoader::MaterialGraphSourcesOfFile(path.string());
	if (sources.size() != 1u) throw std::runtime_error("one material expected");
	const br::materials::MaterialDescriptionGraph built = br::materials::BuildMaterialGraphSourceGraph(sources[0]);
	if (!built.error.empty()) throw std::runtime_error("the material does not build: " + built.error);
	graph::ProviderRegistry providers;
	graph::RegisterHostProviders(providers);
	const graph::LinkResult link = graph::Link(built.graph, providers);
	graph::ReferenceInputs inputs;
	bool missing = false;
	inputs.texels = [&](const graph::TextureQuery& q) -> std::optional<std::array<double, 4>> {
		if (q.file.empty()) return std::array<double, 4>{ 1.0, 1.0, 1.0, 1.0 }; // an absent texture
		const auto bound = built.textures.find(q.file);
		if (bound == built.textures.end() || !bound->second) {
			missing = true;
			return std::nullopt;
		}
		if (KeepsRedOnly(*bound->second)) return std::array<double, 4>{ 0.9, 0.0, 0.0, 1.0 };
		return std::array<double, 4>{ 0.9, 0.5, 0.7, 1.0 };
	};
	graph::MaterialReference reference(built.graph, link, inputs, &slab::BakedSlabTables());
	const graph::ReferenceMaterial material = reference.EvaluateMaterial();
	if (material.proxy || missing) throw std::runtime_error("the material does not evaluate, or binds no texture");
	for (const auto& closure : material.closures) {
		for (const slab::SurfaceExtension& extension : closure.extensions) {
			if (extension.kind == slab::SpecularTransmissionExtension().Id()) return slab::ScaledInterior(extension).thickness;
		}
	}
	throw std::runtime_error("the material does not transmit");
}

void WritePng(const fs::path& path)
{
	constexpr std::array<unsigned char, 33> kPng{ 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R', 0, 0, 0, 4, 0, 0, 0, 4, 8, 2,
		0, 0, 0, 0, 0, 0, 0 };
	std::ofstream(path, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(kPng.data()), static_cast<std::streamsize>(kPng.size()));
}

struct Read {
	double albedo = 0.0, roughness = 0.0;
};

// An OpenPBR network whose base colour reads one image as sRGB and whose roughness reads one as data; every stored texel is 0.6. An
// asset loaded as sRGB gives the program's data reads the value its view has decoded.
Read UsdRead(const fs::path& root, const std::string& colourFile, const std::string& dataFile, bool dataFirst)
{
	fs::create_directories(root);
	WritePng(root / colourFile);
	WritePng(root / dataFile);
	const std::string colour = "        color3f inputs:base_color.connect = </M/I.outputs:out>\n", data = "        float inputs:specular_roughness.connect = </M/J.outputs:out>\n";
	std::ofstream(root / "m.usda", std::ios::trunc)
		<< "#usda 1.0\n\ndef Material \"M\"\n{\n    token outputs:mtlx:surface.connect = </M/S.outputs:surface>\n"
		<< "    def Shader \"S\"\n    {\n        uniform token info:id = \"ND_open_pbr_surface_surfaceshader\"\n        float inputs:base_weight = 1\n"
		<< (dataFirst ? data + colour : colour + data) << "        token outputs:surface\n    }\n"
		<< "    def Shader \"I\"\n    {\n        uniform token info:id = \"ND_image_color3\"\n        asset inputs:file = @./" << colourFile
		<< "@ (\n            colorSpace = \"srgb_texture\"\n        )\n        color3f outputs:out\n    }\n"
		<< "    def Shader \"J\"\n    {\n        uniform token info:id = \"ND_image_float\"\n        asset inputs:file = @./" << dataFile
		<< "@\n        float outputs:out\n    }\n}\n";
	const pxr::UsdStageRefPtr stage = pxr::UsdStage::Open((root / "m.usda").generic_string());
	if (!stage) throw std::runtime_error("the scene does not open");
	USDLoader::loadingCache.Clear();
	USDLoader::loadingCache.textureSearchRoots = { root.string() };
	std::string why;
	std::optional<MaterialGraphSource> source = USDLoader::ReadMaterialNetwork(pxr::UsdShadeMaterial(stage->GetPrimAtPath(pxr::SdfPath("/M"))), &why);
	if (!source || source->kind != MaterialGraphSourceKind::Network) throw std::runtime_error("the material does not read as a network: " + why);
	source->row = std::make_shared<const MaterialDescription>();
	USDLoader::LoadMaterialGraphSourceTextures(*source, stage, true);
	USDLoader::loadingCache.Clear();
	const br::materials::MaterialDescriptionGraph built = br::materials::BuildMaterialGraphSourceGraph(*source);
	if (!built.error.empty()) throw std::runtime_error("the network does not build: " + built.error);
	graph::ProviderRegistry providers;
	graph::RegisterHostProviders(providers);
	const graph::LinkResult link = graph::Link(built.graph, providers);
	graph::ReferenceInputs inputs;
	bool missing = false;
	inputs.texels = [&](const graph::TextureQuery& q) -> std::optional<std::array<double, 4>> {
		const auto bound = built.textures.find(q.file);
		if (bound == built.textures.end() || !bound->second) {
			missing = true;
			return std::nullopt;
		}
		const bool decodedByView = bound->second->Meta().preferSRGB && q.colorSpace != graph::ColorSpace::SrgbRec709;
		const double texel = decodedByView ? 0.318547 : 0.6; // the sRGB decode of 0.6
		return std::array<double, 4>{ texel, texel, texel, 1.0 };
	};
	graph::MaterialReference reference(built.graph, link, inputs, &slab::BakedSlabTables());
	const graph::ReferenceMaterial material = reference.EvaluateMaterial();
	if (material.proxy || missing || material.closures.empty()) throw std::runtime_error("the network does not evaluate, or binds no texture");
	return { material.closures[0].parameters.diffuseAlbedo.x, material.closures[0].parameters.roughness };
}

// One file read both as sRGB and as data gives what two files with the same texels give.
int RunUsd(const fs::path& root)
{
	const Read apart = UsdRead(root / "apart", "colour.png", "data.png", false);
	if (!rev::Control(apart.albedo > 0.0 && apart.albedo < 0.35 && std::fabs(apart.roughness - 0.6) < 1e-3, "two files: the colour is decoded, the roughness is not")) {
		return rev::kBroken;
	}
	int result = rev::kPass;
	for (const bool dataFirst : { false, true }) {
		const Read shared = UsdRead(root / (dataFirst ? "data_first" : "colour_first"), "t.png", "t.png", dataFirst);
		if (std::fabs(shared.albedo - apart.albedo) < 1e-3 && std::fabs(shared.roughness - apart.roughness) < 1e-3) continue;
		std::printf("BUG matcore-3: one USD file read as sRGB and as data (%s first): expected albedo %g and roughness %g, got %g and %g\n",
			dataFirst ? "data" : "colour", apart.albedo, apart.roughness, shared.albedo, shared.roughness);
		result = rev::kBug;
	}
	return result;
}

int Run(const fs::path& root)
{
	org::materials::RegisterBuiltInExtensionKinds();
	if (!rev::Control(std::fabs(Thickness(root / "alone.gltf", false) - 0.2) < 1e-3, "alone, the thickness texture's green is read")) return rev::kBroken;
	if (const double shared = Thickness(root / "shared.gltf", true); std::fabs(shared - 0.2) > 1e-3) {
		std::printf("BUG matcore-3: a thicknessTexture that is also the occlusionTexture: expected 0.4 x 0.5 = 0.2, got %g\n", shared);
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main(int argc, char** argv)
{
	const bool usd = argc > 1 && std::string_view(argv[1]) == "usd";
	return rev::Main("r7_matcore_shared_image", [&](const fs::path& root) { return usd ? RunUsd(root) : Run(root); });
}
