#pragma once

#include <functional>
#include <memory>
#include <string>
#include <string_view>

#include <BasicRenderer/Assets/ClusterLODTypes.h>
#include <BasicRenderer/Assets/MaterialDescription.h>
#include <BasicRenderer/Assets/TexturePipeline.h>

namespace br::import
{
	// The texture a material names, or null when there is none.
	using OpenCutOutTexture = std::function<std::shared_ptr<const br::textures::TextureSource>(const std::string& path)>;

	// What the material lets through, for voxels that a host makes itself of meshes that have it: the slots of a merge hierarchy
	// (org::clod::ClusterLODMergeSettings::slotCoverage), with the mask and the lookup that an import gives the meshes' own voxels. Without
	// a sampler for a material that is not alpha tested or whose texture has no texel to discard. `user` names the material in the log.
	[[nodiscard]] org::clod::VoxelCoverageMaterial DescribeVoxelCutOut(const MaterialDescription& material, const OpenCutOutTexture& openTexture,
		std::string_view user);
}
