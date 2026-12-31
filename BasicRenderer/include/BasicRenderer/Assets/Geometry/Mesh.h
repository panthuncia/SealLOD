#pragma once

#include <directxmath.h>
#include <vector>
#include <memory>
#include <atomic>
#include <optional>
#include <span>
#include <string>
#include <stdexcept>
#include <unordered_map>
#include <array>
#include <rhi.h>
#include <meshoptimizer.h>

#include <BasicRenderer/Assets/ClusterLODTypes.h>
#include <BasicRenderer/Assets/MeshData.h>
#include "BasicRenderer/Assets/MaterialDescription.h"
#include "BasicRenderer/Extensions/ShaderBuffers.h"
#include "BasicRenderer/Extensions/Buffers/BufferView.h"
#include <ORGClusterLOD/CLodMeshAsset.h>

class MeshManager;
class Skeleton;

// A mesh's geometry as the renderer's CPU side knows it. The GPU reads it from the mesh's CLod metadata, not from its
// material record (PerMeshCB).
struct MeshGeometryInfo {
	unsigned int vertexFlags = 0u;
	unsigned int vertexByteSize = 0u;
	unsigned int skinningVertexByteSize = 0u;
	unsigned int numVertices = 0u;
	org::clod::BoundingSphere boundingSphere{};
	uint32_t clodNumMeshlets = 0u;
};

// A skeleton that poses some of a mesh's placements; the clusters name it by its place in Mesh::GetSkeletonSlots.
struct MeshSkeletonSlot {
	std::shared_ptr<Skeleton> skeleton;
	// From the skeleton's space to the mesh's. The identity unless the wind moves the skeleton.
	org::clod::ClusterLODAssemblyTransform toRoot{};
	// What the skeleton moves, at rest, in the mesh's space. Radius 0: all of the mesh.
	org::clod::BoundingSphere sphere{};

	[[nodiscard]] bool InMeshSpace() const;
};
namespace org { class Buffer; }

class Mesh {
public:
	using SparseChunkViewTable = std::unordered_map<uint32_t, std::unique_ptr<org::BufferView>>;

	struct ObjectReyesAtlasBakeData {
		std::uint32_t atlasWidth = 0;
		std::uint32_t atlasHeight = 0;
		std::uint32_t atlasUvSetIndex = 0;
		float texelsPerUnit = 1.0f;
		float blendWidthObjectUnits = 8.0f;
		std::string storageFormat;
		std::vector<DirectX::XMFLOAT3> positions;
		std::vector<DirectX::XMFLOAT3> normals;
		std::vector<DirectX::XMFLOAT2> atlasUvs;
		std::vector<std::vector<DirectX::XMFLOAT2>> uvSets;
		std::vector<std::uint32_t> indices;
		std::vector<std::uint32_t> triangleMaterialIndices;
		std::vector<std::string> sourceMaterialNames;
		std::vector<MaterialDescription> sourceMaterials;
	};

	~Mesh()
	{
	}
	static std::shared_ptr<Mesh> CreateShared(std::unique_ptr<std::vector<std::byte>> vertices, unsigned int vertexSize, std::optional<std::unique_ptr<std::vector<std::byte>>> skinningVertices, unsigned int skinningVertexSize, const std::vector<UINT32>& indices, std::vector<MeshUvSetData>&& uvSets, const std::shared_ptr<Material> material, unsigned int flags, std::optional<org::clod::ClusterLODPrebuiltData>&& prebuiltClusterLOD = std::nullopt, MeshCpuDataPolicy cpuDataPolicy = MeshCpuDataPolicy::Retain) {
		return std::shared_ptr<Mesh>(new Mesh(std::move(vertices), vertexSize, std::move(skinningVertices), skinningVertexSize, indices, std::move(uvSets), material, flags, std::move(prebuiltClusterLOD), cpuDataPolicy));
    }
	static std::shared_ptr<Mesh> CreateSharedFromIngest(std::unique_ptr<std::vector<std::byte>> vertices, unsigned int vertexSize, std::optional<std::unique_ptr<std::vector<std::byte>>> skinningVertices, unsigned int skinningVertexSize, std::vector<UINT32>&& indices, std::vector<MeshUvSetData>&& uvSets, const std::shared_ptr<Material> material, unsigned int flags, std::optional<org::clod::ClusterLODPrebuiltData>&& prebuiltClusterLOD = std::nullopt, MeshCpuDataPolicy cpuDataPolicy = MeshCpuDataPolicy::Retain) {
		return std::shared_ptr<Mesh>(new Mesh(std::move(vertices), vertexSize, std::move(skinningVertices), skinningVertexSize, indices, std::move(uvSets), material, flags, std::move(prebuiltClusterLOD), cpuDataPolicy));
	}
	uint64_t GetNumVertices() const {
		return static_cast<uint64_t>(m_geometry.numVertices);
	}

	uint32_t GetCLodGroupCount() const {
		return m_clod->GroupCount();
	}

    bool IsCLodMesh() const {
        return GetCLodGroupCount() > 0u;
    }

	// The mesh's material record (its Builtin::PerMeshBuffer row).
	PerMeshCB& GetPerMeshCBData() { return m_perMeshBufferData; };
	const PerMeshCB& GetPerMeshCBData() const { return m_perMeshBufferData; };
	const MeshGeometryInfo& GetGeometryInfo() const { return m_geometry; }
	uint64_t GetGlobalID() const;

    std::shared_ptr<Material> material;

	// The skeletons of the mesh, by slot. Throws when a slot has no skeleton, or has a transform while its poses do not come from
	// the wind, which alone applies it.
	void SetSkeletonSlots(std::vector<MeshSkeletonSlot> slots);
	const std::vector<MeshSkeletonSlot>& GetSkeletonSlots() const { return m_skeletonSlots; }
	// One skeleton in the mesh's space for all of it; null for none.
	void SetBaseSkin(std::shared_ptr<Skeleton> skeleton);
	bool HasBaseSkin() const { return !m_skeletonSlots.empty(); }
	// The first slot's skeleton.
	std::shared_ptr<Skeleton> GetBaseSkin() const { return m_skeletonSlots.empty() ? nullptr : m_skeletonSlots.front().skeleton; }
	// Whether the wind moves all of the mesh's skeletons. A mesh with any other skeleton takes its poses from its instances.
	bool MovesWithWind() const;
	void SetSkinJointNames(std::vector<std::string> names) { m_skinJointNames = std::move(names); }
	const std::vector<std::string>& GetSkinJointNames() const { return m_skinJointNames; }
	void SetSkinJointSourceIndices(std::vector<std::uint32_t> indices) { m_skinJointSourceIndices = std::move(indices); }
	const std::vector<std::uint32_t>& GetSkinJointSourceIndices() const { return m_skinJointSourceIndices; }
	void SetSkinInverseBindMatrices(std::vector<DirectX::XMMATRIX> matrices) { m_skinInverseBindMatrices = std::move(matrices); }
	const std::vector<DirectX::XMMATRIX>& GetSkinInverseBindMatrices() const { return m_skinInverseBindMatrices; }
	void SetSkinningDebugSample(std::vector<std::uint32_t> joints, std::vector<float> weights, std::vector<float> positions = {}, std::vector<float> normals = {})
	{
		m_skinningDebugJoints = std::move(joints);
		m_skinningDebugWeights = std::move(weights);
		m_skinningDebugPositions = std::move(positions);
		m_skinningDebugNormals = std::move(normals);
	}
	const std::vector<std::uint32_t>& GetSkinningDebugJoints() const { return m_skinningDebugJoints; }
	const std::vector<float>& GetSkinningDebugWeights() const { return m_skinningDebugWeights; }
	const std::vector<float>& GetSkinningDebugPositions() const { return m_skinningDebugPositions; }
	const std::vector<float>& GetSkinningDebugNormals() const { return m_skinningDebugNormals; }

	uint32_t GetCLodMeshletCount() {
		return m_geometry.clodNumMeshlets;
	}

	void SetPerMeshBufferView(std::unique_ptr<org::BufferView> view) {
		m_perMeshBufferView = std::move(view);
	}

	std::unique_ptr<org::BufferView>& GetPerMeshBufferView() {
		return m_perMeshBufferView;
	}

	void SetCurrentMeshManager(MeshManager* manager) {
		m_pCurrentMeshManager = manager;
	}

	unsigned int GetSkinningVertexSize() const {
		return m_skinningVertexSize;
	}

	// The bounds of the mesh in the active animations of `skeletons`, which pose its slots.
	org::clod::BoundingSphere GetAnimatedBoundingSphere(std::span<const std::shared_ptr<Skeleton>> skeletons) const;
	void SetSkinnedTraversalBoundsScale(float scale) { m_skinnedTraversalBoundsScale = scale; }
	float GetSkinnedTraversalBoundsScale() const { return m_skinnedTraversalBoundsScale; }

	void SetMaterialDataIndex(unsigned int index);
	void SetRasterBucketAndRoutes(unsigned int index, unsigned int routes); // PerMeshCB

	// The sum of the CLod groups' meshlets, set once the asset is registered (it is counted before the store releases them).
	void SetCLodMeshletCount(uint32_t meshletCount) { m_geometry.clodNumMeshlets = meshletCount; }

	const std::vector<org::clod::ClusterLODGroup>& GetCLodGroups() const {
		return m_clod->Groups();
	}

	const std::vector<org::clod::ClusterLODGroupSegment>& GetCLodSegments() const {
		return m_clod->Segments();
	}

	const org::clod::ClusterLODRuntimeSummary& GetCLodRuntimeSummary() const {
		return m_clod->RuntimeSummary();
	}

	const std::vector<org::clod::ClusterLODRuntimeSummary::GroupChunkHint>& GetCLodGroupChunkHints() const {
		return m_clod->GroupChunkHints();
	}

	const std::vector<org::clod::ClusterLODGroupDiskLocator>& GetCLodGroupDiskLocators() const {
		return m_clod->GroupDiskLocators();
	}

	const std::vector<org::clod::ClusterLODGroupDiskLocator>& GetCLodPageDiskLocators() const {
		return m_clod->PageDiskLocators();
	}

	const std::vector<uint32_t>& GetCLodGroupPageReferences() const {
		return m_clod->GroupPageReferences();
	}

	const std::vector<uint32_t>& GetCLodGroupPageReferenceOffsets() const {
		return m_clod->GroupPageReferenceOffsets();
	}

	const org::clod::ClusterLODCacheSource& GetCLodCacheSource() const {
		return m_clod->CacheSource();
	}

	bool HasCLodDiskStreamingSource() const {
		return m_clod->HasDiskStreamingSource();
	}

	void AdoptCLodDiskStreamingMetadata(const org::clod::ClusterLODPrebuiltData& data) { m_clod->AdoptDiskStreamingMetadata(data); }

	void ReleaseCLodChunkUploadData() { m_clod->ReleaseChunkUploadData(); }
	void ReleaseCLodHierarchyCpuData() { m_clod->ReleaseHierarchyCpuData(); }
	void ReleaseCLodGroupChunkMetadataCpuData() { m_clod->ReleaseGroupChunkMetadataCpuData(); }

	const std::vector<org::clod::ClusterLODNode>& GetCLodNodes() const {
		return m_clod->Nodes();
	}
	const std::vector<org::clod::ClusterLODNodeSkinningInfo>& GetCLodNodeSkinningInfos() const { return m_clod->NodeSkinningInfos(); }
	const std::vector<uint32_t>& GetCLodNodeBoneIndices() const { return m_clod->NodeBoneIndices(); }
	uint32_t GetCLodNodeBoneLimit() const { return m_clod->NodeBoneLimit(); }

	const std::vector<uint32_t>& GetCLodAssemblyTransformMaterialBases() const {
		return m_clod->AssemblyTransformMaterialBases();
	}
	uint32_t GetCLodMaterialSlotCount() const { return m_clod->MaterialSlotCount(); }
	// A hierarchy root's materials: slot s of a cluster reached through a portal with material base b uses
	// palette[b + s]. Empty for ordinary meshes, which use their own material.
	void SetMaterialPalette(std::vector<std::shared_ptr<Material>> palette) { m_materialPalette = std::move(palette); }
	const std::vector<std::shared_ptr<Material>>& GetMaterialPalette() const { return m_materialPalette; }
	// A hierarchy root's parts, in the order its part portals name them (ClusterLODAssemblyInstance::stackDepth).
	// For tools that read the geometry of what a merged mesh's portals open. The renderer loads those parts itself.
	void SetPortalParts(std::vector<std::shared_ptr<Mesh>> parts) { m_portalParts = std::move(parts); }
	const std::vector<std::shared_ptr<Mesh>>& GetPortalParts() const { return m_portalParts; }
	// What a merged mesh's cache says its portals open and its palette slots take (ClusterLODPrebuiltData).
	const std::vector<org::clod::ClusterLODExternalPart>& GetCLodExternalParts() const { return m_clod->ExternalParts(); }
	const std::vector<uint32_t>& GetCLodPaletteParts() const { return m_clod->PaletteParts(); }
	const std::vector<org::clod::ClusterLODAssemblyTransform>& GetCLodAssemblyTransforms() const {
		return m_clod->AssemblyTransforms();
	}

	const std::vector<org::clod::ClusterLODAssemblyInstance>& GetCLodAssemblyInstances() const {
		return m_clod->AssemblyInstances();
	}

	const std::vector<org::clod::ClusterLODAssemblyBoneRemap>& GetCLodAssemblyBoneRemaps() const {
		return m_clod->AssemblyBoneRemaps();
	}

	const std::vector<uint32_t>& GetCLodAssemblyBoneRemapIndices() const {
		return m_clod->AssemblyBoneRemapIndices();
	}

	const std::vector<org::clod::ClusterLODNodeRangeAlloc>& GetCLodLodNodeRanges() const {
		return m_clod->LodNodeRanges();
	}

	const std::vector<uint32_t>& GetCLodLodLevelRoots() const {
		return m_clod->LodLevelRoots();
	}

	uint32_t GetCLodMaxDepth() const {
		return m_clod->MaxDepth();
	}

	uint32_t GetCLodMaxTraversalDepth() const {
		return m_clod->MaxTraversalDepth();
	}

	uint32_t GetCLodRootNodeIndex() const { // For hierarchy cut
		return m_clod->RootNodeIndex();
	}

	uint32_t GetCoarsestLODRootNodeIndex() const { // For DAG traversal
		return m_clod->CoarsestLodRootNodeIndex();
	}

	const std::vector<MeshUvSetData>& GetUvSets() const {
		return m_uvSets;
	}

	void SetObjectReyesAtlasBakeData(std::shared_ptr<const ObjectReyesAtlasBakeData> data) {
		m_objectReyesAtlasBakeData = std::move(data);
	}

	std::shared_ptr<const ObjectReyesAtlasBakeData> GetObjectReyesAtlasBakeData() const {
		return m_objectReyesAtlasBakeData;
	}

	DirectX::XMFLOAT2 EstimateReyesUvDensity(uint32_t uvSetIndex) const;

	org::clod::ClusterLODPrebuiltData GetClusterLODPrebuiltData() const { return m_clod->GetPrebuiltData(); }
	org::clod::ClusterLODCacheBuildPayload GetClusterLODCacheBuildPayload() const { return m_clod->GetCacheBuildPayload(); }
	org::clod::ClusterLODCacheBuildOwnedData GetClusterLODCacheBuildOwnedData() const { return m_clod->GetCacheBuildOwnedData(); }

	// The mesh's CLod data (CLodMeshAsset.h). Never null.
	const std::shared_ptr<org::clod::CLodMeshAsset>& GetCLodAsset() const { return m_clod; }

private:
	Mesh(std::unique_ptr<std::vector<std::byte>> vertices, unsigned int vertexSize, std::optional<std::unique_ptr<std::vector<std::byte>>> skinningVertices, unsigned int skinningVertexSize, const std::vector<UINT32>& indices, std::vector<MeshUvSetData>&& uvSets, const std::shared_ptr<Material>, unsigned int flags, std::optional<org::clod::ClusterLODPrebuiltData>&& prebuiltClusterLOD, MeshCpuDataPolicy cpuDataPolicy, bool deferResourceCreation = false);
    void CreateBuffers(const std::vector<UINT32>& indices);
	static SparseChunkViewTable ToSparseChunkViewTable(std::vector<std::unique_ptr<org::BufferView>>&& denseViews) {
		SparseChunkViewTable sparseViews;
		sparseViews.reserve(denseViews.size());
		for (uint32_t i = 0; i < denseViews.size(); ++i) {
			if (denseViews[i] != nullptr) {
				sparseViews.emplace(i, std::move(denseViews[i]));
			}
		}
		return sparseViews;
	}
	static const org::BufferView* GetChunkViewAt(const SparseChunkViewTable& views, uint32_t groupIndex) {
		auto it = views.find(groupIndex);
		return (it != views.end() && it->second != nullptr) ? it->second.get() : nullptr;
	}
	static void SetChunkViewAt(SparseChunkViewTable& views, uint32_t groupIndex, std::unique_ptr<org::BufferView> view) {
		if (view == nullptr) {
			views.erase(groupIndex);
			return;
		}
		views[groupIndex] = std::move(view);
	}
    static int GetNextGlobalIndex();

    static std::atomic<uint32_t> globalMeshCount;
	uint32_t m_globalMeshID;

	std::shared_ptr<org::clod::CLodMeshAsset> m_clod;
	std::vector<std::shared_ptr<Material>> m_materialPalette;
	std::vector<std::shared_ptr<Mesh>> m_portalParts;


	//UINT m_indexCount = 0;
    //std::shared_ptr<Buffer> m_vertexBufferHandle;
	//std::shared_ptr<Buffer> m_indexBufferHandle;
    //rhi::VertexBufferView m_vertexBufferView;
    //rhi::IndexBufferView m_indexBufferView;

	PerMeshCB m_perMeshBufferData = { 0 };
	MeshGeometryInfo m_geometry;
	unsigned int m_skinningVertexSize = 0;
	DirectX::XMFLOAT2 m_reyesUvDensityBySet[8] = {};
	std::vector<MeshUvSetData> m_uvSets;
	std::shared_ptr<const ObjectReyesAtlasBakeData> m_objectReyesAtlasBakeData;
	mutable std::vector<std::vector<org::clod::BoundingSphere>> m_animationBoundingSpheres; // by skeleton slot, then animation
	float m_skinnedTraversalBoundsScale = 1.0f;
	std::unique_ptr<org::BufferView> m_perMeshBufferView;
	MeshManager* m_pCurrentMeshManager = nullptr;

	std::vector<MeshSkeletonSlot> m_skeletonSlots;
	std::vector<std::string> m_skinJointNames;
	std::vector<std::uint32_t> m_skinJointSourceIndices;
	std::vector<DirectX::XMMATRIX> m_skinInverseBindMatrices;
	std::vector<std::uint32_t> m_skinningDebugJoints;
	std::vector<float> m_skinningDebugWeights;
	std::vector<float> m_skinningDebugPositions;
	std::vector<float> m_skinningDebugNormals;
};
