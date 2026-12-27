#pragma once

#include "Assets/Import/USD/USDImportState.h"
#include <BasicRenderer/Scene/Components.h>
#include <BasicRenderer/Scene/Animation/SkeletonArtifact.h>
#include <DirectXMath.h>
#include <optional>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/transform.h>
#include <pxr/usd/usdSkel/cache.h>
#include <pxr/usd/usdSkel/skeletonQuery.h>

namespace USDLoader {
    using namespace pxr;

static inline Components::Transform ComponentsTransformFromUsdMatrix(
		const GfMatrix4d& matrix,
		double metersPerUnit)
	{
		const GfTransform transform(matrix);
		const GfVec3d translation = transform.GetTranslation();
		const GfQuaternion rotation = transform.GetRotation().GetQuaternion();
		const GfVec3d scale = transform.GetScale();

		return Components::Transform(
			Components::Position(DirectX::XMFLOAT3(
				static_cast<float>(translation[0] * metersPerUnit),
				static_cast<float>(translation[1] * metersPerUnit),
				static_cast<float>(translation[2] * metersPerUnit))),
			Components::Rotation(DirectX::XMFLOAT4(
				static_cast<float>(rotation.GetImaginary()[0]),
				static_cast<float>(rotation.GetImaginary()[1]),
				static_cast<float>(rotation.GetImaginary()[2]),
				static_cast<float>(rotation.GetReal()))),
			Components::Scale(DirectX::XMFLOAT3(
				static_cast<float>(scale[0]),
				static_cast<float>(scale[1]),
				static_cast<float>(scale[2]))));
	}


static inline DirectX::XMMATRIX DirectXMatrixFromUsdMatrix(
		const GfMatrix4d& matrix,
		double metersPerUnit)
	{
		const GfTransform transform(matrix);
		const GfVec3d translation = transform.GetTranslation();
		const GfQuaternion rotation = transform.GetRotation().GetQuaternion();
		const GfVec3d scale = transform.GetScale();

		return DirectX::XMMatrixScaling(
			static_cast<float>(scale[0]),
			static_cast<float>(scale[1]),
			static_cast<float>(scale[2])) *
			DirectX::XMMatrixRotationQuaternion(DirectX::XMVectorSet(
				static_cast<float>(rotation.GetImaginary()[0]),
				static_cast<float>(rotation.GetImaginary()[1]),
				static_cast<float>(rotation.GetImaginary()[2]),
				static_cast<float>(rotation.GetReal()))) *
			DirectX::XMMatrixTranslation(
				static_cast<float>(translation[0] * metersPerUnit),
				static_cast<float>(translation[1] * metersPerUnit),
				static_cast<float>(translation[2] * metersPerUnit));
	}

static inline GfVec3d ExtractUsdMatrixTranslation(const GfMatrix4d& matrix)
	{
		return matrix.Transform(GfVec3d(0.0));
	}

static inline double UsdDistance(const GfVec3d& a, const GfVec3d& b)
	{
		const GfVec3d delta = a - b;
		return delta.GetLength();
	}

static inline std::string_view UsdJointLeafName(std::string_view jointName)
	{
		const size_t slash = jointName.find_last_of('/');
		return slash == std::string_view::npos ? jointName : jointName.substr(slash + 1u);
	}


std::shared_ptr<Skeleton> BuildBrNiflyTreeWindSkeleton(
    const pxr::UsdStageRefPtr& stage, const Mesh& mesh, std::string_view sourceIdentifier);
void AttachBrNiflyTreeWindSkeletons(
    const pxr::UsdStageRefPtr& stage, ImportedAssetPayload& payload, std::string_view sourceIdentifier);
// A joint's transform in stage units.
struct JointPose
{
	GfVec3d translation{ 0.0 };
	GfQuatd rotation{ 1.0 };
	GfVec3d scale{ 1.0 };

	static JointPose FromMatrix(const GfMatrix4d& matrix);
	GfMatrix4d ToMatrix() const;
};

// A skeleton's animation as authored: every joint of the skeleton, in its order and in its parent's space, at each time.
struct SampledSkeletonAnimation
{
	std::string name;
	float duration = 0.0f;
	std::vector<float> times; // seconds from the start of the animation
	std::vector<std::vector<JointPose>> poses; // by time, then joint
	std::vector<int32_t> parentIndices; // the authored hierarchy

	GfMatrix4d SkeletonSpaceTransform(std::size_t timeIndex, std::size_t joint) const;
};

// The animation bound to a skeleton, on it or an ancestor. The joints the animation leaves out have their rest transform. It runs over
// the stage's authored time range, or over its own keys when the stage states none. Empty without a readable animation.
std::optional<SampledSkeletonAnimation> ReadSkeletonAnimation(const pxr::UsdSkelSkeleton& skel, const pxr::UsdStageRefPtr& stage);
// Adds a joint's track, one pose per time; equal poses become one key.
void AppendSkeletonTrack(
    SkeletonAnimationData& animation, uint32_t joint, const std::vector<float>& times,
    const std::vector<JointPose>& poses, double metersPerUnit);
std::shared_ptr<Skeleton> BuildPayloadSkeleton(
    const pxr::UsdSkelSkeleton& skel, const pxr::VtTokenArray& rawJointOrder,
    const pxr::UsdSkelSkeletonQuery& skelQuery, double metersPerUnit,
    bool sanitizeAssemblyHierarchy = false, const pxr::UsdStageRefPtr& stage = nullptr);
void AddPayloadSkeletonAnimation(
    const pxr::UsdSkelSkeleton& skel, const pxr::UsdStageRefPtr& stage,
    double metersPerUnit, const std::shared_ptr<Skeleton>& skeleton);

}
