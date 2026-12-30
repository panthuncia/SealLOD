#pragma once

#include <memory>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include <DirectXMath.h>

#include <ORGClusterLOD/CLodSourceTypes.h>

#include "BasicRenderer/Scene/Animation/DynamicWindMetadata.h"

// A skeleton artifact's identity and the reference a cached CLod assembly keeps to it are CLod's types
// (ORGClusterLOD/CLodSourceTypes.h), which the CLod cache stores as they are.
using SkeletonArtifactId = org::clod::SkeletonReferenceId;
using SkeletonArtifactReference = org::clod::SkeletonReference;

struct PackedSkeletonTransform
{
	DirectX::XMFLOAT3 position{};
	DirectX::XMFLOAT4 rotation{ 0.0f, 0.0f, 0.0f, 1.0f };
	DirectX::XMFLOAT3 scale{ 1.0f, 1.0f, 1.0f };
};

struct SkeletonWindBoneInvariant
{
	DirectX::XMFLOAT3 bindOrigin{};
	std::uint32_t flags = 0;
	DirectX::XMFLOAT3 branchAxis{ 0.0f, 0.0f, 1.0f };
	float normalizedChainPosition = 0.0f;
	DirectX::XMFLOAT3 branchTangent{ 1.0f, 0.0f, 0.0f };
	std::uint32_t phaseSeed = 0;
};

struct SkeletonLodVariant
{
	std::uint32_t level = 0;
	std::uint32_t targetBoneCount = 0;
	std::uint32_t animatedBoneCount = 0;
	float normalizedQuality = 1.0f;
	float collapseError = 0.0f;
	std::array<std::uint32_t, 4> semanticBoneCounts{};
	std::vector<std::int32_t> parentIndices;
	std::vector<std::uint32_t> evaluationOrder;
	std::vector<DirectX::XMFLOAT4X4> restLocalMatrices;
	std::vector<DirectX::XMFLOAT4X4> inverseBindMatrices;
	std::vector<DirectX::XMFLOAT4X4> bindGlobalMatrices;
	std::vector<std::uint32_t> windSimulationGroupIndices;
	std::vector<SkeletonWindBoneInvariant> windBoneInvariants;
	std::vector<DynamicWindBoneData> windBones;
	std::vector<float> windResponseScales;
	std::vector<std::uint32_t> baseToLodBone;
	std::vector<std::uint32_t> lodToBaseBone;
};

// One joint's keys, in its parent's space: a time in seconds and a transform each. A single key holds for the whole animation.
struct SkeletonAnimationTrack
{
	std::uint32_t joint = 0;
	std::vector<float> times;
	std::vector<PackedSkeletonTransform> keys;
};

// An animation of a skeleton's joints. Joints without a track keep their rest transform; every track loops at the duration.
struct SkeletonAnimationData
{
	std::string name;
	float duration = 0.0f;
	std::vector<SkeletonAnimationTrack> tracks;
};

struct SkeletonArtifactData
{
	std::vector<std::string> jointNames;
	std::vector<std::int32_t> parentIndices;
	std::vector<std::uint32_t> evaluationOrder;
	std::vector<std::uint32_t> rootIndices;
	std::vector<PackedSkeletonTransform> restLocalTransforms;
	std::vector<DirectX::XMFLOAT4X4> inverseBindMatrices;
	std::vector<DirectX::XMFLOAT4X4> bindGlobalMatrices;
	std::vector<std::uint32_t> windSimulationGroupIndices;
	std::vector<SkeletonWindBoneInvariant> windBoneInvariants;
	std::string windProfileIdentity;
	DynamicWindMetadata dynamicWindMetadata;
	std::vector<SkeletonLodVariant> lodVariants;
	SkeletonAnimationData animation;
	std::uint32_t maximumHierarchyDepth = 0;
	std::uint32_t validationFlags = 0;
};

inline constexpr std::uint32_t SKELETON_ARTIFACT_SCHEMA_VERSION = 5; // 5: the source's animation
static_assert(SKELETON_ARTIFACT_SCHEMA_VERSION <= 99u,
	"The fixed-width skeleton artifact magic supports two decimal schema digits.");
inline constexpr std::array<char, 8> SKELETON_ARTIFACT_MAGIC{
	'B', 'R', 'S', 'K', 'E', 'L',
	static_cast<char>('0' + (SKELETON_ARTIFACT_SCHEMA_VERSION / 10u)),
	static_cast<char>('0' + (SKELETON_ARTIFACT_SCHEMA_VERSION % 10u))
};
inline constexpr std::uint32_t SKELETON_ARTIFACT_VALID_FINITE = 1u << 0u;
inline constexpr std::uint32_t SKELETON_ARTIFACT_VALID_HIERARCHY = 1u << 1u;
inline constexpr std::uint32_t SKELETON_ARTIFACT_VALID_WIND = 1u << 2u;

namespace SkeletonArtifactCache {

// Reads a stored skeleton from the cache. Null, with the reason in error, when it is missing or damaged.
std::shared_ptr<const SkeletonArtifactData> Load(const SkeletonArtifactReference& reference, std::string* error = nullptr);

}
