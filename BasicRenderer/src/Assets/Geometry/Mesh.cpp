#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include <BasicRenderer/Assets/Import/ClusterLODUtilities.h>

#include <limits>
#include <vector>
#include <cstdint>
#include <algorithm>
#include <numeric>
#include <unordered_map>
#include <bit>
#include <cmath>
#include <array>
#include <functional>
#include <cstring>
#include <mutex>
#include <cassert>
#include <set>
#include <span>

#include <spdlog/spdlog.h>

#include "Utilities/Utilities.h"
#include "Runtime/Device/DeviceManager.h"
#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <BasicRenderer/Pipeline/PSOFlags.h>
#include "Runtime/Resources/ResourceManager.h"
#include "BasicRenderer/Assets/Material.h"
#include <BasicRenderer/Scene/VertexFlags.h>
#include "Integrations/CLod/MeshManager.h"
#include "BasicRenderer/Scene/Animation/Skeleton.h"

#include "../shaders/Common/defines.h"

std::atomic<uint32_t> Mesh::globalMeshCount = 0;

namespace
{
	constexpr float kAnimatedBoundsPaddingScale = 1.0001f;
	constexpr float kAnimationBoundsMaxUniformSampleStep = 1.0f / 30.0f;
	constexpr uint32_t kAnimationBoundsMaxUniformSamples = 256u;

	DirectX::XMFLOAT3 ReadPositionFromVertexBytes(const std::vector<std::byte>& vertices, uint32_t vertexStrideBytes, uint32_t vertexIndex)
	{
		DirectX::XMFLOAT3 position{};
		const size_t offset = static_cast<size_t>(vertexIndex) * static_cast<size_t>(vertexStrideBytes);
		if (vertexStrideBytes >= sizeof(position) && offset + sizeof(position) <= vertices.size()) {
			std::memcpy(&position, vertices.data() + offset, sizeof(position));
		}
		return position;
	}

	DirectX::XMFLOAT3 SubFloat3(const DirectX::XMFLOAT3& a, const DirectX::XMFLOAT3& b)
	{
		return { a.x - b.x, a.y - b.y, a.z - b.z };
	}

	DirectX::XMFLOAT3 MulFloat3(const DirectX::XMFLOAT3& value, float scale)
	{
		return { value.x * scale, value.y * scale, value.z * scale };
	}

	float LengthFloat3(const DirectX::XMFLOAT3& value)
	{
		return std::sqrt(value.x * value.x + value.y * value.y + value.z * value.z);
	}

	DirectX::XMFLOAT2 EstimateUvDensityForSet(
		const std::vector<std::byte>& vertices,
		uint32_t vertexStrideBytes,
		const std::vector<UINT32>& indices,
		const MeshUvSetData& uvSet)
	{
		DirectX::XMFLOAT2 density{ 1.0f, 1.0f };
		if (vertexStrideBytes < sizeof(DirectX::XMFLOAT3) || indices.size() < 3u || uvSet.values.empty()) {
			return density;
		}

		const uint32_t vertexCount = static_cast<uint32_t>(
			std::min<size_t>(vertices.size() / static_cast<size_t>(vertexStrideBytes), uvSet.values.size()));
		for (size_t tri = 0; tri + 2u < indices.size(); tri += 3u) {
			const uint32_t i0 = indices[tri + 0u];
			const uint32_t i1 = indices[tri + 1u];
			const uint32_t i2 = indices[tri + 2u];
			if (i0 >= vertexCount || i1 >= vertexCount || i2 >= vertexCount) {
				continue;
			}

			const DirectX::XMFLOAT3 p0 = ReadPositionFromVertexBytes(vertices, vertexStrideBytes, i0);
			const DirectX::XMFLOAT3 p1 = ReadPositionFromVertexBytes(vertices, vertexStrideBytes, i1);
			const DirectX::XMFLOAT3 p2 = ReadPositionFromVertexBytes(vertices, vertexStrideBytes, i2);
			const DirectX::XMFLOAT2 uv0 = uvSet.values[i0];
			const DirectX::XMFLOAT2 uv1 = uvSet.values[i1];
			const DirectX::XMFLOAT2 uv2 = uvSet.values[i2];

			const DirectX::XMFLOAT3 edge1 = SubFloat3(p1, p0);
			const DirectX::XMFLOAT3 edge2 = SubFloat3(p2, p0);
			const DirectX::XMFLOAT2 duv1{ uv1.x - uv0.x, uv1.y - uv0.y };
			const DirectX::XMFLOAT2 duv2{ uv2.x - uv0.x, uv2.y - uv0.y };
			const float det = duv1.x * duv2.y - duv2.x * duv1.y;
			if (std::abs(det) <= 1.0e-10f || !std::isfinite(det)) {
				continue;
			}

			const float invDet = 1.0f / det;
			const DirectX::XMFLOAT3 dPdu = MulFloat3(
				SubFloat3(MulFloat3(edge1, duv2.y), MulFloat3(edge2, duv1.y)),
				invDet);
			const DirectX::XMFLOAT3 dPdv = MulFloat3(
				SubFloat3(MulFloat3(edge2, duv1.x), MulFloat3(edge1, duv2.x)),
				invDet);
			const float lenU = LengthFloat3(dPdu);
			const float lenV = LengthFloat3(dPdv);
			if (std::isfinite(lenU) && lenU > 1.0e-6f) {
				density.x = std::max(density.x, 1.0f / lenU);
			}
			if (std::isfinite(lenV) && lenV > 1.0e-6f) {
				density.y = std::max(density.y, 1.0f / lenV);
			}
		}

		return density;
	}

	float MaxAxisScale_RowVector(const DirectX::XMMATRIX& matrix)
	{
		using namespace DirectX;

		const float sx = XMVectorGetX(XMVector3Length(matrix.r[0]));
		const float sy = XMVectorGetX(XMVector3Length(matrix.r[1]));
		const float sz = XMVectorGetX(XMVector3Length(matrix.r[2]));
		return std::max(sx, std::max(sy, sz));
	}

	org::clod::BoundingSphere TransformBoundingSphere(const org::clod::BoundingSphere& sphere, const DirectX::XMMATRIX& matrix)
	{
		using namespace DirectX;

		org::clod::BoundingSphere transformed = sphere;
		const XMVECTOR center = XMVectorSet(sphere.sphere.x, sphere.sphere.y, sphere.sphere.z, 1.0f);
		const XMVECTOR transformedCenter = XMVector3TransformCoord(center, matrix);
		XMStoreFloat3(reinterpret_cast<DirectX::XMFLOAT3*>(&transformed.sphere), transformedCenter);
		transformed.sphere.w = sphere.sphere.w * MaxAxisScale_RowVector(matrix);
		return transformed;
	}

	org::clod::BoundingSphere MergeBoundingSpheres(const org::clod::BoundingSphere& lhs, const org::clod::BoundingSphere& rhs)
	{
		using namespace DirectX;

		const XMVECTOR lhsCenter = XMVectorSet(lhs.sphere.x, lhs.sphere.y, lhs.sphere.z, 1.0f);
		const XMVECTOR rhsCenter = XMVectorSet(rhs.sphere.x, rhs.sphere.y, rhs.sphere.z, 1.0f);
		const float lhsRadius = lhs.sphere.w;
		const float rhsRadius = rhs.sphere.w;

		const XMVECTOR delta = XMVectorSubtract(rhsCenter, lhsCenter);
		const float dist = XMVectorGetX(XMVector3Length(delta));

		if (dist + rhsRadius <= lhsRadius) {
			return lhs;
		}
		if (dist + lhsRadius <= rhsRadius) {
			return rhs;
		}

		org::clod::BoundingSphere merged{};
		const float newRadius = 0.5f * (dist + lhsRadius + rhsRadius);
		const float t = (dist > 1e-12f) ? ((newRadius - lhsRadius) / dist) : 0.0f;
		const XMVECTOR mergedCenter = XMVectorAdd(lhsCenter, XMVectorScale(delta, t));
		XMStoreFloat3(reinterpret_cast<DirectX::XMFLOAT3*>(&merged.sphere), mergedCenter);
		merged.sphere.w = newRadius;
		return merged;
	}


	void AppendClipKeyframeTimes(const std::shared_ptr<AnimationClip>& clip, std::vector<float>& sampleTimes)
	{
		if (!clip) {
			return;
		}

		auto appendKeyframes = [&sampleTimes](const std::vector<Keyframe>& keyframes) {
			for (const auto& keyframe : keyframes) {
				sampleTimes.push_back(keyframe.time);
			}
		};

		appendKeyframes(clip->positionKeyframes);
		appendKeyframes(clip->rotationKeyframes);
		appendKeyframes(clip->scaleKeyframes);
	}

	std::vector<float> BuildAnimationSampleTimes(const Animation& animation)
	{
		std::vector<float> sampleTimes;
		sampleTimes.push_back(0.0f);

		float duration = 0.0f;
		for (const auto& [_, clip] : animation.nodesMap) {
			AppendClipKeyframeTimes(clip, sampleTimes);
			if (clip) {
				duration = std::max(duration, clip->duration);
			}
		}

		if (duration > 0.0f) {
			sampleTimes.push_back(duration);
			const uint32_t uniformSampleCount = std::min<uint32_t>(
				kAnimationBoundsMaxUniformSamples,
				std::max<uint32_t>(1u, static_cast<uint32_t>(std::ceil(duration / kAnimationBoundsMaxUniformSampleStep))));
			for (uint32_t sampleIndex = 1; sampleIndex < uniformSampleCount; ++sampleIndex) {
				sampleTimes.push_back((duration * static_cast<float>(sampleIndex)) / static_cast<float>(uniformSampleCount));
			}
		}

		std::sort(sampleTimes.begin(), sampleTimes.end());
		sampleTimes.erase(
			std::unique(sampleTimes.begin(), sampleTimes.end(), [](float lhs, float rhs) {
				return std::abs(lhs - rhs) <= 1e-4f;
			}),
			sampleTimes.end());

		if (sampleTimes.empty()) {
			sampleTimes.push_back(0.0f);
		}

		return sampleTimes;
	}


	bool HasRenderableImportedMeshPayload(
		unsigned int vertexSize,
		const std::optional<org::clod::ClusterLODPrebuiltData>& prebuiltClusterLOD,
		const Material* material,
		const char*& outReason)
	{
		if (!prebuiltClusterLOD.has_value()) {
			outReason = "missing ClusterLOD payload";
			return false;
		}

		const auto& prebuilt = prebuiltClusterLOD.value();
		if (prebuilt.groups.empty()) {
			outReason = "empty ClusterLOD group payload";
			return false;
		}

		const uint32_t expectedPageCount = prebuilt.voxelPageBase + prebuilt.voxelPageCount;
		// An assembly without geometry of its own has no pages: the parts it names have them.
		if ((expectedPageCount == 0u && prebuilt.externalParts.empty()) || prebuilt.pageDiskLocators.size() != expectedPageCount) {
			outReason = "missing disk-backed ClusterLOD locators";
			return false;
		}

		if (prebuilt.cacheSource.containerFileName.empty()) {
			outReason = "missing ClusterLOD container file";
			return false;
		}

		outReason = nullptr;
		return true;
	}

	// The bounds of what the skeleton moves in each of its animations: `staticSphere` moved by every bone.
	std::vector<org::clod::BoundingSphere> AnimatedBoundingSpheres(Skeleton& skeleton, const org::clod::BoundingSphere& staticSphere)
	{
		std::vector<org::clod::BoundingSphere> spheres;
		const size_t animationCount = skeleton.animations.size();
		spheres.reserve(animationCount);
		if (animationCount == 0) return spheres;
		if (staticSphere.sphere.w <= 0.0f) {
			spheres.assign(animationCount, staticSphere);
			return spheres;
		}
		auto samplingSkeleton = skeleton.CopySkeleton();
		if (!samplingSkeleton) {
			spheres.assign(animationCount, staticSphere);
			return spheres;
		}

		const auto inverseBindMatrices = skeleton.GetInverseBindMatrices();
		const size_t boneCount = skeleton.GetBoneCount();
		if (boneCount == 0 || inverseBindMatrices.size() < boneCount) {
			spheres.assign(animationCount, staticSphere);
			return spheres;
		}

		for (size_t animationIndex = 0; animationIndex < animationCount; ++animationIndex) {
			const auto& animation = skeleton.animations[animationIndex];
			if (!animation) {
				spheres.push_back(staticSphere);
				continue;
			}

			samplingSkeleton->SetAnimation(animationIndex);
			const std::vector<float> sampleTimes = BuildAnimationSampleTimes(*animation);
			org::clod::BoundingSphere animationSphere = staticSphere;
			float previousSampleTime = 0.0f;
			bool initialized = false;

			for (float sampleTime : sampleTimes) {
				const float deltaTime = sampleTime - previousSampleTime;
				samplingSkeleton->UpdateTransforms(deltaTime, true);
				previousSampleTime = sampleTime;

				const auto boneMatrices = samplingSkeleton->GetBoneMatrices();
				if (boneMatrices.size() < boneCount) {
					continue;
				}

				org::clod::BoundingSphere sampledSphere{};
				for (size_t boneIndex = 0; boneIndex < boneCount; ++boneIndex) {
					const DirectX::XMMATRIX skinMatrix = DirectX::XMMatrixMultiply(inverseBindMatrices[boneIndex], boneMatrices[boneIndex]);
					const org::clod::BoundingSphere transformedSphere = TransformBoundingSphere(staticSphere, skinMatrix);
					if (!initialized && boneIndex == 0) {
						sampledSphere = transformedSphere;
					}
					else {
						sampledSphere = MergeBoundingSpheres(sampledSphere, transformedSphere);
					}
				}

				if (!initialized) {
					animationSphere = sampledSphere;
					initialized = true;
				}
				else {
					animationSphere = MergeBoundingSpheres(animationSphere, sampledSphere);
				}
			}

			if (!initialized) {
				animationSphere = staticSphere;
			}
			animationSphere.sphere.w *= kAnimatedBoundsPaddingScale;
			spheres.push_back(animationSphere);
		}
		return spheres;
	}
}

std::shared_ptr<Mesh> MeshIngestBuilder::Build(
	const std::shared_ptr<Material>& material,
	std::optional<org::clod::ClusterLODPrebuiltData>&& prebuiltClusterLOD,
	MeshCpuDataPolicy cpuDataPolicy) {
	const char* discardReason = nullptr;
	if (!HasRenderableImportedMeshPayload(m_vertexSize, prebuiltClusterLOD, material.get(), discardReason)) {
		spdlog::warn(
			"Discarding imported mesh: {} (vertex_bytes={}, vertex_size={}, index_count={}, clod_groups={}, disk_locators={})",
			discardReason != nullptr ? discardReason : "invalid payload",
			m_vertices.size(),
			m_vertexSize,
			m_indices.size(),
			prebuiltClusterLOD.has_value() ? prebuiltClusterLOD->groups.size() : 0ull,
			prebuiltClusterLOD.has_value() ? prebuiltClusterLOD->pageDiskLocators.size() : 0ull);
		return nullptr;
	}

	// Built from the cache alone, without vertices: the cache entry has their format. A mesh whose flags depended on whether its
	// entry was already cached would be skinned after one import and rigid after another.
	if (m_vertexSize == 0u) {
		m_flags |= prebuiltClusterLOD->vertexFlags;
		m_vertexSize = prebuiltClusterLOD->vertexByteSize;
		m_skinningVertexSize = prebuiltClusterLOD->skinningVertexByteSize;
	}

	auto vertices = std::make_unique<std::vector<std::byte>>(std::move(m_vertices));
	auto uvSets = std::move(m_attributeSets);

	std::optional<std::unique_ptr<std::vector<std::byte>>> skinningVertices;
	if (!m_skinningVertices.empty()) {
		skinningVertices = std::make_unique<std::vector<std::byte>>(std::move(m_skinningVertices));
	}

	auto mesh = Mesh::CreateSharedFromIngest(
		std::move(vertices),
		m_vertexSize,
		std::move(skinningVertices),
		m_skinningVertexSize,
		std::move(m_indices),
		std::move(uvSets),
		material,
		m_flags,
		std::move(prebuiltClusterLOD),
		cpuDataPolicy);
	if (mesh && !m_skinningDebugJoints.empty() && !m_skinningDebugWeights.empty()) {
		mesh->SetSkinningDebugSample(
			std::move(m_skinningDebugJoints),
			std::move(m_skinningDebugWeights),
			std::move(m_skinningDebugPositions),
			std::move(m_skinningDebugNormals));
	}
	if (mesh && m_collisionProxy) {
		br::extensions::AttachMeshCollisionProxy(mesh, m_collisionProxy);
	}
	return mesh;
}

Mesh::Mesh(std::unique_ptr<std::vector<std::byte>> vertices, unsigned int vertexSize, std::optional<std::unique_ptr<std::vector<std::byte>>> skinningVertices, unsigned int skinningVertexSize, const std::vector<UINT32>& indices, std::vector<MeshUvSetData>&& uvSets, const std::shared_ptr<Material> material, unsigned int flags, std::optional<org::clod::ClusterLODPrebuiltData>&& prebuiltClusterLOD, MeshCpuDataPolicy cpuDataPolicy, bool deferResourceCreation) {
	m_clod = std::make_shared<org::clod::CLodMeshAsset>(std::move(prebuiltClusterLOD));
	m_uvSets = std::move(uvSets);
	const uint32_t cachedUvSetCount = static_cast<uint32_t>(
		std::min<size_t>(std::size(m_reyesUvDensityBySet), m_uvSets.size()));
	for (uint32_t uvSetIndex = 0; uvSetIndex < cachedUvSetCount; ++uvSetIndex) {
		m_reyesUvDensityBySet[uvSetIndex] = EstimateUvDensityForSet(*vertices, vertexSize, indices, m_uvSets[uvSetIndex]);
	}
	m_geometry.vertexFlags = flags;
	m_geometry.vertexByteSize = vertexSize;
	m_geometry.numVertices = 0; // static_cast<uint32_t>(m_vertices->size() / vertexSize);
	m_geometry.skinningVertexByteSize = skinningVertexSize;

	m_skinningVertexSize = skinningVertexSize;
    this->material = material;

	m_geometry.boundingSphere = m_clod->ObjectBounds();

	if (!deferResourceCreation) {
		CreateBuffers(indices);
		if (cpuDataPolicy == MeshCpuDataPolicy::ReleaseAfterUpload) {
			m_clod->ReleasePrebuiltCopyUnlessDiskBacked();
		}

		m_globalMeshID = GetNextGlobalIndex();
	}
	else {
		m_globalMeshID = 0;
	}
}


DirectX::XMFLOAT2 Mesh::EstimateReyesUvDensity(uint32_t uvSetIndex) const
{
	if (uvSetIndex < std::size(m_reyesUvDensityBySet) &&
		m_reyesUvDensityBySet[uvSetIndex].x > 0.0f &&
		m_reyesUvDensityBySet[uvSetIndex].y > 0.0f) {
		return m_reyesUvDensityBySet[uvSetIndex];
	}
	return { 1.0f, 1.0f };
}


void Mesh::CreateBuffers(const std::vector<UINT32>& indices) {
	if (m_clod->HasPrebuiltData()) {
		m_clod->EnsureApplied();
		m_geometry.boundingSphere = m_clod->ObjectBounds();
	} else {
		throw std::runtime_error("Mesh was created without prebuilt ClusterLOD data");
	}
}

int Mesh::GetNextGlobalIndex() {
    return globalMeshCount.fetch_add(1, std::memory_order_relaxed);
}

uint64_t Mesh::GetGlobalID() const {
	return m_globalMeshID;
}

bool MeshSkeletonSlot::InMeshSpace() const {
	const org::clod::ClusterLODAssemblyTransform identity{};
	return std::memcmp(&toRoot, &identity, sizeof(identity)) == 0;
}

void Mesh::SetBaseSkin(std::shared_ptr<Skeleton> skeleton) {
	std::vector<MeshSkeletonSlot> slots;
	if (skeleton) slots.push_back({ .skeleton = std::move(skeleton) });
	SetSkeletonSlots(std::move(slots));
}

void Mesh::SetSkeletonSlots(std::vector<MeshSkeletonSlot> slots) {
	for (const MeshSkeletonSlot& slot : slots) {
		if (!slot.skeleton) throw std::invalid_argument("Mesh::SetSkeletonSlots: a slot has no skeleton");
		if (!slot.InMeshSpace() && !slot.skeleton->HasWindSimulationGroups()) {
			throw std::invalid_argument("Mesh::SetSkeletonSlots: only the wind poses a skeleton outside the mesh's space");
		}
	}
	m_skeletonSlots = std::move(slots);
	m_animationBoundingSpheres.assign(m_skeletonSlots.size(), {});
}

bool Mesh::MovesWithWind() const {
	return !m_skeletonSlots.empty() &&
		std::ranges::all_of(m_skeletonSlots, [](const MeshSkeletonSlot& slot) { return slot.skeleton->HasWindSimulationGroups(); });
}

org::clod::BoundingSphere Mesh::GetAnimatedBoundingSphere(std::span<const std::shared_ptr<Skeleton>> skeletons) const
{
	org::clod::BoundingSphere bounds = m_geometry.boundingSphere;
	for (size_t slot = 0; slot < (std::min)(skeletons.size(), m_skeletonSlots.size()); ++slot) {
		const MeshSkeletonSlot& skeletonSlot = m_skeletonSlots[slot];
		const org::clod::BoundingSphere& rest = skeletonSlot.sphere.sphere.w > 0.0f ? skeletonSlot.sphere : m_geometry.boundingSphere;
		// The importers add animations to a skeleton that a mesh already has.
		auto& spheres = m_animationBoundingSpheres[slot];
		// The wind moves a skeleton with groups, not its animations; culling adds how far (IWindPaletteService::SetWindReach).
		if (!skeletonSlot.skeleton->HasWindSimulationGroups() && spheres.size() != skeletonSlot.skeleton->animations.size()) spheres = AnimatedBoundingSpheres(*skeletonSlot.skeleton, rest);
		const size_t animation = skeletons[slot]->GetActiveAnimationIndex();
		const org::clod::BoundingSphere& moved = animation < spheres.size() ? spheres[animation] : rest;
		bounds = slot == 0u ? moved : MergeBoundingSpheres(bounds, moved);
	}
	return bounds;
}

void Mesh::SetMaterialDataIndex(unsigned int index) {
	const unsigned int previousIndex = m_perMeshBufferData.materialDataIndex;
	if (previousIndex != index && previousIndex != 0u && m_perMeshBufferView != nullptr) {
		spdlog::debug(
			"Mesh material slot changed for resident mesh globalID={} oldSlot={} newSlot={} perMeshOffset={}",
			GetGlobalID(),
			previousIndex,
			index,
			m_perMeshBufferView->GetOffset());
	}
	m_perMeshBufferData.materialDataIndex = index;
	if (m_pCurrentMeshManager != nullptr) {
		m_pCurrentMeshManager->UpdatePerMeshBuffer(m_perMeshBufferView, m_perMeshBufferData);
	}
}

void Mesh::SetRasterBucketAndRoutes(unsigned int index, unsigned int routes) {
	m_perMeshBufferData.rasterBucketIndex = index;
	m_perMeshBufferData.routes = routes;
	if (m_pCurrentMeshManager != nullptr) {
		m_pCurrentMeshManager->UpdatePerMeshBuffer(m_perMeshBufferView, m_perMeshBufferData);
	}
}
