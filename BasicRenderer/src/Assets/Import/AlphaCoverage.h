#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <BasicRenderer/Assets/ClusterLODTypes.h>
#include <BasicRenderer/Assets/Import/VoxelCutOut.h>
#include <BasicRenderer/Assets/MaterialDescription.h>
#include <BasicRenderer/Assets/TexturePipeline.h>

// What an alpha tested material cuts out of its triangles, for the voxel builder: a ray goes through the texels that the test
// discards, so they give a voxel neither coverage nor texture coordinates. Every import says what its material tests as a CutOutTexture,
// and everything from there on is here.
namespace br::import
{
	struct AlphaCoverageMask
	{
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		std::vector<std::uint64_t> drawn; // a bit per texel, row by row
		std::uint64_t contentHash = 0;    // of the size and the bits
		bool allDrawn = true;
	};

	// The first mip's texels whose alpha, or other channel, is at least `reference` (AlphaCoverageReference, Assets/Texture.h), or at most
	// it when `drawnBelow`. A colour channel is compared as the texture stores it: without decoding sRGB. Null, and logged, when the
	// texture cannot be decoded. Recent masks are kept, as many meshes share a texture. Any thread.
	[[nodiscard]] std::shared_ptr<const AlphaCoverageMask> LoadAlphaCoverageMask(const br::textures::TextureSource& texture, std::uint8_t reference,
		std::uint8_t channel = 3u, bool drawnBelow = false);

	// The same of the alpha of an image that the caller decodes, named by its content. No pixels: null.
	struct AlphaCoverageImage
	{
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		std::vector<std::uint8_t> rgba; // four bytes a texel, row by row
	};
	[[nodiscard]] std::shared_ptr<const AlphaCoverageMask> LoadAlphaCoverageMask(const std::string& image, std::uint8_t reference,
		const std::function<AlphaCoverageImage()>& decode);

	// How a mesh reads its mask: at (u uvScale[0] + v uvSkew[0] + uvOffset[0], v uvScale[1] + u uvSkew[1] + uvOffset[1]).
	struct AlphaCoverage
	{
		std::shared_ptr<const AlphaCoverageMask> mask;
		std::array<float, 2> uvScale{ 1.0f, 1.0f };
		std::array<float, 2> uvOffset{ 0.0f, 0.0f };
		std::uint8_t textureClampMode = 3; // MaterialDescription's
		// The further modes, with textureClampMode's bits: a wrapping axis that mirrors, and a clamping one with nothing but the border's
		// colour outside the texture.
		std::uint8_t mirror = 0;
		std::uint8_t border = 0;
		bool borderDrawn = false;
		std::array<float, 2> uvSkew{ 0.0f, 0.0f };
		std::uint32_t uvSet = 0; // the mesh's
		bool voxelsKeepUvSet = false; // the material reads no other set

		// Whether it takes anything from the mesh.
		[[nodiscard]] bool CutsOut() const { return mask && !mask->allDrawn; }
		[[nodiscard]] bool Drawn(float u, float v) const;
		// What a CLod entry built with it is named by, besides the mesh. Only for one that CutsOut().
		[[nodiscard]] std::string CacheIdentitySuffix() const;
		// What the voxel builder takes, holding the mask; null when it takes nothing from the mesh.
		[[nodiscard]] std::shared_ptr<const org::clod::VoxelCoverageMaterial> Material() const;
	};

	// Whether an entry built with the settings can have voxels at all, so that what its material cuts out belongs in its name.
	[[nodiscard]] bool MayMakeVoxels(const org::clod::ClusterLODBuilderSettings& settings, bool doubleSided);

	// What an alpha tested material tests.
	struct CutOutTexture
	{
		std::shared_ptr<const br::textures::TextureSource> texture;
		std::uint8_t reference = 0; // LoadAlphaCoverageMask's, as the next two
		std::uint8_t channel = 3;
		bool drawnBelow = false;
		AlphaCoverage lookup; // without the mask

		[[nodiscard]] AlphaCoverage Load() const;
	};

	// What a description's material tests: its base colour texture's alpha, times its factors. Nothing for one that is not alpha tested.
	// `user` names the material in the log when its texture is not found.
	[[nodiscard]] std::optional<CutOutTexture> DescriptionCutOut(const MaterialDescription& material, const OpenCutOutTexture& openTexture,
		std::string_view user);
}
