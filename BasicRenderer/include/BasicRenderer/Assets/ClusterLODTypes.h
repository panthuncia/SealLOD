#pragma once

// BasicRenderer's view of CLod's build types. CLod's own are in ORGClusterLOD/ClusterLODBuildTypes.h (settings, outputs, voxel model)
// and ORGClusterLOD/CLodMeshIngest.h (the mesh-ingest input). This header adds what BasicRenderer keeps around them: MeshIngestBuilder
// (CLod's ingest, plus the renderer's Mesh and the collision proxy), MeshCpuDataPolicy, ClusterLODAssemblySkeletonData (the
// importers' skeleton and wind input to the skeleton artifact), and the BasicRenderer headers it has always brought
// (VertexFlags, MeshData, the skeleton artifact and wind metadata, MeshCollisionProxy). No GPU / RHI dependencies.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>
#include <directxmath.h>

#include <ORGClusterLOD/ClusterLODBuildTypes.h>
#include <ORGClusterLOD/CLodMeshIngest.h>
#include <BasicRenderer/Scene/VertexFlags.h>
#include <BasicRenderer/Assets/MeshData.h>
#include "BasicRenderer/Scene/Animation/DynamicWindMetadata.h"
#include "BasicRenderer/Scene/Animation/SkeletonArtifact.h"
#include <BasicRenderer/Extensions/MeshCollisionProxy.h>

// Forward declarations for GPU-side types only needed by MeshIngestBuilder::Build()
class Material;
class Mesh;

enum class MeshCpuDataPolicy {
	Retain,
	ReleaseAfterUpload,
};

struct ClusterLODAssemblySkeletonData
{
	std::vector<std::string> jointNames;
	std::vector<int32_t> parentIndices;
	std::vector<DirectX::XMFLOAT4X4> inverseBindMatrices;
	std::vector<DirectX::XMFLOAT4X4> restLocalMatrices;
	std::vector<DirectX::XMFLOAT4X4> bindGlobalMatrices;
	std::vector<uint32_t> windSimulationGroupIndices;
	std::string windProfileIdentity;
	DynamicWindMetadata dynamicWindMetadata;
	SkeletonAnimationData animation;

	bool Empty() const
	{
		return jointNames.empty();
	}

	void Clear()
	{
		jointNames.clear();
		parentIndices.clear();
		inverseBindMatrices.clear();
		restLocalMatrices.clear();
		bindGlobalMatrices.clear();
		windSimulationGroupIndices.clear();
		windProfileIdentity.clear();
		dynamicWindMetadata = {};
		animation = {};
	}
};

// MeshIngestBuilder

// CLod's mesh ingest (raw vertex/index data in, ClusterLOD artifacts out, CPU only) that can also make the renderer's Mesh.
// Build() is implemented in the renderer (Mesh.cpp); the builds are org::clod::MeshIngest's.
class MeshIngestBuilder : public org::clod::MeshIngest {
public:
	using org::clod::MeshIngest::MeshIngest;

	// GPU-side: creates a Mesh object with buffer views.
	// Only implemented in the renderer (Mesh.cpp); not available in headless builds.
	std::shared_ptr<Mesh> Build(
		const std::shared_ptr<Material>& material,
		std::optional<org::clod::ClusterLODPrebuiltData>&& prebuiltClusterLOD = std::nullopt,
		MeshCpuDataPolicy cpuDataPolicy = MeshCpuDataPolicy::Retain);

	// Extensions/MeshCollisionProxy.h: the collision proxy an importer made from this builder's source geometry (when a
	// plugin asked for one), kept for the mesh Build makes. Off by default: null.
	void SetCollisionProxy(std::shared_ptr<const br::extensions::MeshCollisionProxy> proxy) {
		m_collisionProxy = std::move(proxy);
	}

	const std::shared_ptr<const br::extensions::MeshCollisionProxy>& GetCollisionProxy() const {
		return m_collisionProxy;
	}

private:
	std::shared_ptr<const br::extensions::MeshCollisionProxy> m_collisionProxy;
};

namespace br {

// Installs BasicRenderer's services into CLod (ORGClusterLOD/CLodBuildHost.h): a task runner over TaskSchedulerManager, so CLod's
// parallel loops run where TaskSchedulerManager::ParallelFor ran them before CLod had its own runner, and the skeleton
// artifact check for cached assemblies; also its paths (InstallCLodHostPaths, CachePaths.h). Idempotent. Defined in src/Assets/Geometry/MeshIngestBuilder.cpp.
bool InstallCLodHostServices() noexcept;

namespace detail {
// Every translation unit that includes this header installs them while it is initialized, so the renderer, its tools and
// SARP (all of which reach CLod through this header) build and load CLod caches with no explicit set-up, as before.
[[maybe_unused]] static const bool g_clodHostServicesInstalled = InstallCLodHostServices();
} // namespace detail

} // namespace br
