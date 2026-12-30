#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <BasicRenderer/Assets/ClusterLODTypes.h>
#include <BasicRenderer/Assets/TexturePipeline.h>

// Which texels of an alpha tested material's texture are drawn, for the voxel builder: a ray goes through the texels that the test
// discards, so they give a voxel neither coverage nor texture coordinates.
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

	// The first mip's texels whose alpha is at least `reference` (AlphaCoverageReference, Assets/Texture.h). Null, and logged, when the
	// texture cannot be decoded. Recent masks are kept, as many meshes share a texture. Any thread.
	[[nodiscard]] std::shared_ptr<const AlphaCoverageMask> LoadAlphaCoverageMask(const br::textures::TextureSource& texture, std::uint8_t reference);

	// How a mesh reads its mask.
	struct AlphaCoverage
	{
		std::shared_ptr<const AlphaCoverageMask> mask;
		std::array<float, 2> uvScale{ 1.0f, 1.0f };
		std::array<float, 2> uvOffset{ 0.0f, 0.0f };
		std::uint8_t textureClampMode = 3; // MaterialDescription's

		// Whether it takes anything from the mesh.
		[[nodiscard]] bool CutsOut() const { return mask && !mask->allDrawn; }
		[[nodiscard]] bool Drawn(float u, float v) const;
		// What a CLod entry built with it is named by, besides the mesh. Only for one that CutsOut().
		[[nodiscard]] std::string CacheIdentitySuffix() const;
		// Holds the mask. Any thread may call it.
		[[nodiscard]] org::clod::VoxelCoverageMaterialSampler MakeSampler() const;
	};
}
