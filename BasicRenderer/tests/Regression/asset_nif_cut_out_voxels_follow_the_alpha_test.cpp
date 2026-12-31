// The voxels of an alpha tested NIF mesh follow the test: the import opens the texture through the host, hides the texels that the
// test discards from the voxel builder, and names the cache entry by what is left. Other meshes keep their entries.

#include "asset_usd_support.h"

#include "Assets/Import/AlphaCoverage.h"

#include <BasicRenderer/Assets/Geometry/Mesh.h>

namespace {
// Four texels in a row with alpha 0, 127, 128 and 255.
br::textures::TextureSource Texture(const char* name, std::array<std::uint8_t, 4> alpha)
{
	auto data = std::make_shared<TextureSourceData>();
	data->desc.format = rhi::Format::R8G8B8A8_UNorm;
	data->desc.channels = 4;
	org::ImageDimensions dimensions{};
	dimensions.width = 4;
	dimensions.height = 1;
	dimensions.rowPitch = 16;
	dimensions.slicePitch = 16;
	data->desc.imageDimensions.push_back(dimensions);
	auto bytes = std::make_shared<std::vector<std::uint8_t>>(16u, std::uint8_t{ 0u });
	for (std::size_t x = 0; x < 4u; ++x) (*bytes)[x * 4u + 3u] = alpha[x];
	data->subresources.push_back(std::move(bytes));
	br::textures::TextureSource source;
	source.identity = name;
	source.data = br::textures::DecodedTextureSource{ std::move(data) };
	return source;
}

int CheckMask()
{
	int result = rev::kPass;
	const auto expect = [&](bool good, const char* what) {
		if (good) return;
		std::printf("BUG: %s\n", what);
		result = rev::kBug;
	};
	br::import::AlphaCoverage coverage;
	coverage.mask = br::import::LoadAlphaCoverageMask(Texture("proc:cut", { 0, 127, 128, 255 }), 128u);
	if (!rev::Control(coverage.mask != nullptr, "the texture is read")) return rev::kBroken;
	expect(coverage.CutsOut() && !coverage.Drawn(0.1f, 0.5f) && !coverage.Drawn(0.3f, 0.5f) && coverage.Drawn(0.6f, 0.5f) && coverage.Drawn(0.9f, 0.5f),
		"texels below the reference are cut out, and only those");
	expect(!coverage.Drawn(2.1f, 0.5f) && coverage.Drawn(-0.1f, 0.5f), "a wrapped texture repeats");
	coverage.textureClampMode = 0;
	expect(coverage.Drawn(2.1f, 0.5f) && !coverage.Drawn(-0.1f, 0.5f), "a clamped texture keeps its edge texel");
	coverage.textureClampMode = 3;
	const std::string plain = coverage.CacheIdentitySuffix();
	coverage.uvOffset = { 0.5f, 0.0f };
	expect(coverage.Drawn(0.1f, 0.5f) && !coverage.Drawn(0.6f, 0.5f) && coverage.CacheIdentitySuffix() != plain, "the material's offset moves the texture");
	coverage.mask = br::import::LoadAlphaCoverageMask(Texture("proc:solid", { 128, 200, 128, 255 }), 128u);
	expect(coverage.mask && !coverage.CutsOut(), "a texture that passes everywhere cuts nothing out");
	return result;
}

// The name of the entry that a mesh with this alpha property and texture gets. With `preview` it is bound to a material as the NIF
// converter writes it: a preview surface that says nothing of the alpha test.
std::string EntryName(const char* name, int alphaFlags, std::array<std::uint8_t, 4> alpha, int& opened, bool preview = false)
{
	const std::string material = "def Material \"Mat\"\n{\n    token outputs:surface.connect = </Root/Mat/Surface.outputs:surface>\n"
		"    def Shader \"Surface\"\n    {\n        uniform token info:id = \"UsdPreviewSurface\"\n        color3f inputs:diffuseColor = (1, 1, 1)\n"
		"        token outputs:surface\n    }\n}\n";
	const std::string text = std::string(asset::kUsdHeader) + "def Xform \"Root\"\n{\n" + (preview ? material : std::string()) + "def Mesh \"Leaf\" (\n" +
		(preview ? "    prepend apiSchemas = [\"MaterialBindingAPI\"]\n" : "") + "    customData = {\n"
		"        dictionary brnifly = {\n        string shader = '{\"shaderFlags1\":0,\"shaderFlags2\":0,\"lightingShader\":{\"alpha\":1.0}}'\n"
		"        string alphaProperty = '{\"flags\":" + std::to_string(alphaFlags) + ",\"threshold\":128}'\n"
		"        string textures = '[\"textures/leaf.dds\"]'\n        }\n    }\n)\n{\n" + (preview ? "    rel material:binding = </Root/Mat>\n" : "") + asset::GridAttributes() + "}\n}\n";
	br::import::ImportSettings settings{};
	settings.loadMaterialTextures = false;
	settings.openTexture = [&](std::string_view) {
		++opened;
		return std::make_shared<const br::textures::TextureSource>(Texture((std::string("proc:") + name).c_str(), alpha));
	};
	USDLoader::InMemoryStageOptions options;
	options.sourceIdentifier = name;
	options.layerIdentifierHint = std::string(name) + ".usda";
	options.allowWholeAssetAssembly = false;
	const auto payload = USDLoader::LoadImportedAssetFromUsdBytes(text, options, settings);
	if (!payload || payload->meshes.empty() || !payload->meshes.front()) return {};
	return payload->meshes.front()->GetCLodCacheSource().sourceIdentifier;
}

int Run(const std::filesystem::path&)
{
	if (const int mask = CheckMask(); mask != rev::kPass) return mask;
	int openedTested = 0, openedSolid = 0, openedOpaque = 0, openedPreview = 0;
	const std::string tested = EntryName("tested", 0x200, { 0, 0, 255, 255 }, openedTested);
	const std::string solid = EntryName("solid", 0x200, { 255, 255, 255, 255 }, openedSolid);
	const std::string opaque = EntryName("opaque", 0, { 0, 0, 255, 255 }, openedOpaque);
	const std::string preview = EntryName("preview", 0x200, { 0, 0, 255, 255 }, openedPreview, true);
	std::printf("tested '%s'\nsolid '%s'\nopaque '%s'\npreview '%s'\n", tested.c_str(), solid.c_str(), opaque.c_str(), preview.c_str());
	if (!rev::Control(!preview.empty() && !tested.empty() && !solid.empty() && !opaque.empty(), "the meshes are imported")) return rev::kBroken;
	const auto names = [](const std::string& entry) { return entry.find("#alpha_coverage=") != std::string::npos; };
	if (openedTested != 1 || openedSolid != 1 || openedOpaque != 0) {
		std::printf("BUG: the texture is opened %d, %d and %d times\n", openedTested, openedSolid, openedOpaque);
		return rev::kBug;
	}
	if (!names(tested) || names(solid) || names(opaque)) {
		std::printf("BUG: only the entry of the mesh with cut-out texels may name them\n");
		return rev::kBug;
	}
	if (openedPreview != 1 || !names(preview)) {
		std::printf("BUG: the alpha test of a shape whose material has a preview surface is not read (texture opened %d times)\n", openedPreview);
		return rev::kBug;
	}
	return rev::kPass;
}
}

int main() { return rev::Main("nif_cut_out_voxels", Run); }
