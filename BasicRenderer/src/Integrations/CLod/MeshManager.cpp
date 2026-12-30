#include "Integrations/CLod/MeshManager.h"
#include "Integrations/CLod/MeshManagerCLodGeometryStorage.h"

#include <BasicRenderer/Streaming/TaskScheduler.h>
#include <ORGClusterLOD/Runtime/CLodRuntime.h>
#include "Runtime/Settings/SettingsManager.h"
#include "BasicRenderer/Assets/Geometry/Mesh.h"
#include "Resources/ResourceGroup.h"
#include "BasicRenderer/Extensions/Buffers/BufferView.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "Scene/Ingestion/MeshMaterialUse.h"
#include "Animation/Skeletons/SkeletonManager.h"
#include "BasicRenderer/Extensions/Buffers/DynamicBuffer.h"
#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Extensions/VirtualGeometry/CLodCommon.h"
#include "Integrations/CLod/Publication/CLodResidencyStorageArtifacts.h"
#include <BasicTelemetry/Telemetry.h>
#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <limits>
#include <numeric>
#include <span>
#include <unordered_set>
#include <cassert>
#include <tracy/Tracy.hpp>

#include "BasicRenderer/Extensions/VirtualGeometry/CLodResourceNames.h"
#include "BuiltinResources.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Integrations/CLod/Publication/GeometryResidencyStateArtifacts.h"
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include "Integrations/CLod/GeometryBufferStateArtifacts.h"
#include "Integrations/Materials/Programs/BrMaterialPrograms.h"
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include <BasicRenderer/Extensions/Resources/PublishedStateResourceResolver.h>
#include "Integrations/Materials/Programs/BrMeshStreams.h"

namespace {

// A template row's named attribute sets and material rows, for programs' geometry streams (BrMeshStreams.h, OP8.3).
void NoteMeshStreams(uint32_t meshTemplateIndex, const Mesh& mesh, std::span<const uint32_t> materialRows) {
	const auto& sets = mesh.GetUvSets();
	std::vector<std::string> names;
	names.reserve(sets.size());
	for (const auto& set : sets) names.push_back(set.name);
	br::render::SetBrMeshStreams(meshTemplateIndex, names, materialRows, mesh.GetGlobalID());
}

size_t ReserveBytesWithImportHeadroom(size_t requestedBytes, size_t minimumHeadroomBytes) {
	if (requestedBytes == 0) {
		return 0;
	}
	return requestedBytes + std::max(requestedBytes * 3u, minimumHeadroomBytes);
}

}

MeshManager::MeshManager() {
	m_clodGeometryStorage = std::make_unique<MeshManagerCLodGeometryStorage>(*this);

	m_perMeshBuffers = org::DynamicBuffer::CreateShared(sizeof(PerMeshCB), 1, "PerMeshBuffers");
	m_store = std::make_unique<org::clod::CLodGeometryStore>();
	m_store->SetDomainEventObserver([this](const org::clod::CLodStreamingDomainEvent& event) {
		PublishGeometryResidencyDelta(event);
	});
	m_store->SetPartsObserver([this](std::span<const org::clod::CLodAttachedPart> parts) { OnPartsAttached(parts); });

	try {
		auto& settingsManager = SettingsManager::GetInstance();
		m_store->SetDirectStorageEnabled(
			settingsManager.getSettingGetter<bool>(org::clod::CLodStreamingEnableDirectStorageSettingName)());
		m_clodStreamingDirectStorageSubscription = settingsManager.addObserver<bool>(
			org::clod::CLodStreamingEnableDirectStorageSettingName,
			[this](const bool& enabled) {
				m_store->SetDirectStorageEnabled(enabled);
			});
	}
	catch (const std::exception&) {
		m_store->SetDirectStorageEnabled(true);
	}


	// Tag resources for memory statistics
	org::memory::SetResourceUsageHint(*m_perMeshBuffers, "PerMesh, PerMeshInstance, PerObject");

	// One provider over the store's tables and these, keyed in the order the tables were always added.
	const auto& storeResources = m_store->Resources();
	const auto addStoreResource = [&](const org::ResourceIdentifier& key) {
		m_resources[key] = storeResources.at(key);
	};
	m_resources[Builtin::PerMeshBuffer] = m_perMeshBuffers;
	addStoreResource(org::clod::res::MeshTemplates);
	addStoreResource(org::clod::res::Frame);

	addStoreResource(org::clod::res::MeshMetadata);
	addStoreResource(org::clod::res::LevelInfos);
	addStoreResource(org::clod::res::Groups);
	addStoreResource(org::clod::res::Segments);
	addStoreResource(org::clod::res::Nodes);
	addStoreResource(org::clod::res::NodeSkinningInfos);
	addStoreResource(org::clod::res::NodeBoneIndices);
	addStoreResource(org::clod::res::AssemblyTransforms);
	addStoreResource(org::clod::res::AssemblyInstances);
	addStoreResource(org::clod::res::AssemblyBoneRemapIndices);
	addStoreResource(org::clod::res::GroupPageMap);
	addStoreResource(org::clod::res::RootPages);
	addStoreResource(org::clod::res::AssemblyPlacements);
	addStoreResource(org::clod::res::LinkTargets);
	// Slab buffers are registered dynamically as they're allocated.
	// The PagePoolSlabBase descriptor is resolved per-pass from the first slab.
}

org::clod::ICLodGeometryStorage& MeshManager::GetCLodGeometryStorage() noexcept {
	return *m_clodGeometryStorage;
}

MeshManager::~MeshManager() {
	m_store->StopPartLoads();
	if (m_templatePrepareScope) m_templatePrepareScope->CancelAndWait();
	for (auto& binding : m_graphBufferBindings) {
		if (binding.buffer) binding.buffer->SetVersionedGraphMutationCallback({});
	}
}

namespace {

// CLOD wind skinning keeps vertex joint indices local to each assembly transform. Validate the local-to-expanded-joint
// tables at the CPU/GPU upload boundary so malformed ranges cannot masquerade as a matrix-orientation problem in shaders.
void LogCLodSkinRemapTelemetry(const Mesh& mesh) {
	const org::clod::CLodPartView part = mesh.GetCLodAsset()->Part();
	if (part.BoneRemaps().empty() || !mesh.HasBaseSkin() || !mesh.GetBaseSkin()->HasWindSimulationGroups()) {
		return;
	}
	const auto transforms = part.Transforms();
	const auto remaps = part.BoneRemaps();
	const auto indices = part.BoneRemapIndices();
	const uint32_t expandedBoneCount = mesh.GetBaseSkin()->GetBoneCount();
	size_t emptyRemaps = 0;
	size_t invalidRanges = 0;
	size_t invalidTargets = 0;
	uint32_t minRemapCount = (std::numeric_limits<uint32_t>::max)();
	uint32_t maxRemapCount = 0;
	uint32_t maxTargetJoint = 0;

	for (const org::clod::ClusterLODAssemblyBoneRemap& remap : remaps) {
		if (remap.remapIndexBase == org::clod::CLOD_ASSEMBLY_BONE_REMAP_SENTINEL || remap.remapIndexCount == 0u) {
			++emptyRemaps;
			continue;
		}
		minRemapCount = std::min(minRemapCount, remap.remapIndexCount);
		maxRemapCount = std::max(maxRemapCount, remap.remapIndexCount);
		const uint64_t remapEnd = static_cast<uint64_t>(remap.remapIndexBase) + remap.remapIndexCount;
		if (remapEnd > indices.size()) {
			++invalidRanges;
			continue;
		}
		for (uint32_t localJoint = 0; localJoint < remap.remapIndexCount; ++localJoint) {
			const uint32_t targetJoint = indices[remap.remapIndexBase + localJoint];
			maxTargetJoint = std::max(maxTargetJoint, targetJoint);
			invalidTargets += targetJoint >= expandedBoneCount ? 1u : 0u;
		}
	}

	if (minRemapCount == (std::numeric_limits<uint32_t>::max)()) {
		minRemapCount = 0;
	}
	uint32_t maxVertexJoint = 0;
	for (uint32_t joint : mesh.GetSkinningDebugJoints()) {
		maxVertexJoint = std::max(maxVertexJoint, joint);
	}
	spdlog::info(
		"CLOD skin remap telemetry: mesh={} transforms={} remaps={} indices={} expandedBones={} empty={} invalidRanges={} invalidTargets={} remapCount=[{},{}] maxTarget={} maxVertexJoint={}",
		mesh.GetGlobalID(), transforms.size(), remaps.size(), indices.size(), expandedBoneCount,
		emptyRemaps, invalidRanges, invalidTargets, minRemapCount, maxRemapCount,
		maxTargetJoint, maxVertexJoint);
}

bool IsSkinned(const Mesh& mesh) {
	return (mesh.GetGeometryInfo().vertexFlags & VertexFlags::VERTEX_SKINNED) != 0u;
}

}

bool MeshManager::AddMesh(std::shared_ptr<Mesh>& mesh, bool useMeshletReorderedVertices) {
	std::lock_guard publicationLock(m_store->AuthoringMutex());
	// A mesh's prepared container is consumed below, so it must not still be in the queue.
	DrainPendingTemplatePrepares();
	ZoneScopedN("MeshManager::AddMesh");
	if (!mesh) {
		return false;
	}
	ZoneValue(static_cast<int64_t>(mesh->GetGlobalID()));
	if (mesh->GetPerMeshBufferView() != nullptr) {
		return true;
	}
	const std::shared_ptr<org::clod::CLodMeshAsset>& asset = mesh->GetCLodAsset();
	// A CLod mesh is uploaded once: the upload releases the CPU hierarchy it is built from, so another would publish its
	// groups empty, and leak the first's buffer ranges and global indices.
	if (m_store->IsMeshRegistered(asset.get())) {
		spdlog::error("MeshManager::AddMesh: mesh {} was removed after its CLod upload and can't be added again", mesh->GetGlobalID());
		return false;
	}
	mesh->SetCurrentMeshManager(this);

	const MeshGeometryInfo& meshData = mesh->GetGeometryInfo();
	const bool skinned = IsSkinned(*mesh);
	const bool hasClassicGeometry = meshData.vertexByteSize != 0u && meshData.numVertices != 0u;
	switch (m_store->CheckMesh(*asset, skinned, hasClassicGeometry, mesh->GetGlobalID())) {
	case org::clod::CLodMeshCheck::Ok:
		break;
	case org::clod::CLodMeshCheck::Empty: {
		std::string materialName;
		if (mesh->material) {
			materialName = mesh->material->ToCacheDescription().name;
		}
		spdlog::warn(
			"Loading mesh with no associated geometry or disk-backed CLOD payload, skipping globalID={} material='{}' clod={} groups={} segments={} nodes={} pageLocators={} hasCacheSource={}",
			mesh->GetGlobalID(),
			materialName,
			asset->IsCLodMesh() ? 1 : 0,
			asset->Part().Groups().size(),
			asset->Part().Segments().size(),
			asset->Part().Nodes().size(),
			asset->PageDiskLocators().size(),
			asset->HasDiskStreamingSource() ? 1 : 0);
		return true; //Empty mesh? Nothing to upload.
	}
	case org::clod::CLodMeshCheck::Invalid:
	case org::clod::CLodMeshCheck::AlreadyUploaded:
		return false;
	}

	// Per mesh buffer
	auto perMeshBufferView = m_perMeshBuffers->AddData(&mesh->GetPerMeshCBData(), sizeof(PerMeshCB), sizeof(PerMeshCB));
	if (!perMeshBufferView) {
		spdlog::error("MeshManager::AddMesh: failed to allocate logical PerMesh buffer view for mesh globalID={}", mesh->GetGlobalID());
		return false;
	}
	NoteMaterialRecord(static_cast<uint32_t>(perMeshBufferView->GetOffset() / sizeof(PerMeshCB)), mesh->GetPerMeshCBData().materialDataIndex);
	mesh->SetPerMeshBufferView(std::move(perMeshBufferView));

	LogCLodSkinRemapTelemetry(*mesh);
	// Counted before the store releases the asset's groups.
	uint32_t meshletCount = 0;
	for (const auto& group : asset->Part().Groups()) {
		meshletCount += group.meshletCount;
	}

	org::clod::CLodMeshRegistration registration;
	registration.asset = asset;
	registration.meshIdentity = mesh->GetGlobalID();
	registration.skinned = skinned;
	registration.vertexFlags = meshData.vertexFlags;
	// A tree in the wind sways about its rest pose, so rays keep it, at that pose.
	if (mesh->HasBaseSkin() && mesh->GetBaseSkin()->HasWindSimulationGroups()) registration.vertexFlags |= org::clod::kVertexTracedAtRest;
	registration.vertexByteSize = meshData.vertexByteSize;
	registration.numVertices = meshData.numVertices;
	if (!m_store->RegisterMesh(registration)) {
		// The PerMesh view is what marks a mesh as registered, so a refused one gives it back.
		RemoveMesh(mesh.get());
		return false;
	}
	mesh->SetCLodMeshletCount(meshletCount);
	return true;
}

void MeshManager::RemoveMesh(Mesh* mesh) {
	std::lock_guard publicationLock(m_store->AuthoringMutex());
	if (mesh == nullptr) {
		return;
	}

	// Deallocate the per mesh buffer view
	auto& perMeshBufferView = mesh->GetPerMeshBufferView();
	if (perMeshBufferView != nullptr) {
		m_perMeshBuffers->Deallocate(perMeshBufferView.get());
	}

	mesh->SetPerMeshBufferView(nullptr);
	mesh->SetCurrentMeshManager(nullptr);
}

bool MeshManager::AddMeshesBulk(const std::vector<std::shared_ptr<Mesh>>& meshes, bool useMeshletReorderedVertices) {
	std::lock_guard publicationLock(m_store->AuthoringMutex());
	ZoneScopedN("MeshManager::AddMeshesBulk");
	ZoneValue(static_cast<int64_t>(meshes.size()));
	if (meshes.empty()) {
		return true;
	}

	size_t meshRowsToAdd = 0;
	org::clod::CLodMeshTableBytes clodBytes;
	{
		ZoneScopedN("MeshManager::AddMeshesBulk::MeasureResources");
		for (const auto& mesh : meshes) {
			if (!mesh || mesh->GetPerMeshBufferView()) {
				continue;
			}
			++meshRowsToAdd;
			clodBytes.Add(*mesh->GetCLodAsset(), IsSkinned(*mesh));
		}
	}
	TracyPlot("MeshManager.AddMeshesBulk.MeshRows", static_cast<int64_t>(meshRowsToAdd));
	TracyPlot("MeshManager.AddMeshesBulk.GroupsBytes", static_cast<int64_t>(clodBytes.groups));
	TracyPlot("MeshManager.AddMeshesBulk.SegmentsBytes", static_cast<int64_t>(clodBytes.segments));
	TracyPlot("MeshManager.AddMeshesBulk.NodesBytes", static_cast<int64_t>(clodBytes.nodes));
	TracyPlot("MeshManager.AddMeshesBulk.PageMapBytes", static_cast<int64_t>(clodBytes.pageMap));
	TracyPlot(
		"MeshManager.AddMeshesBulk.TotalMeasuredBytes",
		static_cast<int64_t>(meshRowsToAdd * sizeof(PerMeshCB) + clodBytes.Total()));

	if (meshRowsToAdd == 0) {
		return true;
	}

	{
		ZoneScopedN("MeshManager::AddMeshesBulk::CheckAsyncCapacity");
		const bool capacityReady =
			m_perMeshBuffers->CanAllocateBytes(meshRowsToAdd * sizeof(PerMeshCB)) &&
			m_store->CanAllocate(clodBytes);
		TracyPlot("MeshManager.AddMeshesBulk.AsyncCapacityReady", capacityReady ? int64_t{ 1 } : int64_t{ 0 });
		if (!capacityReady) {
			m_perMeshBuffers->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(meshRowsToAdd * sizeof(PerMeshCB), 512ull * 1024ull));
			m_store->RequestReserve(clodBytes);
			return false;
		}
	}

	{
		ZoneScopedN("MeshManager::AddMeshesBulk::ReserveCpuShadows");
		m_perMeshBuffers->ReserveCpuShadowAdditionalBytes(meshRowsToAdd * sizeof(PerMeshCB));
		m_store->ReserveCpuShadows(clodBytes);
	}

	{
		ZoneScopedN("MeshManager::AddMeshesBulk::AddMeshes");
		size_t addedMeshes = 0;
		size_t failedMeshes = 0;
		for (auto mesh : meshes) {
			if (!mesh || mesh->GetPerMeshBufferView()) {
				continue;
			}
			{
				ZoneScopedN("MeshManager::AddMeshesBulk::AddOneMesh");
				ZoneValue(static_cast<int64_t>(mesh->GetGlobalID()));
				if (AddMesh(mesh, useMeshletReorderedVertices)) {
					++addedMeshes;
				} else {
					++failedMeshes;
				}
			}
		}
		TracyPlot("MeshManager.AddMeshesBulk.AddedMeshes", static_cast<int64_t>(addedMeshes));
		TracyPlot("MeshManager.AddMeshesBulk.FailedMeshes", static_cast<int64_t>(failedMeshes));
	}
	return true;
}

void MeshManager::PrepareStaticMeshTemplateResourcesAsync(const std::vector<br::render::StaticMeshTemplateRequest>& requests) {
	for (const auto& request : requests) m_pendingTemplatePrepares.push(request);
	bool expected = false;
	if (!m_templatePrepareScheduled.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
	const bool submitted = m_templatePrepareScope &&
		org::clod::CLodTaskRunner().Submit(
			m_templatePrepareScope, org::clod::CLodTaskLane::Streaming, org::clod::CLodTaskKind::GpuBufferBuild,
			"MeshManager::PrepareStaticMeshTemplates",
			[this](const org::clod::CLodTaskContext& context) {
				// Cleared before draining: a later post either is drained here or schedules again.
				m_templatePrepareScheduled.store(false, std::memory_order_release);
				if (context.StopRequested()) return;
				std::lock_guard publicationLock(m_store->AuthoringMutex());
				DrainPendingTemplatePrepares();
			});
	if (!submitted) m_templatePrepareScheduled.store(false, std::memory_order_release);
}

void MeshManager::DrainPendingTemplatePrepares() {
	std::vector<br::render::StaticMeshTemplateRequest> requests;
	br::render::StaticMeshTemplateRequest request;
	while (m_pendingTemplatePrepares.try_pop(request)) requests.push_back(std::move(request));
	if (!requests.empty()) PrepareStaticMeshTemplateResources(requests);
}

void MeshManager::PrepareStaticMeshTemplateResources(const std::vector<br::render::StaticMeshTemplateRequest>& requests) {
	ZoneScopedN("MeshManager::PrepareStaticMeshTemplateResourcesAsync");
	BASIC_TELEMETRY_SCOPE("MeshManager::PrepareStaticMeshTemplateResourcesAsync");
	ZoneValue(static_cast<int64_t>(requests.size()));
	if (requests.empty()) {
		return;
	}

	size_t meshRowsToAdd = 0;
	org::clod::CLodMeshTableBytes clodBytes;
	size_t templateRowsToAdd = 0;
	std::unordered_set<Mesh*> uniqueMeshes;
	std::vector<std::shared_ptr<org::clod::CLodMeshAsset>> assetsToPrepare;
	uniqueMeshes.reserve(requests.size());
	assetsToPrepare.reserve(requests.size());

	{
		ZoneScopedN("MeshManager::PrepareStaticMeshTemplateResourcesAsync::MeasureResources");
		BASIC_TELEMETRY_SCOPE("MeshManager::PrepareStaticMeshTemplateResourcesAsync::MeasureResources");
		for (const auto& request : requests) {
			const auto& mesh = request.mesh;
			if (!mesh) {
				continue;
			}
			if (uniqueMeshes.insert(mesh.get()).second && !mesh->GetPerMeshBufferView()) {
				assetsToPrepare.push_back(mesh->GetCLodAsset());
				++meshRowsToAdd;
				clodBytes.Add(*mesh->GetCLodAsset(), IsSkinned(*mesh));
			}
			if (request.material) {
				++templateRowsToAdd;
			}
			if (request.palette.size() > 1u) {
				meshRowsToAdd += request.palette.size() + 1u; // Palette rows and the root's displacement record, unless a root with the same palette shares them.
			}
		}
	}
	TracyPlot("MeshManager.StaticTemplate.AsyncMeshRows", static_cast<int64_t>(meshRowsToAdd));
	TracyPlot("MeshManager.StaticTemplate.AsyncTemplateRows", static_cast<int64_t>(templateRowsToAdd));

	m_store->PrepareContainers(assetsToPrepare);

	if (meshRowsToAdd != 0) {
		ZoneScopedN("MeshManager::PrepareStaticMeshTemplateResourcesAsync::RequestMeshResizes");
		BASIC_TELEMETRY_SCOPE("MeshManager::PrepareStaticMeshTemplateResourcesAsync::RequestMeshResizes");
		m_perMeshBuffers->RequestAsyncReserveBytes(ReserveBytesWithImportHeadroom(meshRowsToAdd * sizeof(PerMeshCB), 512ull * 1024ull));
		m_store->RequestReserve(clodBytes);
	}
	if (templateRowsToAdd != 0) {
		ZoneScopedN("MeshManager::PrepareStaticMeshTemplateResourcesAsync::RequestTemplateResizes");
		BASIC_TELEMETRY_SCOPE("MeshManager::PrepareStaticMeshTemplateResourcesAsync::RequestTemplateResizes");
		m_store->RequestTemplateReserve(templateRowsToAdd);
	}
}

// A palette row is a material record: palettes take consecutive rows of the mesh record table.
static_assert(sizeof(org::clod::CLodMaterialPaletteEntry) == sizeof(PerMeshCB));

// Palette rows are immutable and keyed by content, so every root with the same materials shares one range, which lives as long
// as one of their templates is registered. One more record follows the palette's: the material row
// the root's displacement bound is read from (clodDrawMesh.hlsli, CLodTemplateDisplacementMaterial). No cluster draws with it.
uint32_t MeshManager::AcquireMaterialPaletteRows(const std::vector<org::clod::CLodMaterialPaletteEntry>& entries, uint32_t displacementRow) {
	std::vector<org::clod::CLodMaterialPaletteEntry> palette = entries;
	palette.push_back(MakeMaterialPaletteEntry({ displacementRow, MaterialPaletteRecord(entries.front()).rasterBucketIndex }));
	std::string key(reinterpret_cast<const char*>(palette.data()), palette.size() * sizeof(org::clod::CLodMaterialPaletteEntry));
	std::lock_guard lock(m_materialPaletteMutex);
	if (const auto it = m_materialPaletteRows.find(key); it != m_materialPaletteRows.end()) {
		++it->second.templates;
		return it->second.base;
	}
	auto view = m_perMeshBuffers->AddData(palette.data(), palette.size() * sizeof(PerMeshCB), sizeof(PerMeshCB));
	const uint32_t base = view ? static_cast<uint32_t>(view->GetOffset() / sizeof(PerMeshCB)) : 0u;
	if (view) NoteMaterialRecord(base + static_cast<uint32_t>(entries.size()), displacementRow);
	if (view) m_materialPaletteByBase.insert_or_assign(base, key);
	m_materialPaletteRows.emplace(std::move(key), MaterialPaletteRows{ .view = std::move(view), .base = base, .templates = 1u });
	return base;
}

void MeshManager::ReleaseMaterialPaletteRows(uint32_t base) {
	std::lock_guard lock(m_materialPaletteMutex);
	const auto key = m_materialPaletteByBase.find(base);
	if (key == m_materialPaletteByBase.end()) return;
	const auto rows = m_materialPaletteRows.find(key->second);
	if (--rows->second.templates != 0u) return;
	m_perMeshBuffers->Deallocate(rows->second.view.get());
	m_materialPaletteRows.erase(rows);
	m_materialPaletteByBase.erase(key);
}

void MeshManager::ReleaseTemplateResources(const StaticTemplateResources& resources) {
	if (resources.paletteBase != UINT32_MAX) ReleaseMaterialPaletteRows(resources.paletteBase);
	const auto type = m_windTypeSkeletons.find(resources.windType);
	if (type == m_windTypeSkeletons.end() || --type->second.templates != 0u) return;
	m_skeletonManager->ReleaseSkinningInstance(type->second.skeleton.get());
	m_windTypeSkeletons.erase(type);
}

void MeshManager::ReleaseStaticMeshTemplates(const std::vector<uint32_t>& meshTemplateIndices) {
	std::lock_guard publicationLock(m_store->AuthoringMutex());
	for (const uint32_t meshTemplateIndex : meshTemplateIndices) {
		const auto resources = m_staticTemplateResources.find(meshTemplateIndex);
		if (resources == m_staticTemplateResources.end()) continue;
		{
			std::lock_guard displacementLock(m_templateDisplacementMutex);
			m_templateDisplacement.RemoveTemplate(meshTemplateIndex);
		}
		br::render::RemoveBrMeshStreams(meshTemplateIndex);
		ReleaseTemplateResources(resources->second);
		m_staticTemplateResources.erase(resources);
	}
	spdlog::info("MeshManager: released {} static templates, {} are left; CLod keeps their rows.", meshTemplateIndices.size(), m_staticTemplateResources.size());
}

// The material rows whose geometry in this template has voxels (a voxel's material is its root's palette entry): every row when
// the root's hierarchy has voxel pages, else the palette slots whose portal part has them. The program table builds those rows'
// programs' voxel variants at bind (BrMaterialPrograms.h; docs/material/Materials_Cutover.md stage 5b).
void MeshManager::NoteVoxelMaterialRows(const br::render::StaticMeshTemplateRequest& request, std::vector<uint32_t>& rows) {
	const auto& asset = request.mesh->GetCLodAsset();
	const bool rootVoxels = asset && asset->VoxelPageCount() != 0u;
	if (request.palette.size() <= 1u) {
		if (rootVoxels) rows.push_back(request.mesh->GetPerMeshCBData().materialDataIndex);
		return;
	}
	if (!asset) return;
	const auto& parts = asset->ExternalParts();
	const auto& paletteParts = asset->PaletteParts();
	for (size_t slot = 0; slot < request.palette.size(); ++slot) {
		const uint32_t row = MaterialPaletteRecord(request.palette[slot]).materialDataIndex;
		if (rootVoxels || (slot < paletteParts.size() && paletteParts[slot] < parts.size() && PartHasVoxels(parts[paletteParts[slot]], row))) rows.push_back(row);
	}
}

static std::string PartEntryName(const org::clod::ClusterLODExternalPart& part) {
	return std::format("{}|{}|{}|{:x}", part.sourceIdentifier, part.primPath, part.subsetName, part.buildConfigHash);
}

bool MeshManager::PartHasVoxels(const org::clod::ClusterLODExternalPart& part, uint32_t materialRow) {
	std::lock_guard lock(m_store->AuthoringMutex());
	if (const auto voxels = m_store->PartHasVoxels(part)) return *voxels;
	auto& rows = m_voxelRowsByPart[PartEntryName(part)];
	if (std::ranges::find(rows, materialRow) == rows.end()) rows.push_back(materialRow);
	return false;
}

void MeshManager::OnPartsAttached(std::span<const org::clod::CLodAttachedPart> parts) {
	std::vector<uint32_t> voxelRows;
	if (!parts.empty()) {
		std::lock_guard lock(m_store->AuthoringMutex());
		for (const auto& part : parts) {
			const auto rows = m_voxelRowsByPart.find(PartEntryName(part.name));
			if (rows == m_voxelRowsByPart.end()) continue;
			if (part.hasVoxels) voxelRows.insert(voxelRows.end(), rows->second.begin(), rows->second.end());
			m_voxelRowsByPart.erase(rows);
		}
	}
	if (!voxelRows.empty()) br::render::NoteBrMaterialVoxelGeometryRows(voxelRows);
	if (m_partsAttachedObserver) m_partsAttachedObserver();
}

std::vector<br::render::StaticMeshTemplateRegistration> MeshManager::AddStaticMeshTemplatesBulk(const std::vector<br::render::StaticMeshTemplateRequest>& requests) {
	std::lock_guard publicationLock(m_store->AuthoringMutex());
	DrainPendingTemplatePrepares();
	ZoneScopedN("MeshManager::AddStaticMeshTemplatesBulk");
	ZoneValue(static_cast<int64_t>(requests.size()));
	std::vector<br::render::StaticMeshTemplateRegistration> registrations(requests.size());
	if (requests.empty()) {
		return registrations;
	}

	std::vector<org::clod::CLodStaticTemplateDesc> descs;
	std::vector<size_t> validRequestIndices;
	std::vector<StaticTemplateResources> resources; // like descs
	std::vector<uint32_t> voxelRows;
	descs.reserve(requests.size());
	validRequestIndices.reserve(requests.size());

	{
		ZoneScopedN("MeshManager::AddStaticMeshTemplatesBulk::BuildRows");
		for (size_t requestIndex = 0; requestIndex < requests.size(); ++requestIndex) {
			const auto& request = requests[requestIndex];
			if (!request.mesh || !request.mesh->GetPerMeshBufferView()) {
				continue;
			}

			auto& taken = resources.emplace_back();
			PerMeshInstanceCB row{};
			row.boundingSphere = request.mesh->GetGeometryInfo().boundingSphere;
			row.skinningInstanceSlot = 0xFFFFFFFFu;
			row.deformedBoundsScale = request.mesh->GetSkinnedTraversalBoundsScale();
			if ((request.mesh->GetGeometryInfo().vertexFlags & VertexFlags::VERTEX_SKINNED) != 0u &&
				(!request.mesh->HasBaseSkin() || !request.mesh->GetBaseSkin()->HasWindSimulationGroups())) {
				static std::atomic_uint32_t loggedMissingWindSkin{ 0u };
				if (loggedMissingWindSkin.fetch_add(1u, std::memory_order_relaxed) < 16u) {
					spdlog::info("MeshManager: skinned static template hasBaseSkin={} windGroups={}.",
						request.mesh->HasBaseSkin(),
						request.mesh->HasBaseSkin() && request.mesh->GetBaseSkin()->HasWindSimulationGroups());
				}
			}
			if (m_skeletonManager && request.mesh->HasBaseSkin() &&
				request.mesh->GetBaseSkin()->HasWindSimulationGroups()) {
				const auto& base = request.mesh->GetBaseSkin();
				auto [it, inserted] = m_windTypeSkeletons.try_emplace(base.get());
				if (inserted) {
					it->second.base = base;
					it->second.skeleton = base->CopySkeleton();
					m_skeletonManager->AcquireSkinningInstance(it->second.skeleton);
				}
				++it->second.templates;
				taken.windType = base.get();
				row.skinningInstanceSlot = it->second.skeleton->GetSkinningInstanceSlot();
				row.deformedBoundsScale = (std::max)(
					row.deformedBoundsScale,
					it->second.skeleton->GetCurrentAnimationConservativeBoundsScale());
				if (inserted) {
					spdlog::info(
						"MeshManager: registered static procedural-wind template type slot={} bones={} vertexFlags=0x{:X} skinned={}.",
						row.skinningInstanceSlot,
						it->second.skeleton->GetBoneCount(),
						request.mesh->GetGeometryInfo().vertexFlags,
						(request.mesh->GetGeometryInfo().vertexFlags & VertexFlags::VERTEX_SKINNED) != 0u);
				}
			}
			if (request.palette.size() > 1u) {
				row.materialSlotBase = AcquireMaterialPaletteRows(request.palette, request.paletteDisplacementRow);
				row.materialSlotCount = static_cast<uint32_t>(request.palette.size());
				taken.paletteBase = row.materialSlotBase;
			} else {
				row.materialSlotBase = static_cast<uint32_t>(request.mesh->GetPerMeshBufferView()->GetOffset() / sizeof(PerMeshCB));
			}

			{
				std::lock_guard displacementLock(m_templateDisplacementMutex);
				row.displacementBound = m_templateDisplacement.BoundOf(row);
			}

			NoteVoxelMaterialRows(request, voxelRows);

			org::clod::CLodStaticTemplateDesc desc;
			desc.asset = request.mesh->GetCLodAsset().get();
			desc.row = row;
			validRequestIndices.push_back(requestIndex);
			descs.push_back(std::move(desc));
		}
	}
	TracyPlot("MeshManager.StaticTemplate.ValidRows", static_cast<int64_t>(validRequestIndices.size()));
	if (!voxelRows.empty()) br::render::NoteBrMaterialVoxelGeometryRows(voxelRows);

	if (descs.empty()) {
		return registrations;
	}

	const std::vector<org::clod::CLodTemplateRegistration> created = m_store->CreateStaticTemplates(descs);
	for (size_t rowIndex = 0; rowIndex < validRequestIndices.size(); ++rowIndex) {
		const auto requestIndex = validRequestIndices[rowIndex];
		auto& registration = registrations[requestIndex];
		registration.pendingResources = created[rowIndex].pendingResources;
		if (!created[rowIndex].valid) {
			ReleaseTemplateResources(resources[rowIndex]);
			continue;
		}
		registration.meshTemplateIndex = created[rowIndex].meshTemplateIndex;
		registration.root = std::make_shared<br::render::RootRecord>(registration.meshTemplateIndex, m_returnedTemplateRoots);
		m_staticTemplateResources.insert_or_assign(registration.meshTemplateIndex, resources[rowIndex]);
		{
			// From here on the row follows its material, which may have changed since the row was built.
			PerMeshInstanceCB row = descs[rowIndex].row;
			row.clodMeshMetadataIndex = created[rowIndex].clodMeshMetadataIndex;
			std::lock_guard displacementLock(m_templateDisplacementMutex);
			m_templateDisplacement.SetTemplate(registration.meshTemplateIndex, row);
			if (row.displacementBound != descs[rowIndex].row.displacementBound) m_store->WriteTemplateRow(registration.meshTemplateIndex, row);
		}
		{
			const auto& request = requests[requestIndex];
			std::vector<uint32_t> materialRows;
			if (request.palette.size() <= 1u) materialRows.push_back(request.mesh->GetPerMeshCBData().materialDataIndex);
			else for (const auto& entry : request.palette) materialRows.push_back(MaterialPaletteRecord(entry).materialDataIndex);
			NoteMeshStreams(registration.meshTemplateIndex, *request.mesh, materialRows);
		}
		registration.skinnedAssemblyTypeSlot = descs[rowIndex].row.skinningInstanceSlot;
		registration.skinnedAssemblyBounds = descs[rowIndex].row.boundingSphere;
		registration.skinnedBoundsScale = descs[rowIndex].row.deformedBoundsScale;
		registration.valid = true;
		m_store->AddActiveMeshlets(requests[requestIndex].mesh->GetCLodMeshletCount());
	}

	return registrations;
}

bool MeshManager::AddMeshInstance(MeshInstance* mesh, bool useMeshletReorderedVertices) {
	std::lock_guard publicationLock(m_store->AuthoringMutex());
	if (mesh == nullptr || !mesh->GetMesh()) {
		return false;
	}
	if (mesh->GetPerMeshInstanceBufferView() != nullptr) {
		return true;
	}
	if (!mesh->GetMesh()->GetPerMeshBufferView()) {
		auto baseMesh = mesh->GetMesh();
		if (!AddMesh(baseMesh, useMeshletReorderedVertices) || !baseMesh->GetPerMeshBufferView()) {
			spdlog::warn("MeshManager::AddMeshInstance: base mesh registration unavailable for mesh instance");
			return false;
		}
	}

	mesh->SetCurrentMeshManager(this, m_lifetime);
	(void)useMeshletReorderedVertices;

	// The row carries the mesh's CLod metadata row, so the mesh is activated first.
	const org::clod::CLodMeshAsset* asset = mesh->GetMesh()->GetCLodAsset().get();
	const org::clod::CLodMeshActivation activation = m_store->ActivateMesh(asset);
	mesh->SetClodMeshMetadataIndex(activation.clodMeshMetadataIndex);

	auto perMeshInstanceBufferView = m_store->AddTemplateRow(mesh->GetPerMeshInstanceBufferData());
	if (!perMeshInstanceBufferView) {
		spdlog::error("MeshManager::AddMeshInstance: failed to allocate logical per-mesh-instance buffer view");
		return false;
	}
	mesh->SetBufferViewUsingBaseMesh(std::move(perMeshInstanceBufferView));

	m_store->AddActiveMeshlets(mesh->GetMesh()->GetCLodMeshletCount());

	// A renderer's copy shares the scene instance's use, so it draws with the same override row.
	const auto& materialUse = mesh->GetMaterialUse();
	const org::BufferView* overridePerMeshView = materialUse ? materialUse->overrideRow.get() : nullptr;
	uint32_t perMeshIndex = overridePerMeshView
		? static_cast<uint32_t>(overridePerMeshView->GetOffset() / sizeof(PerMeshCB))
		: static_cast<uint32_t>(mesh->GetMesh()->GetPerMeshBufferView()->GetOffset() / sizeof(PerMeshCB));
	mesh->SetPerMeshBufferIndex(perMeshIndex);

	const auto meshTemplateIndex = static_cast<uint32_t>(mesh->GetPerMeshInstanceBufferOffset() / sizeof(PerMeshInstanceCB));
	{
		const uint32_t materialRow = overridePerMeshView
			? materialUse->materialRow : mesh->GetMesh()->GetPerMeshCBData().materialDataIndex;
		NoteMeshStreams(meshTemplateIndex, *mesh->GetMesh(), std::span<const uint32_t>(&materialRow, 1u));
	}
	if (activation.registered && m_store->TrackInstance(meshTemplateIndex, asset, activation.wasInactive)) {
		m_clodStreamingInstanceIndexByPtr[mesh] = meshTemplateIndex;
	}
	return true;
}

void MeshManager::RemoveMeshInstance(MeshInstance* mesh) {
	std::lock_guard publicationLock(m_store->AuthoringMutex());
	if (mesh->GetPerMeshInstanceBufferView() == nullptr) {
		return;
	}

	{
		std::lock_guard displacementLock(m_templateDisplacementMutex);
		m_templateDisplacement.RemoveTemplate(static_cast<uint32_t>(mesh->GetPerMeshInstanceBufferOffset() / sizeof(PerMeshInstanceCB)));
	}
	m_store->ReleaseTemplateRow(mesh->GetPerMeshInstanceBufferView());
	mesh->SetBufferViews(nullptr);
	m_store->AddActiveMeshlets(-static_cast<int64_t>(mesh->GetMesh()->GetCLodMeshletCount()));

	auto itLookup = m_clodStreamingInstanceIndexByPtr.find(mesh);
	if (itLookup != m_clodStreamingInstanceIndexByPtr.end()) {
		m_store->UntrackInstance(itLookup->second);
		m_clodStreamingInstanceIndexByPtr.erase(itLookup);
	}
}

namespace br::render {

	// Residency deltas waiting for the version in flight, and that version. Continuations
	// of that version reach this through a shared_ptr, not through the manager.
	struct GeometryResidencyPublication {
		std::mutex mutex;
		RendererStateRequestService* service = nullptr;
		std::vector<GeometryResidencyDelta> pending;
		std::shared_ptr<org::clod::PagePool> pagePool;
		std::shared_ptr<org::ResourceGroup> slabResources;
		std::uint64_t storageGeneration = 0;
		ArtifactVersionHandle version;
		std::uint64_t revision = 0;
		ArtifactAwaiter awaiter;
		bool inFlight = false;
	};

} // namespace br::render

namespace {

	// One version at a time: what arrives while it builds becomes the next version. The
	// caller holds the publication's mutex.
	void SubmitGeometryResidency(const std::shared_ptr<br::render::GeometryResidencyPublication>& publication) {
		auto& state = *publication;
		if (!state.service || state.pending.empty() || state.inFlight) return;

		auto input = std::make_shared<br::render::GeometryResidencyDeltaInput>();
		input->deltas = std::move(state.pending);
		state.pending.clear();
		input->pagePool = state.pagePool;
		input->slabResources = state.slabResources;
		input->storageGeneration = state.storageGeneration;

		std::vector<br::render::ArtifactRequirement> requirements;
		if (state.version) requirements.push_back(br::render::Exact(state.version));
		const auto revision = ++state.revision;
		std::shared_ptr<const br::render::GeometryResidencyDeltaInput> immutableInput = std::move(input);
		const auto result = state.service->Request(
			{ br::render::ArtifactKind::GeometryResidency, 1u, 0u }, revision,
			std::move(requirements),
			br::render::ArtifactPayload::Make<br::render::GeometryResidencyDeltaInput>(
				std::move(immutableInput)), revision);
		if (!result) {
			basic_telemetry::AddCounter("BasicRenderer.GeometryResidency.RequestRejected");
			return;
		}
		state.version = result.Handle();

		const auto finished = [publication] {
			std::lock_guard lock(publication->mutex);
			publication->inFlight = false;
			SubmitGeometryResidency(publication);
		};
		state.awaiter = state.service->AwaitExact(state.version, br::render::ArtifactReadiness::CpuReady,
			TaskLane::Streaming, TaskDomain::GraphPublication,
			[finished](const br::render::ArtifactSnapshot&) { finished(); },
			[finished](const br::render::ArtifactTermination&) { finished(); });
		state.inFlight = state.awaiter.subscription != 0;
	}

} // namespace

void MeshManager::SetRendererStateRequestService(br::render::RendererStateRequestService* service) {
	std::lock_guard lock(m_geometryResidencyPublicationMutex);
	if (m_geometryResidencyPublication) {
		std::lock_guard publicationLock(m_geometryResidencyPublication->mutex);
		m_geometryResidencyPublication->service = nullptr;
		m_geometryResidencyPublication->pending.clear();
	}
	m_geometryResidencyPublication = nullptr;
	m_rendererStateRequests = service;
	{
		std::lock_guard graphLock(m_geometryBufferGraphMutex);
		m_clodResidencyStorages = service
			? std::make_shared<br::render::CLodResidencyStorageDirectory>(*service) : nullptr;
		m_clodResidencyGates.clear();
	}
	if (service == nullptr) return;

	m_geometryResidencyPublication = std::make_shared<br::render::GeometryResidencyPublication>();
	m_geometryResidencyPublication->service = service;
	EnqueueGeometryResidencyDelta({ br::render::GeometryResidencyDeltaKind::Reset, {} });
}

void MeshManager::EnqueueGeometryResidencyDelta(br::render::GeometryResidencyDelta delta) {
	auto& publication = *m_geometryResidencyPublication;
	auto slabResources = GetCLodSlabResourceGroup();
	std::lock_guard lock(publication.mutex);
	publication.pagePool = m_store->GetCLodPagePoolShared();
	publication.slabResources = std::move(slabResources);
	publication.storageGeneration = m_store->DiskStreamingGeneration();
	publication.pending.push_back(std::move(delta));
	SubmitGeometryResidency(m_geometryResidencyPublication);
}

void MeshManager::SetRendererStateServices(br::render::RendererStateRequestService* service,
	std::shared_ptr<org::runtime::IUploadService> uploads, std::uint32_t framesInFlight) {
	SetRendererStateRequestService(service);
	if (!m_templatePrepareScope) {
		m_templatePrepareScope = org::clod::CLodTaskRunner().CreateScope("MeshManager::TemplatePrepare");
	}
	m_geometryUploadService = std::move(uploads);
	m_geometryFramesInFlight = (std::max)(framesInFlight, 1u);
	if (!service || !m_geometryUploadService || !m_graphBufferBindings.empty()) return;
	// The material records (palettes among them), then the store's tables: catalog variants 1-17, in the order of the cut.
	struct Definition {
		org::ResourceIdentifier identifier;
		std::shared_ptr<org::DynamicBuffer> buffer;
		std::uint64_t variant;
		std::uint32_t stride;
	};
	std::vector<Definition> definitions;
	definitions.push_back({ org::ResourceIdentifier{ Builtin::PerMeshBuffer }, m_perMeshBuffers, 1ull, uint32_t(sizeof(PerMeshCB)) });
	for (const org::clod::CLodStoreTable& table : m_store->PublishedTables()) {
		definitions.push_back({ table.identifier, table.buffer, table.catalogVariant, table.elementStride });
	}
	const auto source = br::render::PublishedStateSource::ProcessSource();
	for (const auto& [identifier, buffer, variant, stride] : definitions) {
		buffer->EnableVersionedGraphJournal();
		buffer->SetVersionedGraphMutationCallback([this] {
			m_geometryBufferGraphDirty.store(true, std::memory_order_release);
		});
		GraphBufferBinding binding{ identifier, buffer,
			{ br::render::ArtifactKind::BufferVersion, 0x47454f4255460000ull, variant },
			variant, stride, {}, service->VersionedBuffers().CreatePool("Published::" + identifier.ToString()) };
		buffer->SetVersionedGraphBackingPool(binding.backingPool);
		m_graphBufferBindings.push_back(std::move(binding));
		buffer->ReleaseECSEntity();
		m_graphBufferResolvers.emplace(identifier,
			std::make_shared<PublishedStateResourceResolver>(source,
				br::render::PublishedResourceKey{ br::render::PublishedFragmentKind::Geometry,
					br::render::PublishedResourceUsage::ShaderResource, 0, 0, variant }, buffer, true));
		buffer->SetVersionedGraphExclusive(true);
		// Keep the inert bootstrap wrapper advertised as a symbolic resource as
		// well as a resolver. Several CLOD setup passes mint handles before the
		// first manifest exists; graph-exclusive mode prevents this wrapper from
		// participating in legacy upload or backing-resize traversal.
	}
	(void)PublishDesiredBufferState();
}

bool MeshManager::RetireFailedBufferStateLocked() {
	const auto now = std::chrono::steady_clock::now();
	const auto readiness = [this](const br::render::ArtifactVersionHandle& handle) {
		return m_rendererStateRequests->Snapshot(handle.version).readiness;
	};
	const auto ended = [&](const br::render::ArtifactVersionHandle& handle) {
		return handle && br::render::StateBuildRetry::Ended(readiness(handle));
	};
	if (!ended(m_geometryBufferStateVersion)) {
		if (m_geometryBufferRetry.Failures() != 0 && m_geometryBufferStateVersion &&
			br::render::ArtifactReachedMilestone(readiness(m_geometryBufferStateVersion), br::render::ArtifactReadiness::GpuReady)) {
			m_geometryBufferRetry.Succeeded();
		}
		return m_geometryBufferRetry.WaitOver(now);
	}

	// The state may have failed because a version or a gate it depends on did.
	for (auto& binding : m_graphBufferBindings) {
		if (!ended(binding.submittedHandle)) continue;
		++binding.failedBuilds;
		binding.submittedVersion = {};
		binding.submittedHandle = {};
	}
	if (std::erase_if(m_clodResidencyGates, [&](const auto& gate) { return ended(gate.second); }) != 0) ++m_clodResidencyGateRevision;
	const auto delay = m_geometryBufferRetry.Failed(now);
	spdlog::warn("Geometry buffer state revision {} failed to build ({} in a row); building it again in {} ms",
		m_geometryBufferStateRevision, m_geometryBufferRetry.Failures(), delay.count());
	// Without a state, scene cuts wait for the next one instead of requiring the failed one.
	m_geometryBufferStateVersion = {};
	m_geometryBufferFingerprint = 0;
	m_geometryBufferGraphDirty.store(true, std::memory_order_release);
	return false;
}

std::uint64_t MeshManager::PublishDesiredBufferState() {
	if (!m_rendererStateRequests || !m_geometryUploadService || m_graphBufferBindings.empty()) return 0;
	// A GeometryBufferState is one publication cut, not fourteen independently
	// meaningful buffer snapshots. Static-template acceptance appends related
	// rows to several journals under this serialized acceptance lock. Capturing
	// between those appends can pair new indices with old group/segment tables
	// (or vice versa), which presents as valid pages rendering another asset's
	// geometry. This lock is confined to the off-thread authoring/publication
	// lane; render-side manager access remains lock-free and consumes only the
	// immutable published state.
	std::lock_guard publicationLock(m_store->AuthoringMutex());
	std::lock_guard lock(m_geometryBufferGraphMutex);
	if (!RetireFailedBufferStateLocked()) return m_geometryBufferStateRevision;
	if (!m_geometryBufferGraphDirty.exchange(false, std::memory_order_acq_rel)) return m_geometryBufferStateRevision;
	std::uint64_t coverage = 0;
	std::vector<br::render::ArtifactIntent> intents;
	std::vector<br::render::VersionedGpuBufferJournal::Capture> captures;
	captures.reserve(m_graphBufferBindings.size());
	std::uint64_t fingerprint = 1469598103934665603ull;
	for (auto& binding : m_graphBufferBindings) {
		auto capture = binding.buffer->CaptureVersionedGraphState();
		coverage += capture.writeSequence;
		const auto revision = binding.Revision(capture.writeSequence);
		fingerprint ^= revision + 0x9e3779b97f4a7c15ull + (fingerprint << 6u) + (fingerprint >> 2u);
		if (binding.submittedVersion.revision != revision) {
			auto input = std::make_shared<br::render::VersionedGpuBufferBuildInput>();
			input->uploadOwner = m_geometryUploadService;
			input->uploadService = input->uploadOwner.get();
			input->debugName = "Published::" + binding.identifier.ToString();
			input->writeSequence = capture.writeSequence;
			input->elementStride = binding.elementStride;
			input->elementCount = capture.elementCount;
			input->capacity = capture.capacity;
			input->tag = br::render::MakeVersionedBufferTag(br::render::PublishedFragmentKind::Geometry,
				br::render::PublishedResourceUsage::ShaderResource, binding.catalogVariant);
			input->previous = capture.previous;
			input->backingPool = binding.backingPool;
			input->writes = capture.writes;
			input->image = capture.image;
			input->journalBaseSequence = capture.journalBaseSequence;
			intents.push_back({ binding.key, revision, {},
				br::render::ArtifactPayload::Make<br::render::VersionedGpuBufferBuildInput>(std::move(input)),
				(revision << 8u) ^ binding.catalogVariant });
		}
		captures.push_back(std::move(capture));
	}
	if (!intents.empty()) {
		auto results = m_rendererStateRequests->SubmitLatestBatch(std::move(intents));
		std::size_t resultIndex = 0;
		for (std::size_t i = 0; i < m_graphBufferBindings.size(); ++i) {
			const auto revision = m_graphBufferBindings[i].Revision(captures[i].writeSequence);
			if (m_graphBufferBindings[i].submittedVersion.revision == revision) continue;
			if (resultIndex >= results.size() || !results[resultIndex]) {
				m_geometryBufferGraphDirty.store(true, std::memory_order_release);
				return m_geometryBufferStateRevision;
			}
			m_graphBufferBindings[i].submittedVersion = results[resultIndex].version;
			m_graphBufferBindings[i].submittedHandle = results[resultIndex++].Handle();
		}
	}
	if (fingerprint == m_geometryBufferFingerprint) return m_geometryBufferStateRevision;
	auto rootInput = std::make_shared<br::render::GeometryBufferStateBuildInput>();
	rootInput->coveredMutationSequence = coverage;
	std::vector<br::render::ArtifactRequirement> requirements;
	std::uint32_t clodGroupCount = 0;
	for (std::size_t i = 0; i < m_graphBufferBindings.size(); ++i) {
		const auto& binding = m_graphBufferBindings[i];
		const auto revision = binding.Revision(captures[i].writeSequence);
		rootInput->buffers.push_back({ binding.key, revision, binding.elementStride, binding.catalogVariant });
		requirements.push_back(br::render::Exact(binding.submittedVersion,
			br::render::ArtifactReadiness::GpuReady));
		if (binding.identifier == org::ResourceIdentifier{ org::clod::res::Groups }) {
			clodGroupCount = static_cast<std::uint32_t>(captures[i].elementCount);
		}
	}
	// Every group this cut's table references needs a published non-resident
	// bitset that covers it: the cut, and so every draw of those groups, waits for
	// a filled storage of sufficient capacity instead of reading past or into an
	// unfilled bitset. One gate per power-of-two capacity; each is immutable.
	if (clodGroupCount != 0u && m_clodResidencyStorages && m_clodResidencyStorages->HasProducer()) {
		const auto capacity = org::clod::CLodRoundUpCapacity(clodGroupCount);
		auto& gate = m_clodResidencyGates[capacity];
		if (!gate) {
			auto gateInput = std::make_shared<br::render::CLodResidencyCapacityGateInput>();
			gateInput->capacity = capacity;
			gateInput->directory = m_clodResidencyStorages;
			const auto gateResult = m_rendererStateRequests->Request(
				br::render::CLodResidencyCapacityGateAddress(capacity), m_clodResidencyGateRevision, {},
				br::render::ArtifactPayload::Make<br::render::CLodResidencyCapacityGateInput>(std::move(gateInput)),
				capacity);
			if (!gateResult) {
				m_clodResidencyGates.erase(capacity);
				m_geometryBufferGraphDirty.store(true, std::memory_order_release);
				return m_geometryBufferStateRevision;
			}
			gate = gateResult.Handle();
		}
		requirements.push_back(br::render::Exact(gate, br::render::ArtifactReadiness::CpuReady));
	}
	const auto result = m_rendererStateRequests->SubmitLatest({
		{ br::render::ArtifactKind::GeometryBufferState, 0, 0 }, ++m_geometryBufferStateRevision,
		std::move(requirements),
		br::render::ArtifactPayload::Make<br::render::GeometryBufferStateBuildInput>(std::move(rootInput)), fingerprint });
	if (!result) {
		--m_geometryBufferStateRevision;
		m_geometryBufferGraphDirty.store(true, std::memory_order_release);
		return m_geometryBufferStateRevision;
	}
	m_geometryBufferFingerprint = fingerprint;
	m_geometryBufferStateVersion = result.Handle();
	m_geometryBufferStateCoverage = coverage;
	return m_geometryBufferStateRevision;
}

std::uint64_t MeshManager::GeometryMutationSequence() const {
	// Bindings are fixed once renderer-state services are configured.
	std::uint64_t sequence = 0;
	for (const auto& binding : m_graphBufferBindings) sequence += binding.buffer->VersionedGraphWriteSequence();
	return sequence;
}

std::optional<br::render::ArtifactRequirement> MeshManager::DesiredBufferStateRequirement() const {
	std::uint64_t coverage = 0;
	return DesiredBufferStateRequirement(coverage);
}

std::optional<br::render::ArtifactRequirement> MeshManager::DesiredBufferStateRequirement(std::uint64_t& coverage) const {
	std::lock_guard lock(m_geometryBufferGraphMutex);
	coverage = m_geometryBufferStateCoverage;
	if (!m_geometryBufferStateVersion) return std::nullopt;
	return br::render::Exact(m_geometryBufferStateVersion,
		br::render::ArtifactReadiness::GpuReady);
}

std::optional<br::render::ArtifactVersionHandle> MeshManager::GeometryResidencyVersion() const {
	std::lock_guard lock(m_geometryResidencyPublicationMutex);
	if (!m_geometryResidencyPublication) return std::nullopt;
	std::lock_guard publicationLock(m_geometryResidencyPublication->mutex);
	if (!m_geometryResidencyPublication->version) return std::nullopt;
	return m_geometryResidencyPublication->version;
}

void MeshManager::PublishGeometryResidencyDelta(const org::clod::CLodStreamingDomainEvent& event) {
	if (event.kind == org::clod::CLodStreamingDomainEventKind::SharedMeshAdded) return;
	std::lock_guard lock(m_geometryResidencyPublicationMutex);
	if (!m_geometryResidencyPublication) return;

	br::render::GeometryResidencyDelta delta;
	switch (event.kind) {
	case org::clod::CLodStreamingDomainEventKind::ActiveRangeAdded:
		delta.kind = br::render::GeometryResidencyDeltaKind::AddOrReplace;
		break;
	case org::clod::CLodStreamingDomainEventKind::ActiveRangeRemoved:
		delta.kind = br::render::GeometryResidencyDeltaKind::Remove;
		break;
	case org::clod::CLodStreamingDomainEventKind::FullReset:
		delta.kind = br::render::GeometryResidencyDeltaKind::Reset;
		break;
	case org::clod::CLodStreamingDomainEventKind::SharedMeshAdded:
	case org::clod::CLodStreamingDomainEventKind::PartNamed:
	case org::clod::CLodStreamingDomainEventKind::PartLoaded:
	case org::clod::CLodStreamingDomainEventKind::PartFailed:
		return;
	}
	delta.range.groupsBase = event.groupsBase;
	delta.range.groupCount = event.groupCount;
	delta.range.maxTraversalDepth = event.maxTraversalDepth;
	auto baseRanges = std::make_shared<std::vector<std::pair<std::uint32_t, std::uint32_t>>>();
	baseRanges->reserve(event.baseRanges.size());
	for (const auto& range : event.baseRanges) {
		baseRanges->emplace_back(range.groupsBase, range.groupCount);
	}
	delta.range.baseRanges = std::move(baseRanges);
	EnqueueGeometryResidencyDelta(std::move(delta));
}

void MeshManager::UpdatePerMeshBuffer(std::unique_ptr<org::BufferView>& view, PerMeshCB& data) {
	if (!view || !view->GetBuffer()) {
		return;
	}
	view->GetBuffer()->UpdateView(view.get(), &data);
	NoteMaterialRecord(static_cast<uint32_t>(view->GetOffset() / sizeof(PerMeshCB)), data.materialDataIndex);
}

void MeshManager::NoteMaterialRecord(uint32_t record, uint32_t materialRow) {
	std::lock_guard lock(m_templateDisplacementMutex);
	br::render::BrTemplateDisplacement::ChangedRows changed;
	m_templateDisplacement.SetRecord(record, materialRow, changed);
	WriteTemplateRowsLocked(changed);
}

void MeshManager::WriteTemplateRowsLocked(const br::render::BrTemplateDisplacement::ChangedRows& rows) {
	for (const auto& [index, row] : rows) m_store->WriteTemplateRow(index, row);
}

bool MeshManager::SetMaterialDisplacementBounds(std::span<const std::pair<uint32_t, float>> bounds) {
	std::lock_guard lock(m_templateDisplacementMutex);
	br::render::BrTemplateDisplacement::ChangedRows changed;
	m_templateDisplacement.SetMaterialBounds(bounds, changed);
	WriteTemplateRowsLocked(changed);
	return !changed.empty();
}

float MeshManager::TemplateDisplacementBound(uint32_t meshTemplateIndex) const {
	std::lock_guard lock(m_templateDisplacementMutex);
	return m_templateDisplacement.TemplateBound(meshTemplateIndex);
}

std::shared_ptr<const std::vector<float>> MeshManager::SkinDisplacementBounds() const {
	std::lock_guard lock(m_templateDisplacementMutex);
	return m_templateDisplacement.SkinBounds();
}

void MeshManager::NoteVoxelMaterialRow(const Mesh& mesh, uint32_t materialRow) {
	const auto& asset = mesh.GetCLodAsset();
	bool voxels = asset && asset->VoxelPageCount() != 0u;
	if (asset && !voxels) {
		for (const auto& part : asset->ExternalParts()) voxels = PartHasVoxels(part, materialRow) || voxels;
	}
	if (voxels) br::render::NoteBrMaterialVoxelGeometryRows(std::span<const uint32_t>(&materialRow, 1u));
}

std::unique_ptr<org::BufferView> MeshManager::AllocatePerMeshOverrideBuffer(const PerMeshCB& data) {
	auto view = m_perMeshBuffers->AddData(&data, sizeof(PerMeshCB), sizeof(PerMeshCB));
	if (view) NoteMaterialRecord(static_cast<uint32_t>(view->GetOffset() / sizeof(PerMeshCB)), data.materialDataIndex);
	return view;
}

void MeshManager::ReleasePerMeshOverrideBuffer(std::unique_ptr<org::BufferView>& view) {
	if (view != nullptr) {
		m_perMeshBuffers->Deallocate(view.get());
		view.reset();
	}
}

void MeshManager::UpdatePerMeshInstanceBuffer(std::unique_ptr<org::BufferView>& view, PerMeshInstanceCB& data) {
	if (!view || !view->GetBuffer()) {
		return;
	}
	std::lock_guard lock(m_templateDisplacementMutex);
	m_templateDisplacement.SetTemplate(static_cast<uint32_t>(view->GetOffset() / sizeof(PerMeshInstanceCB)), data);
	view->GetBuffer()->UpdateView(view.get(), &data);
}

std::shared_ptr<org::Resource> MeshManager::ProvideResource(org::ResourceIdentifier const& key) {
	// Not operator[]: the graph build calls this, and it must not insert into the map.
	const auto it = m_resources.find(key);
	return it != m_resources.end() ? it->second : nullptr;
}

std::vector<org::ResourceIdentifier> MeshManager::GetSupportedKeys() {
	std::vector<org::ResourceIdentifier> keys;
	keys.reserve(m_resources.size());
	for (auto const& [key, _] : m_resources)
		keys.push_back(key);

	return keys;
}

std::shared_ptr<org::IResourceResolver> MeshManager::ProvideResolver(org::ResourceIdentifier const& key) {
	const auto it = m_graphBufferResolvers.find(key);
	return it != m_graphBufferResolvers.end() ? it->second : nullptr;
}

std::vector<org::ResourceIdentifier> MeshManager::GetSupportedResolverKeys() {
	std::vector<org::ResourceIdentifier> keys;
	keys.reserve(m_graphBufferResolvers.size());
	for (const auto& [key, _] : m_graphBufferResolvers) keys.push_back(key);
	return keys;
}

void MeshManager::AcknowledgePublishedBufferState(
	const std::shared_ptr<const br::render::PublishedRendererState>& published) {
	if (!published) return;
	const auto state = published->geometry.selectedState
		.Get<br::render::PublishedGeometryBufferState>();
	if (!state || state->versions.size() != m_graphBufferBindings.size()) return;
	for (std::size_t i = 0; i < m_graphBufferBindings.size(); ++i) {
		const auto& version = state->versions[i];
		if (!version) return;
		m_graphBufferBindings[i].buffer->AcknowledgeVersionedGraphState(version);
		if (m_rendererStateRequests) {
			br::render::AcknowledgePublishedVersion(m_graphBufferBindings[i].published, version,
				m_rendererStateRequests->VersionedBuffers());
		}
	}
}
