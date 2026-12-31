#include "Scene/Objects/ObjectManager.h"


#include <DirectXMath.h>

#include "Runtime/Resources/ResourceManager.h"
#include "BasicRenderer/Extensions/Buffers/LazyDynamicStructuredBuffer.h"
#include "BasicRenderer/Extensions/Buffers/DynamicBuffer.h"
#include "BasicRenderer/Extensions/Buffers/SortedUnsignedIntBuffer.h"
#include "BasicRenderer/Assets/Geometry/MeshInstance.h"
#include "BasicRenderer/Scene/Animation/Skeleton.h"
#include "Utilities/MathUtils.h"
#include "../shaders/Common/defines.h"
#include "../../../generated/BuiltinResources.h"
#include "BasicRenderer/Assets/Material.h"
#include "BasicRenderer/Pipeline/MeshDrawWorkload.h"
#include "Scene/Objects/IndirectStateArtifacts.h"
#include "Scene/Objects/ObjectBufferStateArtifacts.h"
#include "Scene/Objects/StaticShadowBounds.h"
#include <BasicRenderer/Streaming/PublishedRendererState.h>
#include <BasicRenderer/Streaming/RendererStateRequestService.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>
#include <BasicRenderer/Extensions/Resources/PublishedStateResourceResolver.h>
#include <BasicRenderer/Extensions/ResourceComponent.h>
#include "Scene/ECS/RendererECSManager.h"
#include "Render/MemoryIntrospectionAPI.h"
#include <BasicTelemetry/Tracy.h>

#include <chrono>
#include <algorithm>
#include <bit>
#include <cassert>
#include <cmath>
#include <limits>
#include <span>
#include <meshoptimizer.h>
#include <spdlog/spdlog.h>

namespace {

// A skinned placement's stable identity: the wind breaks ties of priority with it and finds last frame's state by it, so the
// parts of one object have one each.
std::uint32_t SkinnedPlacementStableID(std::uint64_t stableGroupID, std::uint32_t transformIndex)
{
	return static_cast<std::uint32_t>((stableGroupID ^ (stableGroupID >> 32u)) * 747796405u + transformIndex * 2891336453u);
}

// The wind's phase of a skinned placement. The parts of one object (a tree's trunk and foliage) are groups of their own and must
// sway together, so it comes from the group they are parts of.
std::uint32_t SkinnedPlacementPhaseSeed(std::uint64_t sourceGroupID, std::uint64_t stableGroupID, std::uint32_t transformIndex)
{
	return SkinnedPlacementStableID(sourceGroupID != 0 ? sourceGroupID : stableGroupID, transformIndex);
}

org::clod::BoundingSphere FitBoundingSpheres(std::span<const org::clod::BoundingSphere> spheres)
{
	org::clod::BoundingSphere result{};
	if (spheres.empty()) return result;
	const meshopt_Bounds fitted = meshopt_computeSphereBounds(
		&spheres.front().sphere.x,
		spheres.size(),
		sizeof(org::clod::BoundingSphere),
		&spheres.front().sphere.w,
		sizeof(org::clod::BoundingSphere));
	result.sphere = DirectX::XMFLOAT4(
		fitted.center[0], fitted.center[1], fitted.center[2],
		fitted.radius * (1.0f + 1.0e-5f));
	return result;
}

// The templates of one object that the same skeletons pose.
struct SkinnedAssembly {
	br::render::SkinnedAssemblySlots slots;
	std::vector<std::vector<org::clod::BoundingSphere>> components; // by slot, of every template
	std::vector<org::clod::BoundingSphere> bounds;                  // by slot
	org::clod::BoundingSphere whole{};
	float scale = 1.0f;
};

void AddSkinnedTemplate(std::vector<SkinnedAssembly>& assemblies, const br::render::SkinnedAssemblySlots& slots,
	const org::clod::BoundingSphere& bounds, float scale)
{
	if (!slots || slots->empty()) return;
	auto found = std::ranges::find_if(assemblies, [&](const SkinnedAssembly& assembly) { return br::render::SameSkeletons(assembly.slots, slots); });
	if (found == assemblies.end()) {
		found = assemblies.insert(assemblies.end(), SkinnedAssembly{ .slots = slots, .components{}, .bounds{}, .scale = scale });
		found->components.resize(slots->size());
	}
	found->scale = (std::max)(found->scale, scale);
	for (std::size_t slot = 0; slot < slots->size(); ++slot) {
		const org::clod::BoundingSphere& own = (*slots)[slot].bounds;
		found->components[slot].push_back(own.sphere.w > 0.0f ? own : bounds);
	}
}

// The skeletons of an instance when procedural wind moves one of them, else null.
br::render::SkinnedAssemblySlots WindSlotsOf(const MeshInstance& instance)
{
	const br::render::SkinnedAssemblySlots& slots = instance.GetSkeletonSlots();
	return slots && std::ranges::any_of(*slots, [](const br::render::SkinnedAssemblySlot& slot) { return slot.windSkeleton != nullptr; }) ? slots : nullptr;
}

void FitSkinnedAssemblies(std::vector<SkinnedAssembly>& assemblies)
{
	for (SkinnedAssembly& assembly : assemblies) {
		for (const auto& components : assembly.components) assembly.bounds.push_back(FitBoundingSpheres(components));
		assembly.whole = assembly.bounds.size() == 1u ? assembly.bounds.front() : FitBoundingSpheres(assembly.bounds);
	}
}

const SkinnedAssembly* FindSkinnedAssembly(std::span<const SkinnedAssembly> assemblies, const br::render::SkinnedAssemblySlots& slots)
{
	if (!slots || slots->empty()) return nullptr;
	const auto found = std::ranges::find_if(assemblies, [&](const SkinnedAssembly& assembly) { return br::render::SameSkeletons(assembly.slots, slots); });
	return found != assemblies.end() ? &*found : nullptr;
}

// The record of one of the assembly's skeletons in the object's `localTransformIndex`-th placement. The first slot has the identity and
// the phase of the object, so that an object with one skeleton is one record of it.
SkinnedAssemblyPlacementGPU SkinnedPlacementOf(const SkinnedAssembly& assembly, std::uint32_t slot, std::uint32_t instanceTransformIndex,
	std::uint64_t sourceGroupID, std::uint64_t stableGroupID, std::uint32_t localTransformIndex)
{
	const std::uint32_t slotSeed = slot * 0x9E3779B1u;
	SkinnedAssemblyPlacementGPU placement{};
	placement.instanceTransformIndex = instanceTransformIndex;
	placement.skinningTypeSlot = (*assembly.slots)[slot].typeSlot;
	placement.stableSceneID = SkinnedPlacementStableID(stableGroupID, localTransformIndex) ^ slotSeed;
	placement.phaseSeed = SkinnedPlacementPhaseSeed(sourceGroupID, stableGroupID, localTransformIndex) ^ slotSeed;
	placement.localBoundingSphere = assembly.bounds[slot].sphere;
	placement.boundsScale = assembly.scale;
	placement.slotTransformIndex = (*assembly.slots)[slot].transformIndex;
	placement.slotCount = slot == 0u ? static_cast<std::uint32_t>(assembly.slots->size()) : 0u;
	return placement;
}

size_t ReserveBytesWithStaticImportHeadroom(size_t requestedBytes, size_t minimumHeadroomBytes) {
	if (requestedBytes == 0) {
		return 0;
	}
	return requestedBytes + (std::max)(requestedBytes, minimumHeadroomBytes);
}

DirectX::XMFLOAT4X4 ComputeNormalMatrixStorage(const DirectX::XMMATRIX& modelMatrix) {
	const DirectX::XMMATRIX upperLeft3x3 = DirectX::XMMatrixSet(
		DirectX::XMVectorGetX(modelMatrix.r[0]), DirectX::XMVectorGetY(modelMatrix.r[0]), DirectX::XMVectorGetZ(modelMatrix.r[0]), 0.0f,
		DirectX::XMVectorGetX(modelMatrix.r[1]), DirectX::XMVectorGetY(modelMatrix.r[1]), DirectX::XMVectorGetZ(modelMatrix.r[1]), 0.0f,
		DirectX::XMVectorGetX(modelMatrix.r[2]), DirectX::XMVectorGetY(modelMatrix.r[2]), DirectX::XMVectorGetZ(modelMatrix.r[2]), 0.0f,
		0.0f, 0.0f, 0.0f, 1.0f);
	DirectX::XMFLOAT4X4 stored{};
	DirectX::XMStoreFloat4x4(&stored, DirectX::XMMatrixTranspose(DirectX::XMMatrixInverse(nullptr, upperLeft3x3)));
	return stored;
}

Components::ObjectDrawInfo::BufferRange ToBufferRange(const org::DynamicBuffer::PagedAllocation& page) {
	return Components::ObjectDrawInfo::BufferRange{
		page.offset,
		page.allocationSize,
		page.stride,
		page.allocationSize != 0 && page.stride != 0 ? page.allocationSize / page.stride : 0
	};
}

std::size_t SumCounts(const std::vector<std::size_t>& counts) {
	std::size_t total = 0;
	for (const auto count : counts) {
		total += count;
	}
	return total;
}

void ResetPreparedStaticGroupsPlanForReuse(br::render::PreparedStaticGroupsBulkPlan& plan)
{
	plan.transformRows = 0;
	plan.drawRecords = 0;
	plan.preparedBytes = 0;
	plan.prepareUs = 0;
	plan.transformBuildUs = 0;
	plan.workloadBuildUs = 0;
	plan.drawRecordBuildUs = 0;
}

void ResetStaticImportBuildBatchForReuse(br::render::StaticImportBuildBatch& build)
{
	ResetPreparedStaticGroupsPlanForReuse(build.prepared);
	build.transformCounts.clear();
	build.drawRecordCounts.clear();
	build.activeReserveCounts.clear();
	build.drawRecords = 0;
	build.activeInsertIndices = 0;
	build.preparedBytes = 0;
	build.buildUs = 0;
	build.finalized = false;
}

br::render::StaticImportBuildBatch AcquireStaticImportBuildScratch()
{
	return {};
}

void RetireStaticImportBuildScratch(br::render::StaticImportBuildBatch& build) {
	ResetStaticImportBuildBatchForReuse(build);
}

void AppendActiveDrawSetRemoval(
	Components::ObjectDrawInfo& drawInfo,
	const DrawWorkloadKey& workloadKey,
	unsigned int drawRecordIndex)
{
	for (auto& bucket : drawInfo.activeDrawSetRemovals) {
		if (bucket.workloadKey == workloadKey) {
			bucket.indices.push_back(drawRecordIndex);
			return;
		}
	}
	auto& bucket = drawInfo.activeDrawSetRemovals.emplace_back();
	bucket.workloadKey = workloadKey;
	bucket.indices.push_back(drawRecordIndex);
}

std::vector<DrawWorkloadKey> ResolveStaticTemplateWorkloadKeys(const br::render::StaticMeshTemplateRef& meshTemplate)
{
	if (!meshTemplate.workloadKeys.empty()) {
		return meshTemplate.workloadKeys;
	}

	std::vector<DrawWorkloadKey> workloadKeys;
	if (!meshTemplate.mesh || !meshTemplate.material) {
		return workloadKeys;
	}

	ForEachMeshDrawWorkload(*meshTemplate.mesh, *meshTemplate.material, [&](const DrawWorkloadKey& workloadKey) {
		workloadKeys.push_back(workloadKey);
	});
	return workloadKeys;
}

std::vector<DrawWorkloadKey> ResolveStaticTemplateWorkloadKeys(const br::render::PreparedStaticMeshTemplateRef& meshTemplate)
{
	const auto keys = meshTemplate.WorkloadKeys();
	return { keys.begin(), keys.end() };
}

void BuildPreparedStaticGroupWorkloadRoutes(br::render::PreparedStaticGroupInfo& group)
{
	const auto meshTemplates = group.MeshTemplates();
	group.uniqueWorkloadKeys.clear();
	group.workloadRouteIndices.clear();
	group.workloadRouteRanges.clear();
	group.workloadRouteOccurrences.clear();
	group.mappedUniqueWorkloadKeys = {};
	group.mappedWorkloadRouteIndices = {};
	group.mappedWorkloadRouteRanges = {};
	group.mappedWorkloadRouteOccurrences = {};
	group.workloadRouteRanges.reserve(meshTemplates.size());
	for (std::size_t templateIndex = 0; templateIndex < meshTemplates.size(); ++templateIndex) {
		const auto keys = templateIndex < group.workloadKeysByMeshTemplate.size()
			? std::span<const DrawWorkloadKey>{ group.workloadKeysByMeshTemplate[templateIndex] }
			: meshTemplates[templateIndex].WorkloadKeys();
		const auto first = group.workloadRouteIndices.size();
		for (const auto& key : keys) {
			auto found = std::ranges::find(group.uniqueWorkloadKeys, key);
			std::size_t routeIndex = 0;
			if (found == group.uniqueWorkloadKeys.end()) {
				routeIndex = group.uniqueWorkloadKeys.size();
				group.uniqueWorkloadKeys.push_back(key);
				group.workloadRouteOccurrences.push_back(0u);
			} else {
				routeIndex = static_cast<std::size_t>(
					std::distance(group.uniqueWorkloadKeys.begin(), found));
			}
			group.workloadRouteIndices.push_back(static_cast<std::uint32_t>(routeIndex));
			++group.workloadRouteOccurrences[routeIndex];
		}
		group.workloadRouteRanges.push_back({
			.first = static_cast<std::uint32_t>(first),
			.count = static_cast<std::uint32_t>(group.workloadRouteIndices.size() - first) });
	}
}

void PrepareStaticGroupsBulkPlanInPlace(
	br::render::PreparedStaticGroupsBulkPlan& plan,
	const std::vector<br::render::StaticGroupBuildInfo>& groups)
{
	ResetPreparedStaticGroupsPlanForReuse(plan);
	if (groups.empty()) {
		plan.groups.clear();
		return;
	}

	const auto prepareBegin = std::chrono::steady_clock::now();
	plan.groups.resize(groups.size());

	const auto transformBuildBegin = std::chrono::steady_clock::now();
	for (std::size_t groupIndex = 0; groupIndex < groups.size(); ++groupIndex) {
		const auto& group = groups[groupIndex];
		auto& prepared = plan.groups[groupIndex];
		prepared.stableGroupID = group.stableGroupID;
		prepared.sourceGroupID = group.sourceGroupID;
		prepared.allocationScopeID = group.allocationScopeID;
		prepared.meshTemplates.clear();
		prepared.perObjectCBs.clear();
		prepared.normalMatrices.clear();
		prepared.workloadKeysByMeshTemplate.clear();
		prepared.uniqueWorkloadKeys.clear();
		prepared.workloadRouteIndices.clear();
		prepared.workloadRouteRanges.clear();
		prepared.workloadRouteOccurrences.clear();
		prepared.mappedUniqueWorkloadKeys = {};
		prepared.mappedWorkloadRouteIndices = {};
		prepared.mappedWorkloadRouteRanges = {};
		prepared.mappedWorkloadRouteOccurrences = {};
		prepared.mappedPerObjectCBs = {};
		prepared.mappedNormalMatrices = {};
		prepared.mappedMeshTemplates = {};
		prepared.mappedRecipeOwner.reset();
		prepared.mappedTemplateOwner.reset();
		prepared.mappedRecipeSemantics = false;
		prepared.meshTemplates.reserve(group.meshTemplates.size());
		for (const auto& meshTemplate : group.meshTemplates) {
			auto& preparedTemplate = prepared.meshTemplates.emplace_back();
			preparedTemplate.meshTemplateIndex = meshTemplate.meshTemplateIndex;
			preparedTemplate.meshIdentity = meshTemplate.mesh ? meshTemplate.mesh->GetGlobalID() : 0u;
			preparedTemplate.skinnedAssemblySlots = meshTemplate.skinnedAssemblySlots;
			preparedTemplate.skinnedAssemblyBounds = meshTemplate.skinnedAssemblyBounds;
			preparedTemplate.skinnedBoundsScale = meshTemplate.skinnedBoundsScale;
			preparedTemplate.workloadKeys = ResolveStaticTemplateWorkloadKeys(meshTemplate);
		}
		prepared.perObjectCBs.reserve(group.instanceTransforms.size());
		prepared.normalMatrices.reserve(group.instanceTransforms.size());
		prepared.workloadKeysByMeshTemplate.reserve(prepared.meshTemplates.size());

		for (const auto& matrix : group.instanceTransforms) {
			PerObjectCB perObject{};
			perObject.modelMatrix = matrix;
			perObject.prevModelMatrix = matrix;
			perObject.modelInverseMatrix = DirectX::XMMatrixInverse(nullptr, matrix);
			const auto determinant = DirectX::XMMatrixDeterminant(matrix);
			perObject.objectFlags = (DirectX::XMVectorGetX(determinant) < 0.0f) ? OBJECT_FLAG_REVERSE_WINDING : 0u;
			prepared.perObjectCBs.push_back(perObject);
			prepared.normalMatrices.push_back(ComputeNormalMatrixStorage(matrix));
		}

		plan.transformRows += prepared.perObjectCBs.size();
		plan.drawRecords += prepared.perObjectCBs.size() * prepared.meshTemplates.size();
		plan.preparedBytes += prepared.perObjectCBs.size() * sizeof(PerObjectCB);
		plan.preparedBytes += prepared.perObjectCBs.size() * sizeof(DirectX::XMFLOAT4X4);
		plan.preparedBytes += prepared.perObjectCBs.size() * prepared.meshTemplates.size() * sizeof(InstanceDrawRecordCB);
	}
	plan.transformBuildUs = static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - transformBuildBegin).count());

	const auto workloadBuildBegin = std::chrono::steady_clock::now();
	for (auto& prepared : plan.groups) {
		for (const auto& meshTemplate : prepared.meshTemplates) {
			prepared.workloadKeysByMeshTemplate.push_back(ResolveStaticTemplateWorkloadKeys(meshTemplate));
		}
		BuildPreparedStaticGroupWorkloadRoutes(prepared);
	}
	plan.workloadBuildUs = static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - workloadBuildBegin).count());
	plan.prepareUs = static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - prepareBegin).count());
}

}

ObjectManager::ObjectManager() {
	m_visibilityGenerationJournal.Initialize({}, 0, 0);
	auto& resourceManager = ::ResourceManager::GetInstance();
	m_perObjectBuffers = org::DynamicBuffer::CreateShared(sizeof(PerObjectCB), 10000, "perObjectBuffers<PerObjectCB>");
	m_perInstanceTransformBuffers = org::DynamicBuffer::CreateShared(sizeof(PerInstanceTransformCB), 10000, "perInstanceTransformBuffers<PerInstanceTransformCB>");
	m_instanceDrawRecordBuffers = org::DynamicBuffer::CreateShared(sizeof(InstanceDrawRecordCB), 10000, "instanceDrawRecordBuffers<InstanceDrawRecordCB>");
	m_skinnedAssemblyPlacements = DynamicStructuredBuffer<SkinnedAssemblyPlacementGPU>::CreateShared(1024, "skinnedAssemblyPlacements");
	m_activeSkinnedAssemblyPlacements = SortedUnsignedIntBuffer::CreateActiveDrawSetShared(1024, "activeSkinnedAssemblyPlacements");
	m_publishedSkinnedPlacementRecords =
		std::make_shared<const std::vector<SkinnedAssemblyPlacementGPU>>();
	m_publishedActiveSkinnedPlacementEntries =
		std::make_shared<const std::vector<br::render::PublishedActiveSkinnedPlacement>>();
	m_masterIndirectCommandsBuffer = org::DynamicBuffer::CreateShared(sizeof(DispatchMeshIndirectCommand), 10000, "masterIndirectCommandsBuffer<IndirectCommand>");

	m_normalMatrixBuffer = org::DynamicBuffer::CreateShared(sizeof(DirectX::XMFLOAT4X4), 10000, "normalMatrixBuffer");

	org::memory::SetResourceUsageHint(*m_perObjectBuffers, "PerMesh, PerMeshInstance, PerObject");
	org::memory::SetResourceUsageHint(*m_perInstanceTransformBuffers, "PerMesh, InstanceDrawRecord, PerInstanceTransform");
	org::memory::SetResourceUsageHint(*m_instanceDrawRecordBuffers, "PerMesh, InstanceDrawRecord, PerInstanceTransform");
	org::memory::SetResourceUsageHint(*m_normalMatrixBuffer, "PerMesh, PerMeshInstance, PerObject");

	org::memory::SetResourceUsageHint(*m_masterIndirectCommandsBuffer, "Indirect command buffers");

	m_resources[Builtin::PerObjectBuffer] = m_perObjectBuffers;
	m_resources[Builtin::PerInstanceTransformBuffer] = m_perInstanceTransformBuffers;
	m_resources[Builtin::InstanceDrawRecordBuffer] = m_instanceDrawRecordBuffers;
	m_resources[Builtin::SkinnedAssemblyPlacements] = m_skinnedAssemblyPlacements;
	m_resources[Builtin::ActiveSkinnedAssemblyPlacements] = m_activeSkinnedAssemblyPlacements;
	m_resources[Builtin::NormalMatrixBuffer] = m_normalMatrixBuffer;
	m_resources[Builtin::IndirectCommandBuffers::Master] = m_masterIndirectCommandsBuffer;

	StartDeferredRetireWorker();
	StartActiveDrawSetCompactionWorker();
}

ObjectManager::~ObjectManager() {
	StopActiveDrawSetCompactionWorker();
	StopDeferredRetireWorker();
	for (auto& binding : m_graphBufferBindings) {
		if (binding.buffer) binding.buffer->SetVersionedGraphMutationCallback({});
	}
	for (auto& [_, buffer] : m_activeDrawSetIndices) {
		if (buffer) buffer->SetActiveMutationCallback({});
	}
}

template <class Fn>
void ForEachActiveDrawSetRemoval(
	const br::render::StaticObjectRemovalPayload& payload,
	Fn&& fn)
{
	if (const auto& storage = payload.sharedActiveDrawSetRemovals) {
		const auto rangeEnd = (std::min)(
			storage->ranges.size(),
			static_cast<std::size_t>(payload.firstActiveDrawSetRemovalRange) +
				payload.activeDrawSetRemovalRangeCount);
		for (std::size_t rangeIndex = payload.firstActiveDrawSetRemovalRange;
			rangeIndex < rangeEnd; ++rangeIndex) {
			const auto& range = storage->ranges[rangeIndex];
			if (range.workloadSlot >= storage->workloadKeys.size()) {
				continue;
			}
			const auto indexEnd = (std::min)(
				storage->nextIndex,
				static_cast<std::size_t>(range.firstIndex) + range.indexCount);
			if (range.firstIndex < indexEnd) {
				fn(storage->workloadKeys[range.workloadSlot], std::span<const std::uint32_t>(
					storage->indices.get() + range.firstIndex,
					indexEnd - range.firstIndex));
			}
		}
	}
	for (const auto& bucket : payload.activeDrawSetRemovals) {
		fn(bucket.workloadKey, std::span<const std::uint32_t>{ bucket.indices });
	}
}

// The spheres a group's payload keeps: enough to tell the ends of a cell apart, few enough to keep for every resident group.
constexpr std::size_t kShadowSpheresPerGroup = 8;

// Fills in what a group casts shadows with (StaticObjectRemovalPayload::shadowSpheres). templateSphere gives a mesh template's
// object-space sphere.
template <class TemplateSphere>
void CollectGroupShadowSpheres(const br::render::PreparedStaticGroupInfo& group, TemplateSphere&& templateSphere,
	br::render::StaticObjectRemovalPayload& payload)
{
	static const RenderPhase shadowPhase(Engine::Primary::ShadowMapsPass);
	const auto workloadKeys = group.UniqueWorkloadKeys();
	const auto routeIndices = group.WorkloadRouteIndices();
	const auto routeRanges = group.WorkloadRouteRanges();
	const auto meshTemplates = group.MeshTemplates();
	std::vector<DirectX::XMFLOAT4> objectSpheres;
	for (std::size_t i = 0; i < meshTemplates.size() && i < routeRanges.size(); ++i) {
		const auto routes = routeIndices.subspan(routeRanges[i].first, routeRanges[i].count);
		if (std::ranges::none_of(routes, [&](const std::uint32_t route) {
				return route < workloadKeys.size() && workloadKeys[route].renderPhase == shadowPhase;
			})) continue;
		objectSpheres.push_back(templateSphere(meshTemplates[i]));
		payload.shadowMeshTemplates.push_back(meshTemplates[i].meshTemplateIndex);
	}
	if (objectSpheres.empty()) return;
	const DirectX::XMFLOAT4 objectSphere = br::render::EnclosingSphere(objectSpheres);
	for (const PerObjectCB& object : group.PerObjectRows()) {
		if ((object.objectFlags & OBJECT_FLAG_SKIP_SHADOW_PASS) != 0u) continue;
		const DirectX::XMMATRIX& model = object.modelMatrix;
		const float scale = std::sqrt((std::max)({ DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(model.r[0])),
			DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(model.r[1])), DirectX::XMVectorGetX(DirectX::XMVector3LengthSq(model.r[2])) }));
		DirectX::XMFLOAT4 sphere{};
		DirectX::XMStoreFloat4(&sphere, DirectX::XMVector3Transform(
			DirectX::XMVectorSet(objectSphere.x, objectSphere.y, objectSphere.z, 1.0f), model));
		sphere.w = objectSphere.w * scale;
		payload.shadowSpheres.push_back(sphere);
		payload.shadowMaxScale = (std::max)(payload.shadowMaxScale, scale);
	}
	br::render::MergeShadowBounds(payload.shadowSpheres, kShadowSpheresPerGroup);
	payload.shadowSpheres.shrink_to_fit();
}

size_t CapacityHintBytes(size_t rows, size_t stride, size_t minimumHeadroomBytes) {
	if (rows == 0 || stride == 0) {
		return 0;
	}
	const auto proportionalHeadroomRows = rows / 4u;
	const auto minimumHeadroomRows = minimumHeadroomBytes / stride +
		(minimumHeadroomBytes % stride != 0 ? 1u : 0u);
	const auto headroomRows = (std::max)(proportionalHeadroomRows, minimumHeadroomRows);
	if (rows > (std::numeric_limits<size_t>::max)() - headroomRows) {
		return (std::numeric_limits<size_t>::max)();
	}
	const auto hintedRows = rows + headroomRows;
	const auto maximumPowerOfTwo = size_t{ 1 } <<
		((std::numeric_limits<size_t>::digits) - 1u);
	const auto capacityRows = hintedRows > maximumPowerOfTwo
		? hintedRows : std::bit_ceil(hintedRows);
	if (capacityRows > (std::numeric_limits<size_t>::max)() / stride) {
		return (std::numeric_limits<size_t>::max)();
	}
	// Quantize exactly once in element space. The builder's element-space
	// bit_ceil is then idempotent, avoiding both incremental journal revisions
	// and byte-space/element-space double rounding.
	return capacityRows * stride;
}

void ObjectManager::StartDeferredRetireWorker() {
	m_deferredRetireStop.store(false, std::memory_order_release);
	m_deferredRetireScope = TaskSchedulerManager::GetInstance().CreateScope("ObjectManager::DeferredRetire");
	m_desiredPublishScope = TaskSchedulerManager::GetInstance().CreateScope("ObjectManager::DesiredPublish");
}

void ObjectManager::SetRendererStateServices(
	br::render::RendererStateRequestService* requests,
	std::shared_ptr<org::runtime::IUploadService> uploads, std::uint32_t framesInFlight) {
	m_rendererStateRequests = requests;
	m_uploadService = std::move(uploads);
	m_graphFramesInFlight = (std::max)(framesInFlight, 1u);
	if (requests && !m_residentGeometryCoverage) {
		m_residentGeometryCoverage = std::make_shared<br::render::ResidentGeometryCoverage>(
			requests->MakeSuspensionNotifier());
	}
	if (!requests || !m_uploadService || !m_graphBufferBindings.empty()) return;

	const std::array definitions{
		std::tuple{ org::ResourceIdentifier{ Builtin::PerObjectBuffer }, m_perObjectBuffers,
			br::render::kObjectPerObjectVariant, static_cast<std::uint32_t>(sizeof(PerObjectCB)) },
		std::tuple{ org::ResourceIdentifier{ Builtin::PerInstanceTransformBuffer }, m_perInstanceTransformBuffers,
			br::render::kObjectInstanceTransformVariant, static_cast<std::uint32_t>(sizeof(PerInstanceTransformCB)) },
		std::tuple{ org::ResourceIdentifier{ Builtin::InstanceDrawRecordBuffer }, m_instanceDrawRecordBuffers,
			br::render::kObjectDrawRecordVariant, static_cast<std::uint32_t>(sizeof(InstanceDrawRecordCB)) },
		std::tuple{ org::ResourceIdentifier{ Builtin::NormalMatrixBuffer }, m_normalMatrixBuffer,
			br::render::kObjectNormalMatrixVariant, static_cast<std::uint32_t>(sizeof(DirectX::XMFLOAT4X4)) }
	};
	const auto source = br::render::PublishedStateSource::ProcessSource();
	for (const auto& [identifier, buffer, variant, stride] : definitions) {
		buffer->EnableVersionedGraphJournal();
		buffer->SetVersionedGraphMutationCallback([this] {
			m_objectBufferGraphDirty.store(true, std::memory_order_release);
		});
		GraphBufferBinding binding{};
		binding.identifier = identifier;
		binding.buffer = buffer;
		binding.key = { br::render::ArtifactKind::BufferVersion, 0x4f424a4255460000ull, variant };
		binding.catalogVariant = variant;
		binding.elementStride = stride;
		binding.backingPool = requests->VersionedBuffers().CreatePool("Published::" + identifier.ToString());
		buffer->SetVersionedGraphBackingPool(binding.backingPool);
		m_graphBufferBindings.push_back(std::move(binding));
		buffer->ReleaseECSEntity();
		m_graphBufferResolvers.emplace(identifier,
			std::make_shared<PublishedStateResourceResolver>(source,
				br::render::PublishedResourceKey{
					br::render::PublishedFragmentKind::DrawRecords,
					br::render::PublishedResourceUsage::ShaderResource, 0, 0, variant },
				buffer, true));
		buffer->SetVersionedGraphExclusive(true);
		m_resources.erase(identifier);
	}
	m_visibilityGenerationBackingPool =
		requests->VersionedBuffers().CreatePool("Published::DrawRecordVisibilityGeneration");
	m_skinnedPlacementBackingPool = requests->VersionedBuffers().CreatePool("Published::SkinnedAssemblyPlacements");
	m_activeSkinnedPlacementBackingPool =
		requests->VersionedBuffers().CreatePool("Published::ActiveSkinnedAssemblyPlacements");
	m_visibilityGenerationJournal.SetBackingPool(m_visibilityGenerationBackingPool);
	m_skinnedPlacementJournal.SetBackingPool(m_skinnedPlacementBackingPool);
	m_activeSkinnedPlacementJournal.SetBackingPool(m_activeSkinnedPlacementBackingPool);
	PublishSkinnedPlacementSourceVersionLocked();
	const auto registerPlacementResolver = [&](org::ResourceIdentifier identifier, std::uint64_t variant,
		const std::shared_ptr<org::Resource>& bootstrap) {
		m_graphBufferResolvers.emplace(identifier,
			std::make_shared<PublishedStateResourceResolver>(source,
				br::render::PublishedResourceKey{
					br::render::PublishedFragmentKind::DrawRecords,
					br::render::PublishedResourceUsage::ShaderResource, 0, 0, variant },
				bootstrap));
		m_resources.erase(identifier);
	};
	registerPlacementResolver(Builtin::SkinnedAssemblyPlacements,
		br::render::kObjectSkinnedPlacementVariant, m_skinnedAssemblyPlacements);
	registerPlacementResolver(Builtin::ActiveSkinnedAssemblyPlacements,
		br::render::kObjectActiveSkinnedPlacementVariant, m_activeSkinnedAssemblyPlacements);
	// Establish the initial immutable cut before the renderer begins consuming
	// graph state. No mutation can race service initialization.
	SealDesiredBufferStateLocked();
}

std::uint64_t ObjectManager::SealDesiredBufferStateLocked() {
	if (!m_objectBufferGraphDirty.exchange(false, std::memory_order_acq_rel)) {
		return m_objectBufferSnapshotGeneration;
	}
	auto& cut = m_objectBufferSnapshotMailbox.ProducerValue();
	cut.buffers.clear();
	cut.buffers.reserve(m_graphBufferBindings.size());
	cut.fingerprint = 1469598103934665603ull;
	for (const auto& binding : m_graphBufferBindings) {
		cut.buffers.push_back(binding.buffer->CaptureVersionedGraphState());
		const auto revision = (std::max<std::uint64_t>)(cut.buffers.back().writeSequence, 1u);
		cut.fingerprint ^= revision + 0x9e3779b97f4a7c15ull +
			(cut.fingerprint << 6u) + (cut.fingerprint >> 2u);
	}
	cut.visibility = m_visibilityGenerationJournal.CaptureDesired();
	cut.skinnedPlacements = m_skinnedPlacementJournal.CaptureDesired();
	cut.activeSkinnedPlacements = m_activeSkinnedPlacementJournal.CaptureDesired();
	cut.coveredMutationGeneration =
		m_objectBufferMutationGeneration.load(std::memory_order_acquire);
	cut.requiredGeometryCoverage = m_requiredGeometryCoverage;
	cut.placementRecords = m_publishedSkinnedPlacementRecords;
	cut.activePlacementEntries = m_publishedActiveSkinnedPlacementEntries;
	const auto visibilityRevision =
		(std::max<std::uint64_t>)(cut.visibility.writeSequence, 1u);
	cut.fingerprint ^= visibilityRevision + 0x9e3779b97f4a7c15ull +
		(cut.fingerprint << 6u) + (cut.fingerprint >> 2u);
	cut.fingerprint ^= cut.skinnedPlacements.writeSequence + 0x9e3779b97f4a7c15ull +
		(cut.fingerprint << 6u) + (cut.fingerprint >> 2u);
	cut.fingerprint ^= cut.activeSkinnedPlacements.writeSequence + 0x9e3779b97f4a7c15ull +
		(cut.fingerprint << 6u) + (cut.fingerprint >> 2u);
	cut.fingerprint ^= cut.coveredMutationGeneration + 0x9e3779b97f4a7c15ull +
		(cut.fingerprint << 6u) + (cut.fingerprint >> 2u);
	cut.fingerprint ^= cut.requiredGeometryCoverage + 0x9e3779b97f4a7c15ull +
		(cut.fingerprint << 6u) + (cut.fingerprint >> 2u);
	m_objectBufferSnapshotMailbox.Publish(++m_objectBufferSnapshotGeneration);
	basic_telemetry::AddCounter("SARP.VersionedBuffer.Object.SnapshotCutsSealed");
	basic_telemetry::SetGauge("SARP.AsyncState.ObjectPlacementSnapshot.PlacementCount",
		static_cast<std::int64_t>(cut.placementRecords ? cut.placementRecords->size() : 0u));
	basic_telemetry::SetGauge("SARP.AsyncState.ObjectPlacementSnapshot.ActivePlacementCount",
		static_cast<std::int64_t>(cut.activePlacementEntries
			? cut.activePlacementEntries->size() : 0u));
	basic_telemetry::SetGauge("SARP.VersionedBuffer.Object.MutationCoverageCaptured",
		static_cast<std::int64_t>(cut.coveredMutationGeneration));
	return m_objectBufferSnapshotGeneration;
}

void ObjectManager::SetGeometryCoverageSource(std::function<std::uint64_t()> source) {
	std::lock_guard mutationLock(m_staticPublicationMutationMutex);
	m_geometryCoverageSource = std::move(source);
}

void ObjectManager::RequireGeometryCoverage() {
	std::lock_guard mutationLock(m_staticPublicationMutationMutex);
	// The draw records do not wait for it: during a load, parts are attached faster than Geometry roots are published.
	if (m_geometryCoverageSource) PublishGeometryRequirementLocked(m_geometryCoverageSource());
}

void ObjectManager::PublishGeometryRequirementLocked(std::uint64_t coverage) {
	m_requiredGeometryCoveragePublished.store(
		(std::max)(m_requiredGeometryCoveragePublished.load(std::memory_order_relaxed), coverage), std::memory_order_release);
}

void ObjectManager::RecordGeometryRequirementLocked() {
	// Read at commit, after the transaction's templates (or a dynamic object's
	// meshes, added by Scene::ActivateRenderable) were written into the geometry
	// journals, so any Geometry root covering this value contains them.
	if (!m_geometryCoverageSource) return;
	m_requiredGeometryCoverage = (std::max)(m_requiredGeometryCoverage, m_geometryCoverageSource());
	PublishGeometryRequirementLocked(m_requiredGeometryCoverage);
}

void ObjectManager::ScheduleDesiredBufferStatePublish() {
	bool expected = false;
	if (!m_desiredPublishScheduled.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
	const bool submitted = m_desiredPublishScope.Valid() &&
		TaskSchedulerManager::GetInstance().Submit(
			m_desiredPublishScope, TaskLane::FrameCritical, TaskDomain::GpuBufferBuild,
			"ObjectManager::PublishDesiredBufferState",
			[this](const br::TaskContext& context) {
				m_desiredPublishScheduled.store(false, std::memory_order_release);
				if (context.StopRequested()) return;
				(void)PublishDesiredBufferState();
			});
	if (!submitted) m_desiredPublishScheduled.store(false, std::memory_order_release);
}

void ObjectManager::StopDesiredBufferStatePublish() {
	try {
		if (m_desiredPublishScope.Valid()) m_desiredPublishScope.CancelAndWait();
	} catch (const std::exception& error) {
		spdlog::error("ObjectManager: the desired buffer state's publish failed: {}", error.what());
	}
	m_rendererStateRequests = nullptr;
}

std::uint64_t ObjectManager::BufferRevisionLocked(std::uint64_t variant, std::uint64_t writeSequence) const {
	const auto failed = m_failedBufferBuilds.find(variant);
	return (std::max<std::uint64_t>)(writeSequence, 1u) + (failed != m_failedBufferBuilds.end() ? failed->second : 0u);
}

bool ObjectManager::RetireFailedBufferStateLocked() {
	const auto now = std::chrono::steady_clock::now();
	const auto ended = [this](const br::render::ArtifactVersionHandle& handle) {
		if (!handle) return false;
		return br::render::StateBuildRetry::Ended(m_rendererStateRequests->Snapshot(handle.version).readiness);
	};
	const auto activeRevision = m_activeObjectBufferStateRevision.load(std::memory_order_acquire);
	if (m_objectBufferStateRevision != 0 && activeRevision == m_objectBufferStateRevision) m_objectBufferRetry.Succeeded();
	if (activeRevision >= m_objectBufferStateRevision || !ended(m_objectBufferStateVersion)) return m_objectBufferRetry.WaitOver(now);

	// The root may have failed because a version it depends on did.
	const auto retire = [&](std::uint64_t variant, br::render::ArtifactVersionID& version, br::render::ArtifactVersionHandle& handle) {
		if (!ended(handle)) return;
		++m_failedBufferBuilds[variant];
		version = {};
		handle = {};
	};
	for (auto& binding : m_graphBufferBindings) retire(binding.catalogVariant, binding.submittedVersion, binding.submittedHandle);
	retire(br::render::kObjectVisibilityGenerationVariant, m_visibilityGenerationSubmittedVersion, m_visibilityGenerationSubmittedHandle);
	retire(br::render::kObjectSkinnedPlacementVariant, m_skinnedPlacementSubmittedVersion, m_skinnedPlacementSubmittedHandle);
	retire(br::render::kObjectActiveSkinnedPlacementVariant, m_activeSkinnedPlacementSubmittedVersion,
		m_activeSkinnedPlacementSubmittedHandle);
	if (ended(m_geometryCoverageGate)) {
		m_geometryCoverageGate = {};
		++m_geometryCoverageGateRevision;
	}
	const auto delay = m_objectBufferRetry.Failed(now);
	spdlog::warn("Object buffer state revision {} failed to build ({} in a row); building it again in {} ms",
		m_objectBufferStateRevision, m_objectBufferRetry.Failures(), delay.count());
	// Without a root nothing depends on the failed versions: static cuts and the indirect state wait for the next one.
	m_objectBufferStateVersion = {};
	m_objectBufferCutVersions.clear();
	m_objectBufferFingerprint = 0;
	m_objectBufferGraphDirty.store(true, std::memory_order_release);
	return false;
}

std::uint64_t ObjectManager::PublishDesiredBufferState() {
	if (!m_rendererStateRequests || !m_uploadService || m_graphBufferBindings.empty()) return 0;
	std::lock_guard graphStateLock(m_objectBufferGraphStateMutex);
	if (!RetireFailedBufferStateLocked()) return m_objectBufferStateRevision;
	// The versioned journals are the desired-state mailbox. Keep at most one
	// coherent DrawRecords root awaiting its immediate indirect consumer at a
	// time; mutations arriving in that interval remain coalesced in the journals.
	// Waiting for render publication would form a cycle because indirect is part
	// of that manifest only if the indirect producer is also waiting for a newer
	// DrawRecords root. It is not: DesiredBufferStateRequirement keeps returning
	// the admitted exact root until it is consumed. Reopening before that exact
	// root is in the published indirect closure lets obsolete roots outrun their
	// consumer and retain the entire bounded backing ring.
	// The initialization cut has mutation coverage zero and owns no static
	// transaction. It may legitimately never be selected by an indirect root
	// before the first bulk import arrives. Requiring that bootstrap root to be
	// consumed creates a cycle: the first data-bearing cut cannot be captured,
	// while the static transaction that would drive indirect publication waits
	// for that cut. Superseding it is safe because the journal capture contains
	// the complete current image. Once a data-bearing cut has been submitted,
	// retain the strict one-root-at-a-time consumer gate.
	if (m_objectBufferSubmittedMutationGeneration != 0 &&
		m_objectBufferStateVersion &&
		m_activeObjectBufferStateRevision.load(std::memory_order_acquire) <
		m_objectBufferStateRevision) {
		m_objectBufferGraphDirty.store(true, std::memory_order_release);
		basic_telemetry::AddCounter("SARP.VersionedBuffer.Object.MailboxCoalesced");
		return m_objectBufferStateRevision;
	}
	// Becoming the current snapshot does not make the predecessor backings
	// reusable: older frame slots still own their exact DrawRecords fragment.
	// Keep all newer writes in the journals until every slot has had an
	// opportunity to retire. This bounds allocation by frame lifetime instead
	// of by the number of import patches received during a slow frame.
	const auto retirementEpoch = m_rendererStateRequests->VersionedBuffers().RetirementEpoch();
	if (m_lastBufferStatePublicationRetirementEpoch != 0u &&
		retirementEpoch < m_lastBufferStatePublicationRetirementEpoch + m_graphFramesInFlight) {
		m_objectBufferGraphDirty.store(true, std::memory_order_release);
		basic_telemetry::AddCounter("SARP.VersionedBuffer.Object.RetirementCoalesced");
		return m_objectBufferStateRevision;
	}
	// Capture only after the indirect-consumer and frame-retirement gates admit
	// another root. Holding the producer lock makes the cut coherent while
	// allowing all intervening static transactions to collapse into one image.
	{
		std::unique_lock mutationLock(m_staticPublicationMutationMutex, std::try_to_lock);
		if (!mutationLock.owns_lock()) {
			m_objectBufferGraphDirty.store(true, std::memory_order_release);
			basic_telemetry::AddCounter("SARP.VersionedBuffer.Object.MutationSealDeferred");
			return m_objectBufferStateRevision;
		}
		SealDesiredBufferStateLocked();
	}
	const auto* snapshotCut = m_objectBufferSnapshotMailbox.ConsumeLatest();
	if (!snapshotCut && m_objectBufferSnapshotMailbox.ConsumedGeneration() >
		m_objectBufferSubmittedSnapshotGeneration) {
		snapshotCut = m_objectBufferSnapshotMailbox.ConsumerValue();
	}
	if (!snapshotCut) {
		return m_objectBufferStateRevision;
	}
	if (snapshotCut->buffers.size() != m_graphBufferBindings.size()) return m_objectBufferStateRevision;

	std::vector<br::render::ArtifactIntent> bufferIntents;
	std::vector<std::size_t> intentBindingIndices;
	std::vector<std::uint64_t> desiredRevisions(m_graphBufferBindings.size());
	const auto fingerprint = snapshotCut->fingerprint;
	const auto coveredMutationGeneration = snapshotCut->coveredMutationGeneration;
	for (std::size_t bindingIndex = 0; bindingIndex < m_graphBufferBindings.size(); ++bindingIndex) {
		auto& binding = m_graphBufferBindings[bindingIndex];
		const auto& capture = snapshotCut->buffers[bindingIndex];
		const auto revision = BufferRevisionLocked(binding.catalogVariant, capture.writeSequence);
		desiredRevisions[bindingIndex] = revision;
		if (binding.submittedVersion.revision != revision) {
			auto input = std::make_shared<br::render::VersionedGpuBufferBuildInput>();
			input->uploadOwner = m_uploadService;
			input->uploadService = input->uploadOwner.get();
			input->debugName = "Published::" + binding.identifier.ToString();
			input->writeSequence = capture.writeSequence;
			input->elementStride = binding.elementStride;
			input->elementCount = capture.elementCount;
			input->capacity = capture.capacity;
			input->tag = br::render::MakeVersionedBufferTag(br::render::PublishedFragmentKind::DrawRecords,
				br::render::PublishedResourceUsage::ShaderResource, binding.catalogVariant);
			input->previous = capture.previous;
			input->backingPool = binding.backingPool;
			input->writes = capture.writes;
			input->image = capture.image;
			input->journalBaseSequence = capture.journalBaseSequence;
			bufferIntents.push_back({ binding.key, revision, {},
				br::render::ArtifactPayload::Make<br::render::VersionedGpuBufferBuildInput>(std::move(input)),
				(revision << 8u) ^ binding.catalogVariant });
			intentBindingIndices.push_back(bindingIndex);
		}
	}
	// The culling shader consumes generation[N] together with draw-record N and
	// each active-list entry. Publish that sidecar in the same DrawRecords root;
	// leaving it on the legacy upload path made otherwise byte-correct graph
	// states timing-dependent.
	const auto& visibilityCapture = snapshotCut->visibility;
	const auto visibilityRevision =
		BufferRevisionLocked(br::render::kObjectVisibilityGenerationVariant, visibilityCapture.writeSequence);
	const br::render::ArtifactKey visibilityKey{
		br::render::ArtifactKind::BufferVersion, 0x4f424a4255460000ull,
		br::render::kObjectVisibilityGenerationVariant };
	bool visibilityIntentPending = false;
	if (m_visibilityGenerationSubmittedVersion.revision != visibilityRevision) {
		auto input = std::make_shared<br::render::VersionedGpuBufferBuildInput>();
		input->uploadOwner = m_uploadService;
		input->uploadService = input->uploadOwner.get();
		input->debugName = "Published::DrawRecordVisibilityGeneration";
		input->writeSequence = visibilityCapture.writeSequence;
		input->elementStride = sizeof(std::uint32_t);
		input->elementCount = visibilityCapture.elementCount;
		input->capacity = visibilityCapture.capacity;
		input->tag = br::render::MakeVersionedBufferTag(br::render::PublishedFragmentKind::DrawRecords,
			br::render::PublishedResourceUsage::ShaderResource, br::render::kObjectVisibilityGenerationVariant);
		input->backingPool = m_visibilityGenerationBackingPool;
		input->previous = visibilityCapture.previous;
		input->writes = visibilityCapture.writes;
		input->image = visibilityCapture.image;
		input->journalBaseSequence = visibilityCapture.journalBaseSequence;
		bufferIntents.push_back({ visibilityKey, visibilityRevision, {},
			br::render::ArtifactPayload::Make<br::render::VersionedGpuBufferBuildInput>(
				std::move(input)),
			(visibilityRevision << 8u) ^ br::render::kObjectVisibilityGenerationVariant });
		visibilityIntentPending = true;
	}
	if (!bufferIntents.empty()) {
		auto results = m_rendererStateRequests->SubmitLatestBatch(std::move(bufferIntents));
		if (results.size() != intentBindingIndices.size() +
			(visibilityIntentPending ? 1u : 0u)) {
			m_objectBufferGraphDirty.store(true, std::memory_order_release);
			return m_objectBufferStateRevision;
		}
		std::size_t resultIndex = 0;
		for (const auto bindingIndex : intentBindingIndices) {
			if (!results[resultIndex]) {
				m_objectBufferGraphDirty.store(true, std::memory_order_release);
				return m_objectBufferStateRevision;
			}
			m_graphBufferBindings[bindingIndex].submittedVersion = results[resultIndex].version;
			m_graphBufferBindings[bindingIndex].submittedHandle = results[resultIndex++].Handle();
		}
		if (visibilityIntentPending) {
			if (!results[resultIndex]) {
				m_objectBufferGraphDirty.store(true, std::memory_order_release);
				return m_objectBufferStateRevision;
			}
			m_visibilityGenerationSubmittedVersion = results[resultIndex].version;
			m_visibilityGenerationSubmittedHandle = results[resultIndex].Handle();
		}
	}
	const auto publishPlacementVersion = [&](const br::render::VersionedGpuBufferJournal::Capture& capture,
		std::uint64_t variant, std::uint32_t stride, std::string_view debugName,
		const std::shared_ptr<br::render::VersionedGpuBufferBackingPool>& backingPool,
		br::render::ArtifactVersionID& submittedVersion, br::render::ArtifactVersionHandle& submittedHandle) {
		const auto revision = BufferRevisionLocked(variant, capture.writeSequence);
		if (submittedVersion.revision == revision) return true;
		auto input = std::make_shared<br::render::VersionedGpuBufferBuildInput>();
		input->uploadOwner = m_uploadService;
		input->uploadService = input->uploadOwner.get();
		input->debugName = std::string(debugName);
		input->writeSequence = capture.writeSequence;
		input->elementStride = stride;
		input->elementCount = capture.elementCount;
		input->capacity = capture.capacity;
		input->tag = br::render::MakeVersionedBufferTag(br::render::PublishedFragmentKind::DrawRecords,
			br::render::PublishedResourceUsage::ShaderResource, variant);
		input->previous = capture.previous;
		input->backingPool = backingPool;
		input->writes = capture.writes;
		input->image = capture.image;
		input->journalBaseSequence = capture.journalBaseSequence;
		const auto request = m_rendererStateRequests->SubmitLatest({
			{ br::render::ArtifactKind::BufferVersion, 0x4f424a4255460000ull, variant },
			revision, {},
			br::render::ArtifactPayload::Make<br::render::VersionedGpuBufferBuildInput>(std::move(input)),
			(revision << 8u) ^ variant });
		if (!request) return false;
		submittedVersion = request.version;
		submittedHandle = request.Handle();
		return true;
	};
	if (!publishPlacementVersion(snapshotCut->skinnedPlacements,
			br::render::kObjectSkinnedPlacementVariant, sizeof(SkinnedAssemblyPlacementGPU),
			"Published::SkinnedAssemblyPlacements", m_skinnedPlacementBackingPool,
			m_skinnedPlacementSubmittedVersion, m_skinnedPlacementSubmittedHandle) ||
		!publishPlacementVersion(snapshotCut->activeSkinnedPlacements,
			br::render::kObjectActiveSkinnedPlacementVariant,
			sizeof(br::render::PublishedActiveSkinnedPlacement),
			"Published::ActiveSkinnedAssemblyPlacements", m_activeSkinnedPlacementBackingPool,
			m_activeSkinnedPlacementSubmittedVersion, m_activeSkinnedPlacementSubmittedHandle)) {
		m_objectBufferGraphDirty.store(true, std::memory_order_release);
		return m_objectBufferStateRevision;
	}

	auto rootInput = std::make_shared<br::render::ObjectBufferStateBuildInput>();
	rootInput->coveredMutationGeneration = coveredMutationGeneration;
	rootInput->placementRecords = snapshotCut->placementRecords;
	rootInput->activePlacementEntries = snapshotCut->activePlacementEntries;
	std::vector<br::render::ArtifactRequirement> requirements;
	// Draw publication depends on resident geometry: static records name
	// mesh-template and CLod rows that shaders resolve only through the Geometry
	// root being drawn with. Until that root covers them the template reads as
	// zero and the record rasterizes CLod mesh 0 at its transform. The gate is
	// satisfied once a committed manifest's Geometry root covers the sequence,
	// so this root is simply not built before then; nothing is rejected.
	if (snapshotCut->requiredGeometryCoverage != 0 && m_residentGeometryCoverage) {
		const auto coverage = snapshotCut->requiredGeometryCoverage;
		if (!m_geometryCoverageGate || m_geometryCoverageGate.version.address.primaryID != coverage) {
			auto gateInput = std::make_shared<br::render::GeometryCoverageGateInput>();
			gateInput->coverage = coverage;
			gateInput->resident = m_residentGeometryCoverage;
			const auto gate = m_rendererStateRequests->RequestExact(
				{ br::render::ArtifactKind::GeometryCoverageGate, coverage, 0 }, m_geometryCoverageGateRevision, {},
				br::render::ArtifactPayload::Make<br::render::GeometryCoverageGateInput>(std::move(gateInput)),
				coverage);
			if (!gate) {
				m_objectBufferGraphDirty.store(true, std::memory_order_release);
				return m_objectBufferStateRevision;
			}
			m_geometryCoverageGate = gate.Handle();
		}
		requirements.push_back(br::render::Exact(m_geometryCoverageGate, br::render::ArtifactReadiness::CpuReady));
	}
	for (std::size_t bindingIndex = 0; bindingIndex < m_graphBufferBindings.size(); ++bindingIndex) {
		const auto& binding = m_graphBufferBindings[bindingIndex];
		const auto revision = desiredRevisions[bindingIndex];
		if (!binding.submittedVersion) {
			m_objectBufferGraphDirty.store(true, std::memory_order_release);
			return m_objectBufferStateRevision;
		}
		rootInput->buffers.push_back({ binding.key, revision,
			binding.elementStride, binding.catalogVariant });
		// The DTO describes this sealed cut, not a minimum acceptable version.
		// Latest invalidation can rebuild this root with newer buffers before
		// its replacement root is admitted, mixing two mutation generations.
		requirements.push_back(br::render::Exact(
			binding.submittedVersion, br::render::ArtifactReadiness::UploadSubmitted));
	}
	if (!m_visibilityGenerationSubmittedVersion) {
		m_objectBufferGraphDirty.store(true, std::memory_order_release);
		return m_objectBufferStateRevision;
	}
	rootInput->buffers.push_back({ visibilityKey, visibilityRevision,
		sizeof(std::uint32_t), br::render::kObjectVisibilityGenerationVariant });
	requirements.push_back(br::render::Exact(
		m_visibilityGenerationSubmittedVersion,
		br::render::ArtifactReadiness::UploadSubmitted));
	const auto appendPlacementRequirement = [&](const br::render::ArtifactVersionID& version,
		const br::render::VersionedGpuBufferJournal::Capture& capture,
		std::uint64_t variant, std::uint32_t stride) {
		rootInput->buffers.push_back({
			{ br::render::ArtifactKind::BufferVersion, 0x4f424a4255460000ull, variant },
			BufferRevisionLocked(variant, capture.writeSequence), stride, variant });
		requirements.push_back(br::render::Exact(
			version, br::render::ArtifactReadiness::UploadSubmitted));
	};
	appendPlacementRequirement(m_skinnedPlacementSubmittedVersion,
		snapshotCut->skinnedPlacements, br::render::kObjectSkinnedPlacementVariant,
		sizeof(SkinnedAssemblyPlacementGPU));
	appendPlacementRequirement(m_activeSkinnedPlacementSubmittedVersion,
		snapshotCut->activeSkinnedPlacements,
		br::render::kObjectActiveSkinnedPlacementVariant,
		sizeof(br::render::PublishedActiveSkinnedPlacement));
	if (fingerprint != m_objectBufferFingerprint) {
		const auto candidateRevision = m_objectBufferStateRevision + 1u;
		const auto rootRequest = m_rendererStateRequests->SubmitLatest({
			{ br::render::ArtifactKind::DrawRecordPage, 0, 0 },
			candidateRevision, std::move(requirements),
			br::render::ArtifactPayload::Make<br::render::ObjectBufferStateBuildInput>(std::move(rootInput)),
			fingerprint == 0 ? 1u : fingerprint });
		if (rootRequest) {
			m_objectBufferFingerprint = fingerprint;
			m_objectBufferStateRevision = candidateRevision;
			m_objectBufferStateVersion = rootRequest.Handle();
			m_objectBufferCutVersions.clear();
			for (const auto& binding : m_graphBufferBindings) m_objectBufferCutVersions.push_back(binding.submittedHandle);
			m_objectBufferCutVersions.push_back(m_visibilityGenerationSubmittedHandle);
			m_objectBufferCutVersions.push_back(m_skinnedPlacementSubmittedHandle);
			m_objectBufferCutVersions.push_back(m_activeSkinnedPlacementSubmittedHandle);
		} else {
			// Admission failure must leave the mailbox dirty. Committing the
			// fingerprint here suppresses every retry and strands consumers on
			// the last accepted exact buffer closure.
			m_objectBufferGraphDirty.store(true, std::memory_order_release);
		}
	}
	if (fingerprint == m_objectBufferFingerprint) {
		m_objectBufferSubmittedSnapshotGeneration =
			m_objectBufferSnapshotMailbox.ConsumedGeneration();
		// Submitted: the cut's captures (and the predecessor versions they hold, which pin pooled backings) are not needed again.
		m_objectBufferSnapshotMailbox.ReleaseConsumerValue();
		m_objectBufferSubmittedMutationGeneration = coveredMutationGeneration;
		basic_telemetry::SetGauge("SARP.VersionedBuffer.Object.MutationCoveragePublished",
			static_cast<std::int64_t>(coveredMutationGeneration));
	}
	return m_objectBufferStateRevision;
}

void ObjectManager::SetDesiredBufferStateReadyCallback(
	br::render::DesiredBufferStateReadyCallback callback) {
	std::lock_guard lock(m_desiredBufferStateReadyCallbackMutex);
	m_desiredBufferStateReadyCallback = std::move(callback);
}

std::optional<br::render::ArtifactRequirement> ObjectManager::DesiredBufferStateRequirement() const {
	std::lock_guard graphStateLock(m_objectBufferGraphStateMutex);
	if (!m_objectBufferStateVersion) return std::nullopt;
	return br::render::Exact(
		m_objectBufferStateVersion, br::render::ArtifactReadiness::UploadSubmitted);
}

br::render::ArtifactVersionHandle ObjectManager::DesiredBufferStateHandle() const {
	std::lock_guard graphStateLock(m_objectBufferGraphStateMutex);
	return m_objectBufferStateVersion;
}

br::render::DesiredObjectBufferStateCut ObjectManager::DesiredBufferStateCut() const {
	std::lock_guard graphStateLock(m_objectBufferGraphStateMutex);
	return { m_objectBufferStateVersion, m_objectBufferSubmittedMutationGeneration, m_objectBufferCutVersions };
}

br::render::DesiredObjectBufferGateState ObjectManager::DesiredBufferGateState() const {
	std::lock_guard graphStateLock(m_objectBufferGraphStateMutex);
	br::render::DesiredObjectBufferGateState gate;
	gate.mutationGeneration = m_objectBufferMutationGeneration.load(std::memory_order_acquire);
	gate.submittedMutationGeneration = m_objectBufferSubmittedMutationGeneration;
	gate.stateRevision = m_objectBufferStateRevision;
	gate.activeStateRevision = m_activeObjectBufferStateRevision.load(std::memory_order_acquire);
	gate.retirementEpoch = m_rendererStateRequests
		? m_rendererStateRequests->VersionedBuffers().RetirementEpoch() : 0u;
	gate.lastPublicationRetirementEpoch = m_lastBufferStatePublicationRetirementEpoch;
	gate.framesInFlight = m_graphFramesInFlight;
	gate.dirty = m_objectBufferGraphDirty.load(std::memory_order_acquire);
	return gate;
}

void ObjectManager::ObserveResidentGeometry(const br::render::PublishedRendererState& committed) {
	if (m_residentGeometryCoverage && committed.geometry.revision != 0) {
		m_residentGeometryCoverage->Observe(committed.geometry.coverage);
	}
}

void ObjectManager::AcknowledgePublishedBufferState(
	const std::shared_ptr<const br::render::PublishedRendererState>& published) {
	const auto state = published
		? published->drawRecords.payload.Get<br::render::PublishedObjectBufferState>() : nullptr;
	if (!state || !m_rendererStateRequests) return;
	if (m_activeObjectBufferStateRevision.load(std::memory_order_acquire) ==
		published->drawRecords.revision) return;
	const auto& versionedBuffers = m_rendererStateRequests->VersionedBuffers();
	// DrawRecords and the indirect workloads that consume them form one mutable
	// publication epoch. Do not advance the journals' previous versions on an
	// independently committed DrawRecords fragment: doing so retains an extra
	// backing outside the coherent frame states and can exhaust the bounded ring
	// before indirect catches up.
	const auto indirect = published->indirectWorkloads.payload
		.Get<br::render::PublishedIndirectState>();
	const bool consumedByIndirect = indirect &&
		indirect->drawRecordsRoot == published->drawRecords.publicationRoot;
	if (!consumedByIndirect) {
		basic_telemetry::AddCounter(
			"SARP.VersionedBuffer.Object.AwaitingIndirectPublication");
		return;
	}

	for (std::size_t bindingIndex = 0; bindingIndex < m_graphBufferBindings.size(); ++bindingIndex) {
		auto& binding = m_graphBufferBindings[bindingIndex];
		const auto expected = std::ranges::find_if(state->buffers,
			[&](const br::render::ObjectBufferDependencyDTO& value) {
				return value.key == binding.key;
			});
		if (expected == state->buffers.end()) return;
		const auto version = bindingIndex < state->versions.size()
			? state->versions[bindingIndex] : nullptr;
		if (!version || version->revision != expected->revision) return;
		const auto desired = binding.buffer->CaptureVersionedGraphState();
		if (desired.writeSequence != version->writeSequence) {
			binding.buffer->AcknowledgeVersionedGraphState(version);
			br::render::AcknowledgePublishedVersion(binding.published, version, versionedBuffers);
			continue;
		}
		if (!version->image || version->image->ByteSize() !=
			version->elementCount * version->elementStride) return;
		binding.buffer->AcknowledgeVersionedGraphState(version);
		br::render::AcknowledgePublishedVersion(binding.published, version, versionedBuffers);
	}
	const auto visibilityVersion = state->FindVersion(
		br::render::kObjectVisibilityGenerationVariant);
	if (!visibilityVersion) return;
	m_visibilityGenerationJournal.Acknowledge(visibilityVersion);
	br::render::AcknowledgePublishedVersion(m_visibilityGenerationPublished, visibilityVersion, versionedBuffers);
	const auto acknowledgePlacement = [&](std::uint64_t variant,
		br::render::VersionedGpuBufferJournal& journal,
		std::shared_ptr<const br::render::PublishedGpuBufferVersion>& published) {
		const auto version = state->FindVersion(variant);
		if (!version) return false;
		journal.Acknowledge(version);
		br::render::AcknowledgePublishedVersion(published, version, versionedBuffers);
		return true;
	};
	if (!acknowledgePlacement(br::render::kObjectSkinnedPlacementVariant,
			m_skinnedPlacementJournal, m_skinnedPlacementPublished) ||
		!acknowledgePlacement(br::render::kObjectActiveSkinnedPlacementVariant,
			m_activeSkinnedPlacementJournal, m_activeSkinnedPlacementPublished)) return;

	m_activeObjectBufferStateRevision.store(published->drawRecords.revision, std::memory_order_release);
	m_lastBufferStatePublicationRetirementEpoch = versionedBuffers.RetirementEpoch();
	br::render::DesiredBufferStateReadyCallback readyCallback;
	{
		std::lock_guard lock(m_desiredBufferStateReadyCallbackMutex);
		readyCallback = m_desiredBufferStateReadyCallback;
	}
	// Publication acknowledgement is itself an admission transition. A newer
	// journal cut may already have been sealed into the mailbox, which clears the
	// dirty bit even though a caller is waiting for this predecessor to retire.
	// The subscriber owns the cheap pending-work filter; suppressing this edge
	// here can strand a prepared publication cut indefinitely.
	if (readyCallback) readyCallback();
}

void ObjectManager::StopDeferredRetireWorker() {
	m_deferredRetireStop.store(true, std::memory_order_release);
	if (m_deferredRetireScope.Valid()) m_deferredRetireScope.CancelAndWait();
	m_deferredRetireDrainScheduled.store(false, std::memory_order_release);

	std::deque<DeferredBufferRangeRetire> pending;
	{
		std::lock_guard lock(m_deferredRetireMutex);
		pending.swap(m_deferredRetireQueue);
		m_deferredRetireQueueDepth.store(0, std::memory_order_relaxed);
	}

	const auto begin = std::chrono::steady_clock::now();
	std::uint64_t retiredRanges = 0;
	std::uint64_t retiredBytes = 0;
	for (const auto& retire : pending) {
		if (retire.buffer && retire.size != 0) {
			retire.buffer->DeallocateRange(retire.offset, retire.size);
			++retiredRanges;
			retiredBytes += retire.size;
		}
	}
	if (retiredRanges != 0) {
		m_deferredRetireRangesRetired.fetch_add(retiredRanges, std::memory_order_relaxed);
		m_deferredRetireBytesRetired.fetch_add(retiredBytes, std::memory_order_relaxed);
		m_deferredRetireWorkerUs.fetch_add(static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin).count()),
			std::memory_order_relaxed);
	}
}

void ObjectManager::ScheduleDeferredRetireDrain() {
	if (m_deferredRetireStop.load(std::memory_order_acquire) || !m_deferredRetireScope.Valid()) return;
	bool expected = false;
	if (!m_deferredRetireDrainScheduled.compare_exchange_strong(expected, true, std::memory_order_acq_rel)) return;
	if (!TaskSchedulerManager::GetInstance().Submit(m_deferredRetireScope, TaskLane::Background,
		TaskDomain::Cleanup, "ObjectManager::DeferredRetireDrain",
		[this](const br::TaskContext& context) { DeferredRetireDrain(context); })) {
		m_deferredRetireDrainScheduled.store(false, std::memory_order_release);
	}
}

void ObjectManager::DeferredRetireDrain(const br::TaskContext& context) {
	std::vector<DeferredBufferRangeRetire> ready;
	ready.reserve(256);
	bool moreReady = false;
	{
		std::lock_guard lock(m_deferredRetireMutex);
		const auto completedFrame = m_deferredRetireCompletedFrame.load(std::memory_order_acquire);
		for (auto it = m_deferredRetireQueue.begin(); it != m_deferredRetireQueue.end() && ready.size() < 256;) {
			if (it->retireFrame <= completedFrame) {
				ready.push_back(std::move(*it));
				it = m_deferredRetireQueue.erase(it);
			} else {
				++it;
			}
		}
		for (const auto& retire : m_deferredRetireQueue) {
			if (retire.retireFrame <= completedFrame) { moreReady = true; break; }
		}
		m_deferredRetireQueueDepth.store(m_deferredRetireQueue.size(), std::memory_order_relaxed);
	}

	if (!context.StopRequested() && !ready.empty()) {
		const auto begin = std::chrono::steady_clock::now();
		std::uint64_t retiredRanges = 0;
		std::uint64_t retiredBytes = 0;
		for (const auto& retire : ready) {
			if (retire.buffer && retire.size != 0) {
				retire.buffer->DeallocateRange(retire.offset, retire.size);
				++retiredRanges;
				retiredBytes += retire.size;
			}
		}
		m_deferredRetireRangesRetired.fetch_add(retiredRanges, std::memory_order_relaxed);
		m_deferredRetireBytesRetired.fetch_add(retiredBytes, std::memory_order_relaxed);
		m_deferredRetireWorkerUs.fetch_add(static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin).count()),
			std::memory_order_relaxed);
	}
	m_deferredRetireDrainScheduled.store(false, std::memory_order_release);
	if (moreReady && !context.StopRequested()) ScheduleDeferredRetireDrain();
}

void ObjectManager::EnqueueDeferredBufferRangeRetire(
	const std::shared_ptr<org::DynamicBuffer>& buffer,
	std::uint64_t offset,
	std::uint64_t size,
	std::uint64_t retireFrame)
{
	std::vector<DeferredBufferRangeRetire> retires;
	retires.push_back(DeferredBufferRangeRetire{
			buffer,
			offset,
			size,
			retireFrame
		});
	EnqueueDeferredBufferRangeRetires(std::move(retires));
}

void ObjectManager::EnqueueDeferredBufferRangeRetires(
	const std::shared_ptr<org::DynamicBuffer>& buffer,
	const std::vector<Components::ObjectDrawInfo::BufferRange>& ranges,
	std::uint64_t retireFrame)
{
	if (!buffer) {
		return;
	}
	std::vector<DeferredBufferRangeRetire> retires;
	retires.reserve(ranges.size());
	for (const auto& range : ranges) {
		if (range.IsValid()) {
			retires.push_back(DeferredBufferRangeRetire{
				buffer,
				range.offset,
				range.size,
				retireFrame
			});
		}
	}
	EnqueueDeferredBufferRangeRetires(std::move(retires));
}

void ObjectManager::EnqueueDeferredBufferRangeRetires(std::vector<DeferredBufferRangeRetire> retires)
{
	if (retires.empty()) {
		return;
	}

	std::uint64_t queuedRanges = 0;
	std::uint64_t queuedBytes = 0;
	{
		std::lock_guard lock(m_deferredRetireMutex);
		for (auto& retire : retires) {
			if (!retire.buffer || retire.size == 0) {
				continue;
			}
			queuedBytes += retire.size;
			++queuedRanges;
			m_deferredRetireQueue.push_back(std::move(retire));
		}
		m_deferredRetireQueueDepth.store(m_deferredRetireQueue.size(), std::memory_order_relaxed);
	}
	if (queuedRanges == 0) {
		return;
	}
	m_deferredRetireRangesQueued.fetch_add(queuedRanges, std::memory_order_relaxed);
	m_deferredRetireBytesQueued.fetch_add(queuedBytes, std::memory_order_relaxed);
	ScheduleDeferredRetireDrain();
}

void ObjectManager::StartActiveDrawSetCompactionWorker() {
	m_activeDrawSetCompactionStop.store(false, std::memory_order_release);
	m_activeDrawSetCompactionScope = TaskSchedulerManager::GetInstance().CreateScope("ObjectManager::ActiveDrawSetCompaction");
}

void ObjectManager::StopActiveDrawSetCompactionWorker() {
	m_activeDrawSetCompactionStop.store(true, std::memory_order_release);
	if (m_activeDrawSetCompactionScope.Valid()) m_activeDrawSetCompactionScope.CancelAndWait();
	m_activeDrawSetCompactionDrainScheduled.store(false, std::memory_order_release);

	std::lock_guard lock(m_activeDrawSetCompactionMutex);
	m_activeDrawSetCompactionRequests.clear();
	m_activeDrawSetCompactionJobs.clear();
	m_activeDrawSetCompactionResults.clear();
	m_activeDrawSetCompactionQueued.clear();
}

void ObjectManager::RunActiveDrawSetCompaction(ActiveDrawSetCompactionJob job, const br::TaskContext& context) {
		if (context.StopRequested()) return;
		ZoneScopedN("ObjectManager::ActiveDrawSetCompactionWorker");
		ZoneValue(job.entries.size());
		const auto begin = std::chrono::steady_clock::now();
		std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry> compacted;
		compacted.reserve(job.entries.size());
		for (const auto& entry : job.entries) {
			if (entry.generation == 0u || entry.drawRecordIndex >= job.visibilityGenerations.size()) {
				continue;
			}
			if (job.visibilityGenerations[entry.drawRecordIndex] == entry.generation) {
				compacted.push_back(entry);
			}
		}

		ActiveDrawSetCompactionResult result;
		result.workloadKey = job.workloadKey;
		result.buffer = std::move(job.buffer);
		result.entries = std::move(compacted);
		result.activeSetRevision = job.activeSetRevision;
		result.visibilityRevision = job.visibilityRevision;
		result.inputEntries = job.entries.size();
		result.buildUs = static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin).count());

		{
			std::lock_guard lock(m_activeDrawSetCompactionMutex);
			m_activeDrawSetCompactionResults.push_back(std::move(result));
		}
		ScheduleActiveDrawSetCompactionDrain();
}

void ObjectManager::ScheduleActiveDrawSetCompactionDrain() {
	if (m_activeDrawSetCompactionStop.load(std::memory_order_acquire)) return;
	bool expected = false;
	if (!m_activeDrawSetCompactionDrainScheduled.compare_exchange_strong(
			expected, true, std::memory_order_acq_rel)) return;
	TaskSchedulerManager::GetInstance().Submit(m_activeDrawSetCompactionScope,
		TaskLane::Background, TaskDomain::Cleanup, "ObjectManager::ActiveDrawSetCompactionDrain",
		[this](const br::TaskContext& context) {
			if (!context.StopRequested()) (void)PublishActiveDrawSetCompactionResults();
			m_activeDrawSetCompactionDrainScheduled.store(false, std::memory_order_release);
			bool pending = false;
			{
				std::lock_guard lock(m_activeDrawSetCompactionMutex);
				pending = !m_activeDrawSetCompactionRequests.empty() ||
					!m_activeDrawSetCompactionResults.empty();
			}
			if (pending) ScheduleActiveDrawSetCompactionDrain();
		});
}

void ObjectManager::MaybeQueueActiveDrawSetCompaction(
	const DrawWorkloadKey& workloadKey,
	const std::shared_ptr<SortedUnsignedIntBuffer>& buffer)
{
	if (!buffer || !buffer->ActiveEntryMode()) {
		return;
	}

	const auto totalEntries = static_cast<std::uint64_t>(buffer->Size());
	const auto staleEntries = static_cast<std::uint64_t>(buffer->ActiveTombstoneEstimate());
	if (totalEntries < 1024u || staleEntries == 0) {
		return;
	}

	if (staleEntries < 256u && staleEntries * 100u < totalEntries) {
		return;
	}

	{
		std::lock_guard lock(m_activeDrawSetCompactionMutex);
		if (m_activeDrawSetCompactionQueued.contains(workloadKey)) {
			return;
		}
		m_activeDrawSetCompactionQueued.insert(workloadKey);
		m_activeDrawSetCompactionRequests.push_back(workloadKey);
	}
	ScheduleActiveDrawSetCompactionDrain();
}

void ObjectManager::PumpActiveDrawSetCompactionRequests(std::size_t maxRequests) {
	if (maxRequests == 0) {
		std::lock_guard lock(m_activeDrawSetCompactionMutex);
		maxRequests = m_activeDrawSetCompactionRequests.size();
	}
	std::vector<ActiveDrawSetCompactionJob> jobs;
	jobs.reserve(maxRequests);
	for (std::size_t i = 0; i < maxRequests; ++i) {
		DrawWorkloadKey workloadKey;
		{
			std::lock_guard lock(m_activeDrawSetCompactionMutex);
			if (m_activeDrawSetCompactionRequests.empty()) {
				break;
			}
			workloadKey = m_activeDrawSetCompactionRequests.front();
			m_activeDrawSetCompactionRequests.pop_front();
		}

		auto activeDrawSetIt = m_activeDrawSetIndices.find(workloadKey);
		auto buffer = activeDrawSetIt != m_activeDrawSetIndices.end() ? activeDrawSetIt->second : nullptr;
		if (!buffer || !buffer->ActiveEntryMode()) {
			std::lock_guard lock(m_activeDrawSetCompactionMutex);
			m_activeDrawSetCompactionQueued.erase(workloadKey);
			continue;
		}

		const auto totalEntries = static_cast<std::uint64_t>(buffer->Size());
		const auto staleEntries = static_cast<std::uint64_t>(buffer->ActiveTombstoneEstimate());
		if (totalEntries < 1024u ||
			staleEntries == 0 ||
			(staleEntries < 256u && staleEntries * 100u < totalEntries)) {
			std::lock_guard lock(m_activeDrawSetCompactionMutex);
			m_activeDrawSetCompactionQueued.erase(workloadKey);
			continue;
		}

		ZoneScopedN("ObjectManager::PumpActiveDrawSetCompactionRequests::BuildSnapshot");
		ZoneValue(totalEntries);
		ActiveDrawSetCompactionJob job;
		job.workloadKey = workloadKey;
		job.buffer = buffer;
		job.activeSetRevision = buffer->MutationRevision();
		job.visibilityRevision = m_drawRecordVisibilityRevision;
		job.entries = buffer->SnapshotActiveEntries();
		job.visibilityGenerations = m_drawRecordVisibilityGenerations;
		m_stats.activeDrawSetCompactionInputEntries += job.entries.size();
		jobs.push_back(std::move(job));
	}

	if (jobs.empty()) {
		return;
	}

	for (auto& job : jobs) {
		++m_stats.activeDrawSetCompactionJobsQueued;
		TaskSchedulerManager::GetInstance().Submit(m_activeDrawSetCompactionScope,
			TaskLane::Background, TaskDomain::Cleanup, "ObjectManager::ActiveDrawSetCompaction",
			[this, job = std::move(job)](const br::TaskContext& context) mutable {
				RunActiveDrawSetCompaction(std::move(job), context);
			});
	}
}

std::vector<br::render::ActiveDrawSetCompactionPublishResult> ObjectManager::PublishActiveDrawSetCompactionResults(std::size_t maxResults) {
	std::lock_guard mutationLock(m_staticPublicationMutationMutex);
	std::vector<br::render::ActiveDrawSetCompactionPublishResult> published;
	PumpActiveDrawSetCompactionRequests(maxResults);

	std::vector<ActiveDrawSetCompactionResult> results;
	{
		std::lock_guard lock(m_activeDrawSetCompactionMutex);
		const auto available = maxResults == 0
			? m_activeDrawSetCompactionResults.size()
			: (std::min)(maxResults, m_activeDrawSetCompactionResults.size());
		results.reserve(available);
		published.reserve(available);
		while (!m_activeDrawSetCompactionResults.empty() && results.size() < available) {
			results.push_back(std::move(m_activeDrawSetCompactionResults.front()));
			m_activeDrawSetCompactionResults.pop_front();
		}
	}

	for (auto& result : results) {
		ZoneScopedN("ObjectManager::PublishActiveDrawSetCompactionResult");
		ZoneValue(result.entries.size());
		TracyPlot("ObjectManager.ActiveCompaction.ResultInputEntries", static_cast<int64_t>(result.inputEntries));
		TracyPlot("ObjectManager.ActiveCompaction.ResultOutputEntries", static_cast<int64_t>(result.entries.size()));
		{
			std::lock_guard lock(m_activeDrawSetCompactionMutex);
			m_activeDrawSetCompactionQueued.erase(result.workloadKey);
		}
		++m_stats.activeDrawSetCompactionJobsBuilt;
		m_stats.activeDrawSetCompactionWorkerUs += result.buildUs;

		auto buffer = result.buffer;
		if (!buffer ||
			buffer->MutationRevision() != result.activeSetRevision ||
			m_drawRecordVisibilityRevision != result.visibilityRevision) {
			TracyPlot("ObjectManager.ActiveCompaction.ResultStale", int64_t{ 1 });
			++m_stats.activeDrawSetCompactionJobsStale;
			if (buffer) {
				MaybeQueueActiveDrawSetCompaction(result.workloadKey, buffer);
			}
			continue;
		}
		TracyPlot("ObjectManager.ActiveCompaction.ResultStale", int64_t{ 0 });

		const auto publishBegin = std::chrono::steady_clock::now();
		const auto inputEntries = result.inputEntries;
		buffer->AssignActiveSnapshot(std::move(result.entries));
		m_stats.activeDrawSetCompactionJobsPublished += 1;
		m_stats.activeDrawSetCompactionOutputEntries += buffer->LiveSize();
		m_stats.activeDrawSetCompactionPublishUs += static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - publishBegin).count());
		++m_drawSetDeclarationRevision;
		published.push_back(br::render::ActiveDrawSetCompactionPublishResult{
			.workloadKey = result.workloadKey,
			.activeSpan = static_cast<std::uint32_t>((std::min<std::uint64_t>)(
				buffer->Size(),
				std::numeric_limits<std::uint32_t>::max())),
			.inputEntries = inputEntries,
			.outputEntries = buffer->LiveSize()
		});
	}
	SealDesiredBufferStateLocked();

	return published;
}

std::vector<br::render::ActiveDrawSetDebugStats> ObjectManager::SnapshotActiveDrawSetDebugStats() const {
	std::vector<br::render::ActiveDrawSetDebugStats> stats;
	stats.reserve(m_activeDrawSetIndices.size());
	for (const auto& [workloadKey, buffer] : m_activeDrawSetIndices) {
		if (!buffer) {
			continue;
		}

		br::render::ActiveDrawSetDebugStats row{};
		row.workloadKey = workloadKey;
		row.span = buffer->Size();
		row.liveSize = buffer->LiveSize();
		row.tombstoneEstimate = buffer->ActiveTombstoneEstimate();

		if (buffer->ActiveEntryMode()) {
			const auto entries = buffer->SnapshotActiveEntries();
			for (const auto& entry : entries) {
				if (entry.generation == 0u || entry.drawRecordIndex >= m_drawRecordVisibilityGenerations.size()) {
					++row.cpuGenerationOutOfRange;
					continue;
				}
				if (m_drawRecordVisibilityGenerations[entry.drawRecordIndex] == entry.generation) {
					++row.cpuGenerationMatches;
				} else {
					++row.cpuGenerationStale;
				}
			}
		} else {
			row.cpuGenerationMatches = row.span;
		}

		stats.push_back(row);
	}

	std::sort(stats.begin(), stats.end(), [](const auto& lhs, const auto& rhs) {
		const auto lhsBad = lhs.cpuGenerationStale + lhs.cpuGenerationOutOfRange;
		const auto rhsBad = rhs.cpuGenerationStale + rhs.cpuGenerationOutOfRange;
		if (lhsBad != rhsBad) {
			return lhsBad > rhsBad;
		}
		return lhs.span > rhs.span;
	});

	return stats;
}

void ObjectManager::PublishDeferredRetireCompletedFrame(std::uint64_t completedFrame, std::uint64_t retireDelayFrames) {
	m_deferredRetireDelayFrames.store((std::max<std::uint64_t>)(1u, retireDelayFrames), std::memory_order_release);
	auto observed = m_deferredRetireCompletedFrame.load(std::memory_order_acquire);
	while (completedFrame > observed &&
		!m_deferredRetireCompletedFrame.compare_exchange_weak(
			observed,
			completedFrame,
			std::memory_order_acq_rel,
			std::memory_order_acquire)) {
	}
	if (completedFrame >= observed) {
		// Only with ranges waiting: a drain scheduled every frame for an empty queue kept a background task pending at most
		// frames, which a script's WaitUntilStable counts as unsettled (OP10.5, D142). An enqueue schedules its own drain.
		if (m_deferredRetireQueueDepth.load(std::memory_order_relaxed) != 0) ScheduleDeferredRetireDrain();
		br::render::DesiredBufferStateReadyCallback readyCallback;
		{
			std::lock_guard lock(m_desiredBufferStateReadyCallbackMutex);
			readyCallback = m_desiredBufferStateReadyCallback;
		}
		if (readyCallback) readyCallback();
	}
}

std::uint64_t ObjectManager::MakeDeferredRetireFrame() const {
	return m_deferredRetireCompletedFrame.load(std::memory_order_acquire)
		+ m_deferredRetireDelayFrames.load(std::memory_order_acquire);
}

br::render::ObjectStorageStats ObjectManager::GetStats() const {
	auto stats = m_stats;
	stats.deferredRetireRangesQueued = m_deferredRetireRangesQueued.load(std::memory_order_relaxed);
	stats.deferredRetireRangesRetired = m_deferredRetireRangesRetired.load(std::memory_order_relaxed);
	stats.deferredRetireBytesQueued = m_deferredRetireBytesQueued.load(std::memory_order_relaxed);
	stats.deferredRetireBytesRetired = m_deferredRetireBytesRetired.load(std::memory_order_relaxed);
	stats.deferredRetireQueueDepth = m_deferredRetireQueueDepth.load(std::memory_order_relaxed);
	stats.deferredRetireWorkerUs = m_deferredRetireWorkerUs.load(std::memory_order_relaxed);
	return stats;
}

std::shared_ptr<SortedUnsignedIntBuffer> ObjectManager::EnsureActiveDrawSetIndices(const DrawWorkloadKey& workloadKey, std::size_t initialCapacity) {
	auto it = m_activeDrawSetIndices.find(workloadKey);
	if (it != m_activeDrawSetIndices.end()) {
		return it->second;
	}

	auto debugName =
		"activeDrawSetIndices(blend=" + std::to_string(workloadKey.BlendBits())
		+ ", phase=" + std::to_string(workloadKey.renderPhase.hash)
		+ ", clodOnly=" + std::to_string(workloadKey.clodOnly ? 1 : 0) + ")";
	const auto capacity = (std::max<std::uint64_t>)(1u, static_cast<std::uint64_t>(initialCapacity));
	auto buffer = SortedUnsignedIntBuffer::CreateGraphActiveDrawSetShared(capacity, debugName);
	buffer->SetActiveMutationCallback(
		[this, workloadKey](bool replace, std::uint64_t revision,
			std::shared_ptr<const std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>> entries) {
			if (m_activeDrawSetMutationCallback) {
				m_activeDrawSetMutationCallback(
					workloadKey, replace, revision, std::move(entries));
			}
		});
	org::memory::SetResourceUsageHint(*buffer, "PerMesh, PerMeshInstance, PerObject");
	m_activeDrawSetIndices[workloadKey] = buffer;
	++m_drawSetDeclarationRevision;
	return buffer;
}

void ObjectManager::SetActiveDrawSetMutationCallback(ActiveDrawSetMutationCallback callback) {
	// Observer installation snapshots every CPU active-list vector. Static
	// publication appends to those vectors and can also add workload entries on
	// worker threads, so installation must participate in the same ordered
	// mutation domain as publication/removal. Without this lock the initial
	// render-thread snapshot could copy a vector while a publication reallocated
	// it, corrupting the process heap under high import throughput.
	std::lock_guard mutationLock(m_staticPublicationMutationMutex);
	m_activeDrawSetMutationCallback = std::move(callback);
	for (auto& [workloadKey, buffer] : m_activeDrawSetIndices) {
		if (!buffer) continue;
		buffer->SetActiveMutationCallback(
			[this, workloadKey](bool replace, std::uint64_t revision,
				std::shared_ptr<const std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>> entries) {
				if (m_activeDrawSetMutationCallback) {
					m_activeDrawSetMutationCallback(
						workloadKey, replace, revision, std::move(entries));
				}
			});
		if (m_activeDrawSetMutationCallback) {
			m_activeDrawSetMutationCallback(
				workloadKey, true, buffer->MutationRevision(),
				std::make_shared<const std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>>(
					buffer->SnapshotActiveEntries()));
		}
	}
}

void ObjectManager::SetStaticShadowChangeCallback(StaticShadowChangeCallback callback, std::function<float(std::uint32_t)> displacementBound) {
	std::lock_guard mutationLock(m_staticPublicationMutationMutex);
	m_staticShadowChangeCallback = std::move(callback);
	m_templateDisplacementBound = std::move(displacementBound);
}

void ObjectManager::CollectStaticShadowsLocked(const br::render::StaticObjectRemovalPayload& payload, StaticShadowChange& change) const {
	if (!m_staticShadowChangeCallback || payload.shadowSpheres.empty()) return;
	float displacement = 0.0f;
	if (m_templateDisplacementBound) {
		for (const auto meshTemplate : payload.shadowMeshTemplates) {
			const auto [found, inserted] = change.displacement.try_emplace(meshTemplate, 0.0f);
			if (inserted) found->second = m_templateDisplacementBound(meshTemplate);
			displacement = (std::max)(displacement, found->second);
		}
	}
	for (auto sphere : payload.shadowSpheres) {
		sphere.w += displacement * payload.shadowMaxScale;
		change.spheres.push_back(sphere);
	}
}

void ObjectManager::ReportStaticShadowsLocked(StaticShadowChange& change, bool arrived) {
	if (m_staticShadowChangeCallback && !change.spheres.empty())
		m_staticShadowChangeCallback(std::move(change.spheres), DrawSetWriteSequence(), arrived);
	change.spheres.clear();
}

std::uint32_t ObjectManager::ActivateDrawRecordCPU(std::uint32_t drawRecordIndex) {
	if (drawRecordIndex >= m_drawRecordVisibilityGenerations.size()) {
		m_drawRecordVisibilityGenerations.resize(static_cast<std::size_t>(drawRecordIndex) + 1u, 0u);
	}
	auto generation = m_drawRecordVisibilityGenerations[drawRecordIndex] + 1u;
	if (generation == 0u) {
		generation = 1u;
	}
	m_drawRecordVisibilityGenerations[drawRecordIndex] = generation;
	return generation;
}

void ObjectManager::JournalDrawRecordVisibilityRange(std::size_t first, std::size_t count) {
	if (count == 0 || first >= m_drawRecordVisibilityGenerations.size()) return;
	count = (std::min)(count, m_drawRecordVisibilityGenerations.size() - first);
	const auto requiredRows = m_drawRecordVisibilityGenerations.size();
	const auto capacityBytes = CapacityHintBytes(requiredRows, sizeof(std::uint32_t), 4096u);
	m_visibilityGenerationJournal.RequestCapacity(capacityBytes / sizeof(std::uint32_t));
	const auto values = std::span<const std::uint32_t>(
		m_drawRecordVisibilityGenerations.data() + first, count);
	m_drawRecordVisibilityRevision = m_visibilityGenerationJournal.AppendWrite(
		first, std::as_bytes(values), requiredRows);
	m_objectBufferGraphDirty.store(true, std::memory_order_release);
}

std::uint32_t ObjectManager::AdvanceDrawRecordVisibilityGenerationCPU(std::uint32_t drawRecordIndex) {
	if (drawRecordIndex >= m_drawRecordVisibilityGenerations.size()) {
		return 0u;
	}
	auto generation = m_drawRecordVisibilityGenerations[drawRecordIndex] + 1u;
	if (generation == 0u) {
		generation = 1u;
	}
	m_drawRecordVisibilityGenerations[drawRecordIndex] = generation;
	return generation;
}

std::uint32_t ObjectManager::ActivateDrawRecord(std::uint32_t drawRecordIndex) {
	const auto generation = ActivateDrawRecordCPU(drawRecordIndex);
	JournalDrawRecordVisibilityRange(drawRecordIndex, 1u);
	return generation;
}

void ObjectManager::AssignStaticImportTransactionGenerations(br::render::MaterializedStaticImportTransaction& transaction) {
	br::render::MaterializedStaticImportTransaction* transactions[] = { &transaction };
	AssignStaticImportTransactionGenerations(std::span<br::render::MaterializedStaticImportTransaction*>(transactions));
}

void ObjectManager::AssignStaticImportTransactionGenerations(std::span<br::render::MaterializedStaticImportTransaction*> transactions) {
	if (transactions.empty()) {
		return;
	}

	std::size_t activatedDrawRecords = 0;
	const auto activate = [this, &activatedDrawRecords](
		br::render::MaterializedStaticImportTransaction& transaction,
		std::uint32_t drawRecordIndex) -> std::uint32_t {
		transaction.reservation.visibilityDirtyStart =
			(std::min)(transaction.reservation.visibilityDirtyStart, static_cast<std::size_t>(drawRecordIndex));
		transaction.reservation.visibilityDirtyEnd =
			(std::max)(transaction.reservation.visibilityDirtyEnd, static_cast<std::size_t>(drawRecordIndex) + 1u);

		const auto generation = ActivateDrawRecordCPU(drawRecordIndex);
		m_stats.maxDrawRecordIndex = (std::max<std::uint64_t>)(
			m_stats.maxDrawRecordIndex, drawRecordIndex);
		++activatedDrawRecords;
		return generation;
	};

	for (auto* transactionPtr : transactions) {
		if (!transactionPtr) {
			continue;
		}

		auto& transaction = *transactionPtr;
		transaction.reservation.visibilityDirtyStart = std::numeric_limits<std::size_t>::max();
		transaction.reservation.visibilityDirtyEnd = 0;

		// Removal payloads are the canonical per-group draw-record ownership for
		// both legacy imports and recipe views. Recipe transactions intentionally
		// omit ObjectDrawInfo, so deriving activation from drawInfos leaves every
		// recipe entry at generation zero and makes it invisible to culling.
		for (const auto& payload : transaction.removalPayloads) {
			for (const auto drawRecordIndex : payload.drawRecordIndices) {
				activate(transaction, drawRecordIndex);
			}
		}
		for (auto& [workloadKey, entries] : transaction.activeDrawSetInserts) {
			(void)workloadKey;
			for (auto& entry : entries) {
				entry.generation = entry.drawRecordIndex < m_drawRecordVisibilityGenerations.size()
					? m_drawRecordVisibilityGenerations[entry.drawRecordIndex]
					: 0u;
			}
		}
	}
	for (const auto* transactionPtr : transactions) {
		if (!transactionPtr) continue;
		const auto& reservation = transactionPtr->reservation;
		if (reservation.visibilityDirtyStart < reservation.visibilityDirtyEnd) {
			JournalDrawRecordVisibilityRange(reservation.visibilityDirtyStart,
				reservation.visibilityDirtyEnd - reservation.visibilityDirtyStart);
		}
	}

	std::size_t zeroGenerationEntries = 0;
	for (const auto* transactionPtr : transactions) {
		if (!transactionPtr) continue;
		for (const auto& [_, entries] : transactionPtr->activeDrawSetInserts) {
			zeroGenerationEntries += static_cast<std::size_t>(std::ranges::count(entries, 0u,
				&SortedUnsignedIntBuffer::ActiveDrawSetEntry::generation));
		}
	}
	TracyPlot("ObjectManager.StaticImportTransaction.PublishActivatedDrawRecords", static_cast<int64_t>(activatedDrawRecords));
	BT_PLOT("ObjectManager.StaticImportTransaction.PublishActivatedDrawRecords", static_cast<int64_t>(activatedDrawRecords));
	BT_PLOT("ObjectManager.StaticImportTransaction.ZeroGenerationEntries", static_cast<int64_t>(zeroGenerationEntries));
}

void ObjectManager::TombstoneDrawRecord(std::uint32_t drawRecordIndex) {
	if (drawRecordIndex >= m_drawRecordVisibilityGenerations.size()) {
		return;
	}
	AdvanceDrawRecordVisibilityGenerationCPU(drawRecordIndex);
	JournalDrawRecordVisibilityRange(drawRecordIndex, 1u);
}

void ObjectManager::TombstoneDrawRecords(std::span<const std::uint32_t> drawRecordIndices) {
	if (drawRecordIndices.empty()) {
		return;
	}
	TracyPlot("ObjectManager.TombstoneDrawRecords.Requested", static_cast<int64_t>(drawRecordIndices.size()));

	std::vector<std::uint32_t> sortedIndices;
	sortedIndices.reserve(drawRecordIndices.size());
	for (const auto drawRecordIndex : drawRecordIndices) {
		if (drawRecordIndex >= m_drawRecordVisibilityGenerations.size()) {
			continue;
		}
		sortedIndices.push_back(drawRecordIndex);
	}
	if (sortedIndices.empty()) {
		TracyPlot("ObjectManager.TombstoneDrawRecords.Valid", int64_t{ 0 });
		return;
	}
	TracyPlot("ObjectManager.TombstoneDrawRecords.Valid", static_cast<int64_t>(sortedIndices.size()));

	std::sort(sortedIndices.begin(), sortedIndices.end());
	sortedIndices.erase(std::unique(sortedIndices.begin(), sortedIndices.end()), sortedIndices.end());
	TracyPlot("ObjectManager.TombstoneDrawRecords.Unique", static_cast<int64_t>(sortedIndices.size()));
	for (const auto drawRecordIndex : sortedIndices) {
		AdvanceDrawRecordVisibilityGenerationCPU(drawRecordIndex);
	}

	std::size_t runStart = sortedIndices.front();
	std::size_t runCount = 1;
	std::size_t stagedRuns = 0;
	const auto stageRun = [this](std::size_t start, std::size_t count) {
		if (count == 0) {
			return;
		}
		JournalDrawRecordVisibilityRange(start, count);
	};

	for (std::size_t i = 1; i < sortedIndices.size(); ++i) {
		const auto index = static_cast<std::size_t>(sortedIndices[i]);
		if (index == runStart + runCount) {
			++runCount;
			continue;
		}
		stageRun(runStart, runCount);
		++stagedRuns;
		runStart = index;
		runCount = 1;
	}
	stageRun(runStart, runCount);
	++stagedRuns;
	TracyPlot("ObjectManager.TombstoneDrawRecords.StagedRuns", static_cast<int64_t>(stagedRuns));
}

void ObjectManager::AppendActiveDrawSetEntries(
	const DrawWorkloadKey& workloadKey,
	const std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>& entries)
{
	if (entries.empty()) {
		return;
	}
	auto buffer = EnsureActiveDrawSetIndices(workloadKey, entries.size());
	buffer->AppendActiveEntries(entries);
	buffer->SetLiveSize(buffer->LiveSize() + entries.size());
}

Components::ObjectDrawInfo ObjectManager::AddObject(const PerObjectCB& perObjectCB, const Components::MeshInstances* meshInstances) {
	std::vector<br::render::ObjectBuildInfo> objects;
	objects.push_back({ perObjectCB, meshInstances, nullptr });
	auto drawInfos = AddObjectsBulk(objects);
	return drawInfos.empty() ? Components::ObjectDrawInfo{} : std::move(drawInfos.front());
}

std::vector<Components::ObjectDrawInfo> ObjectManager::AddObjectsBulk(const std::vector<br::render::ObjectBuildInfo>& objects) {
	std::vector<Components::ObjectDrawInfo> drawInfos;
	if (objects.empty()) {
		return drawInfos;
	}
	// Rows, draw records, visibility generations and active-set entries must land
	// in one sealed cut, exactly as static transactions do. Unlocked, a seal on a
	// worker could capture the instance-transform journal before these rows and
	// the draw-record/visibility journals after them: the new record then passes
	// the generation check while its transform row is still empty, and the
	// object draws near the origin until the next cut.
	std::lock_guard mutationLock(m_staticPublicationMutationMutex);
	// These records name mesh and CLod rows the caller already added to the
	// geometry journals. Only a Geometry root publishes those rows, and the
	// StaticScene is the sole Geometry root: requiring coverage here makes the
	// draw records wait for it and makes the static import coordinator cut a
	// geometry-only scene (StaticImportCoordinator::DrainGeometryCoverage).
	// A host without a static import runtime never gets that cut.
	RecordGeometryRequirementLocked();

	++m_stats.bulkAddCalls;
	m_stats.objectsSubmitted += objects.size();

	struct PendingDrawRecord {
		size_t objectIndex = 0;
		std::vector<DrawWorkloadKey> workloadKeys;
	};

	drawInfos.resize(objects.size());

	struct ObjectTransformRange {
		size_t first = 0;
		size_t count = 0;
	};

	std::vector<PerObjectCB> perObjectCBs;
	std::vector<DirectX::XMFLOAT4X4> normalMatrices;
	std::vector<ObjectTransformRange> transformRanges;
	transformRanges.reserve(objects.size());

	for (const auto& object : objects) {
		ObjectTransformRange range;
		range.first = perObjectCBs.size();
		if (object.instanceTransforms && !object.instanceTransforms->transforms.empty()) {
			range.count = object.instanceTransforms->transforms.size();
			for (const auto& transform : object.instanceTransforms->transforms) {
				auto perObject = object.perObjectCB;
				perObject.modelMatrix = transform.matrix;
				perObject.prevModelMatrix = transform.matrix;
				perObject.modelInverseMatrix = DirectX::XMMatrixInverse(nullptr, transform.matrix);
				const auto determinant = DirectX::XMMatrixDeterminant(transform.matrix);
				perObject.objectFlags = (perObject.objectFlags & ~OBJECT_FLAG_REVERSE_WINDING) |
					((DirectX::XMVectorGetX(determinant) < 0.0f) ? OBJECT_FLAG_REVERSE_WINDING : 0u);
				perObjectCBs.push_back(perObject);
				normalMatrices.push_back(ComputeNormalMatrixStorage(transform.matrix));
			}
		} else {
			range.count = 1;
			perObjectCBs.push_back(object.perObjectCB);
			normalMatrices.push_back(ComputeNormalMatrixStorage(object.perObjectCB.modelMatrix));
		}
		transformRanges.push_back(range);
	}

	m_stats.perObjectRowsAllocated += perObjectCBs.size();
	m_stats.perInstanceTransformRowsAllocated += perObjectCBs.size();
	m_stats.normalMatrixRowsAllocated += normalMatrices.size();

	std::uint64_t reserveUs = 0;
	if (!perObjectCBs.empty()) {
		const auto reserveBegin = std::chrono::steady_clock::now();
		const auto perObjectBytes = perObjectCBs.size() * sizeof(PerObjectCB);
		const auto instanceTransformBytes = perObjectCBs.size() * sizeof(PerInstanceTransformCB);
		const auto normalMatrixBytes = normalMatrices.size() * sizeof(DirectX::XMFLOAT4X4);
		m_perObjectBuffers->ReserveBytes(perObjectBytes);
		m_perInstanceTransformBuffers->ReserveBytes(instanceTransformBytes);
		m_normalMatrixBuffer->ReserveBytes(normalMatrixBytes);
		m_stats.bulkReservedPerObjectBytes += perObjectBytes;
		m_stats.bulkReservedInstanceTransformBytes += instanceTransformBytes;
		m_stats.bulkReservedNormalMatrixRows += normalMatrices.size();
		reserveUs += static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - reserveBegin).count());
	}

	auto normalMatrixViews = m_normalMatrixBuffer->AddDataBatch(normalMatrices.data(), normalMatrices.size(), sizeof(DirectX::XMFLOAT4X4));
	for (size_t i = 0; i < perObjectCBs.size() && i < normalMatrixViews.size(); ++i) {
		perObjectCBs[i].normalMatrixBufferIndex = static_cast<uint32_t>(normalMatrixViews[i]->GetOffset() / sizeof(DirectX::XMFLOAT4X4));
	}
	auto perObjectViews = m_perObjectBuffers->AddDataBatch(perObjectCBs.data(), perObjectCBs.size(), sizeof(PerObjectCB));
	auto instanceTransformViews = m_perInstanceTransformBuffers->AddDataBatch(perObjectCBs.data(), perObjectCBs.size(), sizeof(PerInstanceTransformCB));
	const std::array rowViews{ &perObjectViews, &instanceTransformViews, &normalMatrixViews }; // in the order of kMovedRowVariants
	for (std::size_t i = 0; i < rowViews.size(); ++i) {
		const auto sequence = MovedRowBuffer(i)->VersionedGraphWriteSequence();
		for (const auto& view : *rowViews[i])
			if (view) m_movedRows[i].Allocated(view->GetOffset() / m_movedRows[i].Stride(), sequence);
	}

	std::vector<InstanceDrawRecordCB> drawRecords;
	std::vector<PendingDrawRecord> pendingDrawRecords;
	std::vector<std::uint32_t> skinnedPlacements;
	std::unordered_map<DrawWorkloadKey, std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>, DrawWorkloadKey::Hasher> activeDrawSetInserts;

	size_t expectedDraws = 0;
	for (const auto& object : objects) {
		if (object.meshInstances) {
			const size_t instanceCount = (object.instanceTransforms && !object.instanceTransforms->transforms.empty())
				? object.instanceTransforms->transforms.size()
				: 1u;
			m_stats.meshTemplateRowsReferenced += object.meshInstances->meshInstances.size();
			expectedDraws += object.meshInstances->meshInstances.size() * instanceCount;
		}
	}
	drawRecords.reserve(expectedDraws);
	pendingDrawRecords.reserve(expectedDraws);

	for (size_t objectIndex = 0; objectIndex < objects.size(); ++objectIndex) {
		const auto& object = objects[objectIndex];
		auto& drawInfo = drawInfos[objectIndex];

		if (objectIndex >= transformRanges.size()) {
			continue;
		}
		const auto transformRange = transformRanges[objectIndex];
		if (transformRange.count == 0 ||
			transformRange.first >= perObjectViews.size() ||
			transformRange.first >= normalMatrixViews.size()) {
			continue;
		}

		auto& perObjectCBview = perObjectViews[transformRange.first];
		auto& normalMatrixView = normalMatrixViews[transformRange.first];
		const uint32_t perObjectIndex = static_cast<uint32_t>(perObjectCBview->GetOffset() / sizeof(PerObjectCB));

		drawInfo.perObjectCBView = perObjectCBview;
		drawInfo.perObjectCBIndex = perObjectIndex;
		drawInfo.normalMatrixView = normalMatrixView;
		drawInfo.normalMatrixIndex = static_cast<uint32_t>(normalMatrixView->GetOffset() / sizeof(DirectX::XMFLOAT4X4));
		drawInfo.perObjectCBViews.reserve(transformRange.count);
		drawInfo.perInstanceTransformViews.reserve(transformRange.count);
		drawInfo.normalMatrixViews.reserve(transformRange.count);
		for (size_t i = 0; i < transformRange.count; ++i) {
			const auto transformViewIndex = transformRange.first + i;
			if (transformViewIndex < perObjectViews.size()) {
				drawInfo.perObjectCBViews.push_back(perObjectViews[transformViewIndex]);
			}
			if (transformViewIndex < instanceTransformViews.size()) {
				drawInfo.perInstanceTransformViews.push_back(instanceTransformViews[transformViewIndex]);
			}
			if (transformViewIndex < normalMatrixViews.size()) {
				drawInfo.normalMatrixViews.push_back(normalMatrixViews[transformViewIndex]);
			}
		}

		if (object.meshInstances == nullptr) {
			continue;
		}

		drawInfo.drawInfo.indices.reserve(object.meshInstances->meshInstances.size());
		drawInfo.drawInfo.views.reserve(object.meshInstances->meshInstances.size());
		drawInfo.drawInfo.drawWorkloadKeysPerDraw.reserve(object.meshInstances->meshInstances.size());
		drawInfo.meshTemplateIndices.reserve(object.meshInstances->meshInstances.size());
		drawInfo.instanceDrawRecordIndices.reserve(object.meshInstances->meshInstances.size() * transformRange.count);
		drawInfo.instanceDrawRecordViews.reserve(object.meshInstances->meshInstances.size() * transformRange.count);

		std::vector<SkinnedAssembly> windAssemblies;
		for (const auto& meshInstance : object.meshInstances->meshInstances) {
			if (!meshInstance || meshInstance->GetPerMeshInstanceBufferView() == nullptr) continue;
			const auto& row = meshInstance->GetPerMeshInstanceBufferData();
			AddSkinnedTemplate(windAssemblies, WindSlotsOf(*meshInstance), row.boundingSphere, row.deformedBoundsScale);
		}
		FitSkinnedAssemblies(windAssemblies);
		std::vector<std::uint32_t> firstPlacements(windAssemblies.size()); // of the current transform
		std::vector<SkinnedAssemblyPlacementGPU> objectPlacements;
		const std::uint64_t objectID = (static_cast<std::uint64_t>(object.perObjectCB.stableSceneIdHi) << 32u) | object.perObjectCB.stableSceneIdLo;

		for (size_t transformIndex = 0; transformIndex < transformRange.count; ++transformIndex) {
			const auto transformViewIndex = transformRange.first + transformIndex;
			if (transformViewIndex >= perObjectViews.size() || transformViewIndex >= instanceTransformViews.size()) {
				continue;
			}
			const uint32_t instanceTransformIndex = static_cast<uint32_t>(instanceTransformViews[transformViewIndex]->GetOffset() / sizeof(PerInstanceTransformCB));
			for (std::size_t assemblyIndex = 0; assemblyIndex < windAssemblies.size(); ++assemblyIndex) {
				const SkinnedAssembly& assembly = windAssemblies[assemblyIndex];
				objectPlacements.clear();
				for (std::uint32_t slot = 0; slot < assembly.slots->size(); ++slot) {
					objectPlacements.push_back(SkinnedPlacementOf(assembly, slot, instanceTransformIndex, 0u, objectID, static_cast<std::uint32_t>(transformIndex)));
				}
				firstPlacements[assemblyIndex] = AllocateSkinnedAssemblyPlacements(objectPlacements);
				for (std::uint32_t slot = 0; slot < assembly.slots->size(); ++slot) {
					drawInfo.skinnedAssemblyPlacementIndices.push_back(firstPlacements[assemblyIndex] + slot);
					skinnedPlacements.push_back(firstPlacements[assemblyIndex] + slot);
				}
			}
			for (size_t meshInstanceIndex = 0; meshInstanceIndex < object.meshInstances->meshInstances.size(); ++meshInstanceIndex) {
				auto& meshInstance = object.meshInstances->meshInstances[meshInstanceIndex];
				if (!meshInstance) {
					continue;
				}
				auto& mesh = meshInstance->GetMesh();
				if (meshInstance->GetPerMeshInstanceBufferView() == nullptr) {
					spdlog::warn(
						"ObjectManager::AddObjectsBulk: skipping mesh instance with no per-mesh-instance buffer view objectIndex={} meshInstanceIndex={}",
						objectIndex,
						meshInstanceIndex);
					continue;
				}
				const uint32_t meshTemplateIndex = static_cast<uint32_t>(meshInstance->GetPerMeshInstanceBufferOffset() / sizeof(PerMeshInstanceCB));
				InstanceDrawRecordCB drawRecord{};
				drawRecord.meshTemplateIndex = meshTemplateIndex;
				drawRecord.instanceTransformIndex = instanceTransformIndex;
				drawRecord.skinnedAssemblyPlacementIndex = 0xFFFFFFFFu;
				if (const SkinnedAssembly* assembly = FindSkinnedAssembly(windAssemblies, WindSlotsOf(*meshInstance))) {
					drawRecord.skinnedAssemblyPlacementIndex = firstPlacements[static_cast<std::size_t>(assembly - windAssemblies.data())];
				}
				drawRecord.skinningTypeSlot = meshInstance->GetPerMeshInstanceBufferData().skinningInstanceSlot;
				const uint64_t meshIdentity = mesh->GetGlobalID();
				drawRecord.expectedMeshIdentityLo = static_cast<uint32_t>(meshIdentity);
				drawRecord.expectedMeshIdentityHi = static_cast<uint32_t>(meshIdentity >> 32u);
				drawRecords.push_back(drawRecord);
				if (transformIndex == 0) {
					drawInfo.meshTemplateIndices.push_back(meshTemplateIndex);
				}
				PendingDrawRecord pendingDrawRecord;
				pendingDrawRecord.objectIndex = objectIndex;
				auto material = meshInstance->GetEffectiveMaterial();
				if (!material) {
					material = mesh->material;
				}
				ForEachMeshDrawWorkload(*mesh, *material, [&](const DrawWorkloadKey& workloadKey) {
					pendingDrawRecord.workloadKeys.push_back(workloadKey);
				});
				pendingDrawRecords.push_back(std::move(pendingDrawRecord));
			}
		}
	}

	if (!drawRecords.empty()) {
		const auto reserveBegin = std::chrono::steady_clock::now();
		const auto drawRecordBytes = drawRecords.size() * sizeof(InstanceDrawRecordCB);
		m_instanceDrawRecordBuffers->ReserveBytes(drawRecordBytes);
		m_stats.bulkReservedDrawRecordBytes += drawRecordBytes;
		reserveUs += static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - reserveBegin).count());
		auto drawRecordViews = m_instanceDrawRecordBuffers->AddDataBatch(drawRecords.data(), drawRecords.size(), sizeof(InstanceDrawRecordCB));
		m_stats.instanceDrawRecordsAllocated += drawRecordViews.size();
		for (size_t drawRecordViewIndex = 0; drawRecordViewIndex < drawRecordViews.size() && drawRecordViewIndex < pendingDrawRecords.size(); ++drawRecordViewIndex) {
			const auto& pendingDrawRecord = pendingDrawRecords[drawRecordViewIndex];
			auto& drawInfo = drawInfos[pendingDrawRecord.objectIndex];
			auto& view = drawRecordViews[drawRecordViewIndex];
			const auto drawRecordIndex = static_cast<unsigned int>(view->GetOffset() / sizeof(InstanceDrawRecordCB));
			if (drawRecordIndex > org::clod::PackedVisibleClusterInstanceMask) {
				spdlog::warn("ObjectManager::AddObjectsBulk: instance draw record index {} exceeds packed visible-cluster 22-bit capacity", drawRecordIndex);
			}
			m_stats.maxDrawRecordIndex = std::max<std::uint64_t>(m_stats.maxDrawRecordIndex, drawRecordIndex);
			const auto drawRecordGeneration = ActivateDrawRecord(drawRecordIndex);

			drawInfo.drawInfo.indices.push_back(drawRecordIndex);
			drawInfo.drawInfo.views.push_back(view);
			drawInfo.drawInfo.drawWorkloadKeysPerDraw.push_back(pendingDrawRecord.workloadKeys);
			drawInfo.instanceDrawRecordIndices.push_back(drawRecordIndex);
			drawInfo.instanceDrawRecordViews.push_back(view);
			for (const auto& workloadKey : pendingDrawRecord.workloadKeys) {
				activeDrawSetInserts[workloadKey].push_back(SortedUnsignedIntBuffer::ActiveDrawSetEntry{
					.drawRecordIndex = drawRecordIndex,
					.generation = drawRecordGeneration
				});
				AppendActiveDrawSetRemoval(drawInfo, workloadKey, drawRecordIndex);
			}
		}
	}

	++m_stats.bulkReserveCalls;
	m_stats.bulkReserveUs += reserveUs;
	ActivateSkinnedPlacementsLocked(std::move(skinnedPlacements));

	for (const auto& [workloadKey, entries] : activeDrawSetInserts) {
		if (!entries.empty()) {
			const auto insertBegin = std::chrono::steady_clock::now();
			AppendActiveDrawSetEntries(workloadKey, entries);
			const auto insertEnd = std::chrono::steady_clock::now();
			m_stats.activeDrawSetInsertCalls += 1;
			m_stats.activeDrawSetInsertIndices += entries.size();
			m_stats.activeDrawSetInsertUs += static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::microseconds>(insertEnd - insertBegin).count());
		}
	}

	return drawInfos;
}

br::render::PreparedStaticGroupsBulkPlan ObjectManager::PrepareStaticGroupsBulkPlan(const std::vector<br::render::StaticGroupBuildInfo>& groups) {
	br::render::PreparedStaticGroupsBulkPlan plan;
	PrepareStaticGroupsBulkPlanInPlace(plan, groups);
	return plan;
}

void ObjectManager::PrepareStaticGroupCommitResourcesAsync(const br::render::PreparedStaticGroupsBulkPlan& plan) {
	ZoneScopedN("ObjectManager::PrepareStaticGroupCommitResourcesAsync");
	if (plan.groups.empty()) {
		return;
	}

	const size_t transformRows = static_cast<size_t>(plan.transformRows);
	const size_t drawRecords = static_cast<size_t>(plan.drawRecords);
	TracyPlot("ObjectManager.StaticCommitResourceRequest.Groups", static_cast<int64_t>(plan.groups.size()));
	TracyPlot("ObjectManager.StaticCommitResourceRequest.TransformRows", static_cast<int64_t>(transformRows));
	TracyPlot("ObjectManager.StaticCommitResourceRequest.DrawRecords", static_cast<int64_t>(drawRecords));
	if (transformRows != 0) {
		{
			ZoneScopedN("ObjectManager::PrepareStaticGroupCommitResourcesAsync::RequestPerObject");
			const auto bytes = ReserveBytesWithStaticImportHeadroom(transformRows * sizeof(PerObjectCB), 512ull * 1024ull);
			TracyPlot("ObjectManager.StaticCommitResourceRequest.PerObjectBytes", static_cast<int64_t>(bytes));
			m_perObjectBuffers->RequestAsyncReserveBytes(bytes);
		}
		{
			ZoneScopedN("ObjectManager::PrepareStaticGroupCommitResourcesAsync::RequestInstanceTransform");
			const auto bytes = ReserveBytesWithStaticImportHeadroom(transformRows * sizeof(PerInstanceTransformCB), 512ull * 1024ull);
			TracyPlot("ObjectManager.StaticCommitResourceRequest.InstanceTransformBytes", static_cast<int64_t>(bytes));
			m_perInstanceTransformBuffers->RequestAsyncReserveBytes(bytes);
		}
		{
			ZoneScopedN("ObjectManager::PrepareStaticGroupCommitResourcesAsync::RequestNormalMatrix");
			const auto bytes = ReserveBytesWithStaticImportHeadroom(transformRows * sizeof(DirectX::XMFLOAT4X4), 512ull * 1024ull);
			TracyPlot("ObjectManager.StaticCommitResourceRequest.NormalMatrixBytes", static_cast<int64_t>(bytes));
			m_normalMatrixBuffer->RequestAsyncReserveBytes(bytes);
		}
	}
	if (drawRecords != 0) {
		{
			ZoneScopedN("ObjectManager::PrepareStaticGroupCommitResourcesAsync::RequestInstanceDrawRecord");
			const auto bytes = ReserveBytesWithStaticImportHeadroom(drawRecords * sizeof(InstanceDrawRecordCB), 1024ull * 1024ull);
			TracyPlot("ObjectManager.StaticCommitResourceRequest.InstanceDrawRecordBytes", static_cast<int64_t>(bytes));
			m_instanceDrawRecordBuffers->RequestAsyncReserveBytes(bytes);
		}
	}
}

br::render::StaticImportPacketPlan ObjectManager::PrepareStaticImportPacketPlan(const std::vector<br::render::StaticGroupBuildInfo>& groups) {
	br::render::StaticImportPacketPlan plan;
	plan.prepared = PrepareStaticGroupsBulkPlan(groups);
	return plan;
}

void ObjectManager::RequestStaticImportPacketResources(const br::render::StaticImportPacketPlan& plan) {
	ZoneScopedN("ObjectManager::RequestStaticImportPacketResources");
	PrepareStaticGroupCommitResourcesAsync(plan.prepared);
}

br::render::StaticImportBuildBatch ObjectManager::PrepareStaticImportBuildBatch(const std::vector<br::render::StaticGroupBuildInfo>& groups) {
	br::render::StaticImportBuildBatch build = AcquireStaticImportBuildScratch();
	PrepareStaticGroupsBulkPlanInPlace(build.prepared, groups);
	FinalizeStaticImportBuildBatch(build);
	return build;
}

void ObjectManager::FinalizeStaticImportBuildBatch(br::render::StaticImportBuildBatch& build) {
	BT_ZONE_SCOPE("ObjectManager::FinalizeStaticImportBuildBatch");
	if (build.finalized) {
		return;
	}

	{
		BT_ZONE_SCOPE("ObjectManager::FinalizeStaticImportBuildBatch::ResetMetadata");
		build.transformCounts.clear();
		build.drawRecordCounts.clear();
		build.activeReserveCounts.clear();
		build.activeWorkloadKeys.clear();
		build.activeWorkloadRoutesByGroup.clear();
		build.transformCounts.reserve(build.prepared.groups.size());
		build.drawRecordCounts.reserve(build.prepared.groups.size());
		build.activeWorkloadRoutesByGroup.reserve(build.prepared.groups.size());
		build.drawRecords = 0;
		build.activeInsertIndices = 0;
		build.preparedBytes = build.prepared.preparedBytes;
	}

	std::unordered_map<DrawWorkloadKey, std::uint32_t, DrawWorkloadKey::Hasher> workloadSlots;
	for (auto& group : build.prepared.groups) {
		{
			BT_ZONE_SCOPE("ObjectManager::FinalizeStaticImportBuildBatch::EnsureGroupWorkloadRoutes");
			if (group.WorkloadRouteRanges().size() != group.MeshTemplates().size()) {
				BuildPreparedStaticGroupWorkloadRoutes(group);
			}
		}
		const auto transforms = group.PerObjectRows().size();
		const auto meshTemplates = group.MeshTemplates();
		{
			BT_ZONE_SCOPE("ObjectManager::FinalizeStaticImportBuildBatch::CollectGroupCounts");
			const auto records = transforms * meshTemplates.size();
			build.transformCounts.push_back(transforms);
			build.drawRecordCounts.push_back(records);
			build.drawRecords += records;
		}
		{
			BT_ZONE_SCOPE("ObjectManager::FinalizeStaticImportBuildBatch::BuildTransactionWorkloadRoutes");
			auto& groupRoutes = build.activeWorkloadRoutesByGroup.emplace_back();
			const auto uniqueWorkloadKeys = group.UniqueWorkloadKeys();
			groupRoutes.reserve(uniqueWorkloadKeys.size());
			for (const auto& workloadKey : uniqueWorkloadKeys) {
				auto [slotIt, inserted] = workloadSlots.try_emplace(
					workloadKey, static_cast<std::uint32_t>(build.activeWorkloadKeys.size()));
				if (inserted) {
					build.activeWorkloadKeys.push_back(workloadKey);
				}
				groupRoutes.push_back(slotIt->second);
			}
		}
		{
			BT_ZONE_SCOPE("ObjectManager::FinalizeStaticImportBuildBatch::AccumulateActiveReserves");
			for (std::size_t meshIndex = 0; meshIndex < meshTemplates.size(); ++meshIndex) {
				const auto workloadKeys = meshIndex < group.workloadKeysByMeshTemplate.size()
					? std::span<const DrawWorkloadKey>{ group.workloadKeysByMeshTemplate[meshIndex] }
					: meshTemplates[meshIndex].WorkloadKeys();
				for (const auto& workloadKey : workloadKeys) {
					build.activeReserveCounts[workloadKey] += transforms;
					build.activeInsertIndices += transforms;
				}
			}
		}
	}
	build.finalized = true;
}

br::render::StaticImportBuildBatch ObjectManager::FinalizeStaticRecipeBuild(br::render::StaticRecipeView view) {
	ZoneScopedN("ObjectManager::FinalizeStaticRecipeBuild");
	br::render::StaticImportBuildBatch build;
	build.prepared.groups = std::move(view.groups);
	build.prepared.transformRows = view.transformRows;
	build.prepared.drawRecords = view.drawRecords;
	build.prepared.preparedBytes = view.mappedBytes;
	FinalizeStaticImportBuildBatch(build);
	return build;
}

void ObjectManager::RequestStaticImportTransactionResources(const br::render::StaticImportBuildBatch& build) {
	ZoneScopedN("ObjectManager::RequestStaticImportTransactionResources");
	PrepareStaticGroupCommitResourcesAsync(build.prepared);
}

br::render::StaticImportResourceProbe ObjectManager::CreateStaticImportResourceProbe() const {
	ZoneScopedN("ObjectManager::CreateStaticImportResourceProbe");
	br::render::StaticImportResourceProbe probe;
	{
		BT_ZONE_SCOPE("ObjectManager::CreateStaticImportResourceProbe::SnapshotNormalMatrix");
		probe.normalMatrix = m_normalMatrixBuffer->SnapshotAllocationProbe();
		BT_ZONE_VALUE(static_cast<int64_t>(probe.normalMatrix.freeBlocks.size()));
		TracyPlot("ObjectManager.StaticImportResourceProbe.NormalMatrixFreeBlocks", static_cast<int64_t>(probe.normalMatrix.freeBlocks.size()));
	}
	{
		BT_ZONE_SCOPE("ObjectManager::CreateStaticImportResourceProbe::SnapshotPerObject");
		probe.perObject = m_perObjectBuffers->SnapshotAllocationProbe();
		BT_ZONE_VALUE(static_cast<int64_t>(probe.perObject.freeBlocks.size()));
		TracyPlot("ObjectManager.StaticImportResourceProbe.PerObjectFreeBlocks", static_cast<int64_t>(probe.perObject.freeBlocks.size()));
	}
	{
		BT_ZONE_SCOPE("ObjectManager::CreateStaticImportResourceProbe::SnapshotInstanceTransform");
		probe.instanceTransform = m_perInstanceTransformBuffers->SnapshotAllocationProbe();
		BT_ZONE_VALUE(static_cast<int64_t>(probe.instanceTransform.freeBlocks.size()));
		TracyPlot("ObjectManager.StaticImportResourceProbe.InstanceTransformFreeBlocks", static_cast<int64_t>(probe.instanceTransform.freeBlocks.size()));
	}
	{
		BT_ZONE_SCOPE("ObjectManager::CreateStaticImportResourceProbe::SnapshotInstanceDrawRecord");
		probe.instanceDrawRecord = m_instanceDrawRecordBuffers->SnapshotAllocationProbe();
		BT_ZONE_VALUE(static_cast<int64_t>(probe.instanceDrawRecord.freeBlocks.size()));
		TracyPlot("ObjectManager.StaticImportResourceProbe.InstanceDrawRecordFreeBlocks", static_cast<int64_t>(probe.instanceDrawRecord.freeBlocks.size()));
	}
	return probe;
}

br::render::StaticImportResourceProbeStatus ObjectManager::ProbeStaticImportTransactionResources(
	br::render::StaticImportBuildBatch& build,
	br::render::StaticImportResourceProbe& probe)
{
	ZoneScopedN("ObjectManager::ProbeStaticImportTransactionResources");
	{
		ZoneScopedN("ObjectManager::ProbeStaticImportTransactionResources::FinalizeBuildBatch");
		FinalizeStaticImportBuildBatch(build);
		if (build.prepared.groups.empty()) {
			return br::render::StaticImportResourceProbeStatus::Empty;
		}
	}

	{
		ZoneScopedN("ObjectManager::ProbeStaticImportTransactionResources::RequestResources");
		RequestStaticImportTransactionResources(build);
	}
	{
		ZoneScopedN("ObjectManager::ProbeStaticImportTransactionResources::RequestActiveDrawSetReserves");
		for (const auto& [workloadKey, count] : build.activeReserveCounts) {
			auto buffer = EnsureActiveDrawSetIndices(workloadKey, static_cast<std::size_t>(count));
			buffer->RequestAsyncReserveCapacity(static_cast<std::uint64_t>(buffer->Size()) + count);
		}
	}

	{
		ZoneScopedN("ObjectManager::ProbeStaticImportTransactionResources::ProbeResources");
		const std::size_t transformRows = SumCounts(build.transformCounts);
		const std::size_t drawRecordRows = SumCounts(build.drawRecordCounts);
		const std::size_t normalMatrixBytes = transformRows * sizeof(DirectX::XMFLOAT4X4);
		const std::size_t perObjectBytes = transformRows * sizeof(PerObjectCB);
		const std::size_t instanceTransformBytes = transformRows * sizeof(PerInstanceTransformCB);
		const std::size_t instanceDrawRecordBytes = drawRecordRows * sizeof(InstanceDrawRecordCB);
		if (!org::DynamicBuffer::CanConsumeAllocationProbeBytes(probe.normalMatrix, normalMatrixBytes)) {
			return br::render::StaticImportResourceProbeStatus::PendingNormalMatrix;
		}
		if (!org::DynamicBuffer::CanConsumeAllocationProbeBytes(probe.perObject, perObjectBytes)) {
			return br::render::StaticImportResourceProbeStatus::PendingPerObject;
		}
		if (!org::DynamicBuffer::CanConsumeAllocationProbeBytes(probe.instanceTransform, instanceTransformBytes)) {
			return br::render::StaticImportResourceProbeStatus::PendingInstanceTransform;
		}
		if (!org::DynamicBuffer::CanConsumeAllocationProbeBytes(probe.instanceDrawRecord, instanceDrawRecordBytes)) {
			return br::render::StaticImportResourceProbeStatus::PendingDrawRecord;
		}

		const bool consumedNormalMatrix = org::DynamicBuffer::TryConsumeAllocationProbeBytes(probe.normalMatrix, normalMatrixBytes);
		const bool consumedPerObject = org::DynamicBuffer::TryConsumeAllocationProbeBytes(probe.perObject, perObjectBytes);
		const bool consumedInstanceTransform = org::DynamicBuffer::TryConsumeAllocationProbeBytes(probe.instanceTransform, instanceTransformBytes);
		const bool consumedInstanceDrawRecord = org::DynamicBuffer::TryConsumeAllocationProbeBytes(probe.instanceDrawRecord, instanceDrawRecordBytes);
		assert(consumedNormalMatrix);
		assert(consumedPerObject);
		assert(consumedInstanceTransform);
		assert(consumedInstanceDrawRecord);
		(void)consumedNormalMatrix;
		(void)consumedPerObject;
		(void)consumedInstanceTransform;
		(void)consumedInstanceDrawRecord;
	}

	return br::render::StaticImportResourceProbeStatus::Ready;
}

br::render::StaticImportReservationStatus ObjectManager::TryReserveStaticImportTransaction(
	br::render::StaticImportBuildBatch build,
	br::render::StaticImportReservation& reservation)
{
	ZoneScopedN("ObjectManager::TryReserveStaticImportTransaction");
	std::vector<br::render::StaticImportBuildBatch> builds;
	builds.push_back(std::move(build));
	std::vector<br::render::StaticImportReservation> reservations;
	const auto statuses = TryReserveStaticImportTransactionsBatch(builds, reservations);
	if (!reservations.empty()) {
		reservation = std::move(reservations.front());
	} else {
		reservation = {};
	}
	return statuses.empty() ? br::render::StaticImportReservationStatus::Empty : statuses.front();
}

std::vector<br::render::StaticImportReservationStatus> ObjectManager::TryReserveStaticImportTransactionsBatch(
	std::vector<br::render::StaticImportBuildBatch>& builds,
	std::vector<br::render::StaticImportReservation>& reservations)
{
	ZoneScopedN("ObjectManager::TryReserveStaticImportTransactionsBatch");
	std::vector<br::render::StaticImportBuildBatch*> buildPtrs;
	buildPtrs.reserve(builds.size());
	for (auto& build : builds) {
		buildPtrs.push_back(std::addressof(build));
	}
	auto statuses = TryReserveStaticImportTransactionsInPlace(buildPtrs, reservations);
	for (std::size_t i = 0; i < builds.size() && i < reservations.size() && i < statuses.size(); ++i) {
		if (statuses[i] == br::render::StaticImportReservationStatus::Ready) {
			reservations[i].build = std::move(builds[i]);
		}
	}
	return statuses;
}

std::vector<br::render::StaticImportReservationStatus> ObjectManager::TryReserveStaticImportTransactionsInPlace(
	std::span<br::render::StaticImportBuildBatch*> builds,
	std::vector<br::render::StaticImportReservation>& reservations)
{
	ZoneScopedN("ObjectManager::TryReserveStaticImportTransactionsInPlace");
	std::vector<br::render::StaticImportReservationStatus> statuses(builds.size(), br::render::StaticImportReservationStatus::Empty);
	reservations.clear();
	reservations.resize(builds.size());
	if (builds.empty()) {
		return statuses;
	}

	for (auto* buildPtr : builds) {
		if (!buildPtr) {
			continue;
		}
		auto& build = *buildPtr;
		FinalizeStaticImportBuildBatch(build);
		if (build.prepared.groups.empty()) {
			continue;
		}
	}
	// Active-list capacity is requested by ProbeStaticImportTransactionResources
	// before the immutable batch is admitted to a preparation worker. Repeating
	// EnsureActiveDrawSetIndices here would mutate the manager's workload map from
	// concurrent workers. The graph-owned active-list successor remains the
	// authoritative capacity publication boundary.

	std::size_t readyCount = 0;
	std::uint64_t readyDrawRecords = 0;
	std::uint64_t readyBytes = 0;
	std::size_t pendingCount = 0;
	for (std::size_t buildIndex = 0; buildIndex < builds.size(); ++buildIndex) {
		auto* buildPtr = builds[buildIndex];
		auto& reservation = reservations[buildIndex];
		reservation = {};
		if (!buildPtr) {
			statuses[buildIndex] = br::render::StaticImportReservationStatus::Empty;
			continue;
		}
		auto& build = *buildPtr;
		if (build.prepared.groups.empty()) {
			statuses[buildIndex] = br::render::StaticImportReservationStatus::Empty;
			continue;
		}

		std::vector<org::DynamicBuffer::PagedAllocation> normalRanges;
		std::vector<org::DynamicBuffer::PagedAllocation> perObjectRanges;
		std::vector<org::DynamicBuffer::PagedAllocation> instanceTransformRanges;
		std::vector<org::DynamicBuffer::PagedAllocation> drawRecordRanges;
		if (!m_normalMatrixBuffer->TryAllocateRangesBatch(
				build.transformCounts,
				sizeof(DirectX::XMFLOAT4X4),
				normalRanges,
				org::DynamicBuffer::ReadyResizePublishMode::DoNotPublish)) {
			statuses[buildIndex] = br::render::StaticImportReservationStatus::PendingResources;
			++pendingCount;
			continue;
		}
		if (!m_perObjectBuffers->TryAllocateRangesBatch(
				build.transformCounts,
				sizeof(PerObjectCB),
				perObjectRanges,
				org::DynamicBuffer::ReadyResizePublishMode::DoNotPublish)) {
			m_normalMatrixBuffer->DeallocatePages(normalRanges);
			statuses[buildIndex] = br::render::StaticImportReservationStatus::PendingResources;
			++pendingCount;
			continue;
		}
		if (!m_perInstanceTransformBuffers->TryAllocateRangesBatch(
				build.transformCounts,
				sizeof(PerInstanceTransformCB),
				instanceTransformRanges,
				org::DynamicBuffer::ReadyResizePublishMode::DoNotPublish)) {
			m_normalMatrixBuffer->DeallocatePages(normalRanges);
			m_perObjectBuffers->DeallocatePages(perObjectRanges);
			statuses[buildIndex] = br::render::StaticImportReservationStatus::PendingResources;
			++pendingCount;
			continue;
		}
		if (!m_instanceDrawRecordBuffers->TryAllocateRangesBatch(
				build.drawRecordCounts,
				sizeof(InstanceDrawRecordCB),
				drawRecordRanges,
				org::DynamicBuffer::ReadyResizePublishMode::DoNotPublish)) {
			m_normalMatrixBuffer->DeallocatePages(normalRanges);
			m_perObjectBuffers->DeallocatePages(perObjectRanges);
			m_perInstanceTransformBuffers->DeallocatePages(instanceTransformRanges);
			statuses[buildIndex] = br::render::StaticImportReservationStatus::PendingResources;
			++pendingCount;
			continue;
		}

		reservation.id = m_nextStaticImportTransactionID.fetch_add(1, std::memory_order_relaxed);
		reservation.transformCounts = build.transformCounts;
		reservation.drawRecordCounts = build.drawRecordCounts;
		reservation.normalMatrixRanges = std::move(normalRanges);
		reservation.perObjectRanges = std::move(perObjectRanges);
		reservation.instanceTransformRanges = std::move(instanceTransformRanges);
		reservation.instanceDrawRecordRanges = std::move(drawRecordRanges);
		reservation.perObjectBuffer = m_perObjectBuffers;
		reservation.instanceTransformBuffer = m_perInstanceTransformBuffers;
		reservation.normalMatrixBuffer = m_normalMatrixBuffer;
		reservation.instanceDrawRecordBuffer = m_instanceDrawRecordBuffers;
		reservation.groupCount = build.prepared.groups.size();
		reservation.preparedBytes = build.preparedBytes;
		reservation.drawRecords = build.drawRecords;

		statuses[buildIndex] = br::render::StaticImportReservationStatus::Ready;
		++readyCount;
		readyDrawRecords += reservation.drawRecords;
		readyBytes += reservation.preparedBytes;
	}

	TracyPlot("ObjectManager.StaticImportTransaction.BatchReserved", static_cast<int64_t>(readyCount));
	TracyPlot("ObjectManager.StaticImportTransaction.BatchReservedDrawRecords", static_cast<int64_t>(readyDrawRecords));
	TracyPlot("ObjectManager.StaticImportTransaction.BatchReservedBytes", static_cast<int64_t>(readyBytes));
	TracyPlot("ObjectManager.StaticImportTransaction.BatchPendingResources", static_cast<int64_t>(pendingCount));
	TracyPlot("ObjectManager.StaticImportTransaction.BatchBlockedAfterPending", int64_t{ 0 });
	return statuses;
}

br::render::MaterializedStaticImportTransaction ObjectManager::MaterializeStaticImportTransaction(br::render::StaticImportReservation reservation) const {
	return MaterializeStaticImportTransaction(std::move(reservation), reservation.build);
}

br::render::MaterializedStaticImportTransaction ObjectManager::MaterializeStaticImportTransaction(
	br::render::StaticImportReservation&& reservation,
	br::render::StaticImportBuildBatch& buildScratch) const
{
	BT_ZONE_SCOPE("ObjectManager::MaterializeStaticImportTransaction");

	const auto materializeBegin = std::chrono::steady_clock::now();
	br::render::MaterializedStaticImportTransaction transaction;
	const auto& build = buildScratch;
	const bool reservationOwnsBuildScratch = std::addressof(buildScratch) == std::addressof(reservation.build);
	const auto groupCount = build.prepared.groups.size();

	const auto legacyDrawInfoCount = static_cast<std::size_t>(std::ranges::count_if(
		build.prepared.groups,
		[](const br::render::PreparedStaticGroupInfo& group) { return !group.IsRecipeView(); }));
	transaction.drawInfos.reserve(legacyDrawInfoCount);
	transaction.drawInfoIndicesByGroup.assign(groupCount, UINT32_MAX);
	transaction.removalPayloads.resize(groupCount);
	transaction.activeDrawSetRemovalStorage =
		std::make_shared<br::render::StaticObjectRemovalPayload::ActiveDrawSetRemovalStorage>();
	transaction.activeDrawSetRemovalStorage->workloadKeys = build.activeWorkloadKeys;
	transaction.activeDrawSetRemovalStorage->indexCapacity =
		static_cast<std::size_t>(build.activeInsertIndices);
	if (transaction.activeDrawSetRemovalStorage->indexCapacity != 0) {
		transaction.activeDrawSetRemovalStorage->indices =
			std::make_unique_for_overwrite<std::uint32_t[]>(
				transaction.activeDrawSetRemovalStorage->indexCapacity);
	}
	std::size_t removalRangeCapacity = 0;
	for (const auto& preparedGroup : build.prepared.groups) {
		removalRangeCapacity += preparedGroup.UniqueWorkloadKeys().size();
	}
	transaction.activeDrawSetRemovalStorage->ranges.reserve(removalRangeCapacity);
	transaction.perObjectRows.reserve(static_cast<std::size_t>(build.prepared.transformRows));
	transaction.normalRows.reserve(static_cast<std::size_t>(build.prepared.transformRows));
	transaction.drawRecordRows.reserve(static_cast<std::size_t>(reservation.drawRecords));
	transaction.activeDrawSetInserts.reserve(build.activeReserveCounts.size());
	std::vector<std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>*> activeInsertTargets;
	activeInsertTargets.reserve(build.activeWorkloadKeys.size());
	for (const auto& workloadKey : build.activeWorkloadKeys) {
		const auto countIt = build.activeReserveCounts.find(workloadKey);
		const auto count = countIt == build.activeReserveCounts.end() ? 0u : countIt->second;
		auto& entries = transaction.activeDrawSetInserts.try_emplace(workloadKey).first->second;
		entries.reserve(static_cast<std::size_t>(count));
		activeInsertTargets.push_back(std::addressof(entries));
	}
	
	for (std::size_t groupIndex = 0; groupIndex < groupCount; ++groupIndex) {
		BT_ZONE_SCOPE("ObjectManager::MaterializeStaticImportTransaction::ProcessGroup");
		const auto& group = build.prepared.groups[groupIndex];
		const auto meshTemplates = group.MeshTemplates();
		const bool recipeView = group.IsRecipeView();
		Components::ObjectDrawInfo* drawInfo = nullptr;
		if (!recipeView) {
			transaction.drawInfoIndicesByGroup[groupIndex] = static_cast<std::uint32_t>(transaction.drawInfos.size());
			drawInfo = std::addressof(transaction.drawInfos.emplace_back());
		}
		auto& removalPayload = transaction.removalPayloads[groupIndex];
		removalPayload.drawInfoCount = 1;
		const auto perObjectRows = group.PerObjectRows();
		const auto normalRows = group.NormalRows();
		const auto transformCount = perObjectRows.size();
		const auto perObjectRange = groupIndex < reservation.perObjectRanges.size()
			? reservation.perObjectRanges[groupIndex]
			: org::DynamicBuffer::PagedAllocation{};
		const auto instanceTransformRange = groupIndex < reservation.instanceTransformRanges.size()
			? reservation.instanceTransformRanges[groupIndex]
			: org::DynamicBuffer::PagedAllocation{};
		const auto normalRange = groupIndex < reservation.normalMatrixRanges.size()
			? reservation.normalMatrixRanges[groupIndex]
			: org::DynamicBuffer::PagedAllocation{};
		const auto drawRecordRange = groupIndex < reservation.instanceDrawRecordRanges.size()
			? reservation.instanceDrawRecordRanges[groupIndex]
			: org::DynamicBuffer::PagedAllocation{};

		if (drawInfo) {
			drawInfo->perObjectCBRange = ToBufferRange(perObjectRange);
			drawInfo->perInstanceTransformRange = ToBufferRange(instanceTransformRange);
			drawInfo->normalMatrixRange = ToBufferRange(normalRange);
			drawInfo->instanceDrawRecordRange = ToBufferRange(drawRecordRange);
			drawInfo->perObjectCBIndex = static_cast<std::uint32_t>(drawInfo->perObjectCBRange.offset / sizeof(PerObjectCB));
			drawInfo->normalMatrixIndex = static_cast<std::uint32_t>(drawInfo->normalMatrixRange.offset / sizeof(DirectX::XMFLOAT4X4));
			drawInfo->meshTemplateIndices.reserve(meshTemplates.size());
			drawInfo->instanceDrawRecordIndices.reserve(transformCount * meshTemplates.size());
			drawInfo->drawInfo.indices.reserve(transformCount * meshTemplates.size());
		} else {
			const auto addRecipeRange = [&removalPayload](
				const std::shared_ptr<org::DynamicBuffer>& buffer,
				const org::DynamicBuffer::PagedAllocation& allocation,
				br::render::StaticObjectRemovalPayload::BufferKind kind) {
				const auto range = ToBufferRange(allocation);
				if (buffer && range.IsValid() &&
					removalPayload.inlineBufferRangeCount < removalPayload.inlineBufferRanges.size()) {
					removalPayload.inlineBufferRanges[removalPayload.inlineBufferRangeCount++] = { buffer, range, kind };
				}
			};
			addRecipeRange(m_perObjectBuffers, perObjectRange, br::render::StaticObjectRemovalPayload::BufferKind::PerObject);
			addRecipeRange(m_perInstanceTransformBuffers, instanceTransformRange, br::render::StaticObjectRemovalPayload::BufferKind::InstanceTransform);
			addRecipeRange(m_normalMatrixBuffer, normalRange, br::render::StaticObjectRemovalPayload::BufferKind::NormalMatrix);
			addRecipeRange(m_instanceDrawRecordBuffers, drawRecordRange, br::render::StaticObjectRemovalPayload::BufferKind::InstanceDrawRecord);
			removalPayload.drawRecordIndices.reserve(transformCount * meshTemplates.size());
		}

		{
			BT_ZONE_SCOPE("ObjectManager::MaterializeStaticImportTransaction::SetupPerObjectAndNormalRows");
			const auto groupTransformFirst = transaction.perObjectRows.size();
			for (std::size_t i = 0; i < transformCount; ++i) {
				auto perObject = perObjectRows[i];
				perObject.normalMatrixBufferIndex = static_cast<std::uint32_t>(
					(normalRange.offset + i * sizeof(DirectX::XMFLOAT4X4)) / sizeof(DirectX::XMFLOAT4X4));
				transaction.perObjectRows.push_back(perObject);
				if (i < normalRows.size()) {
					transaction.normalRows.push_back(normalRows[i]);
				}
			}
		}

		if (drawInfo) {
			for (const auto& meshTemplate : meshTemplates) {
				drawInfo->meshTemplateIndices.push_back(meshTemplate.meshTemplateIndex);
			}
		}
		auto& instanceDrawRecordIndices = drawInfo
			? drawInfo->instanceDrawRecordIndices
			: removalPayload.drawRecordIndices;

		struct RemovalBuildBucket {
			std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>* inserts;
			std::uint32_t workloadSlot;
			std::size_t occurrenceCount;
			std::size_t writeCount;
			std::size_t storageRangeIndex;
		};
		constexpr std::size_t inlineWorkloadTargetCapacity = 64;
		std::array<RemovalBuildBucket, inlineWorkloadTargetCapacity> inlineRemovalBuckets;
		std::vector<RemovalBuildBucket> overflowRemovalBuckets;
		std::span<RemovalBuildBucket> removalBuckets;
		const auto uniqueWorkloadKeys = group.UniqueWorkloadKeys();
		const auto workloadRouteOccurrences = group.WorkloadRouteOccurrences();
		const auto workloadRouteRanges = group.WorkloadRouteRanges();
		const auto workloadRouteIndices = group.WorkloadRouteIndices();
		const auto removalBucketCount = uniqueWorkloadKeys.size();
		if (removalBucketCount <= inlineRemovalBuckets.size()) {
			removalBuckets = std::span{ inlineRemovalBuckets }.first(removalBucketCount);
		} else {
			overflowRemovalBuckets.resize(removalBucketCount);
			removalBuckets = overflowRemovalBuckets;
		}
		{
		BT_ZONE_SCOPE("ObjectManager::MaterializeStaticImportTransaction::BuildWorkloadRoutes");
		const auto& transactionRoutes = build.activeWorkloadRoutesByGroup[groupIndex];
		for (std::size_t bucketIndex = 0; bucketIndex < removalBucketCount; ++bucketIndex) {
			const auto transactionSlot = bucketIndex < transactionRoutes.size()
				? transactionRoutes[bucketIndex] : UINT32_MAX;
			if (transactionSlot >= build.activeWorkloadKeys.size()) {
				throw std::logic_error("static-import workload route slot mismatch");
			}
			removalBuckets[bucketIndex] = RemovalBuildBucket{
				.inserts = transactionSlot < activeInsertTargets.size()
					? activeInsertTargets[transactionSlot] : nullptr,
				.workloadSlot = transactionSlot,
				.occurrenceCount = bucketIndex < workloadRouteOccurrences.size()
					? workloadRouteOccurrences[bucketIndex] : 0u,
				.writeCount = 0,
				.storageRangeIndex = 0 };
		}
		removalPayload.sharedActiveDrawSetRemovals = transaction.activeDrawSetRemovalStorage;
		removalPayload.firstActiveDrawSetRemovalRange = static_cast<std::uint32_t>(
			transaction.activeDrawSetRemovalStorage->ranges.size());
		removalPayload.activeDrawSetRemovalRangeCount = static_cast<std::uint32_t>(removalBucketCount);
		for (auto& bucket : removalBuckets) {
			bucket.storageRangeIndex = transaction.activeDrawSetRemovalStorage->ranges.size();
			const auto firstIndex = transaction.activeDrawSetRemovalStorage->nextIndex;
			const auto indexCount = bucket.occurrenceCount * transformCount;
			if (firstIndex + indexCount > transaction.activeDrawSetRemovalStorage->indexCapacity) {
				throw std::logic_error("static-import removal index capacity mismatch");
			}
			transaction.activeDrawSetRemovalStorage->ranges.push_back({
				.workloadSlot = bucket.workloadSlot,
				.firstIndex = static_cast<std::uint32_t>(firstIndex),
				.indexCount = static_cast<std::uint32_t>(indexCount) });
			transaction.activeDrawSetRemovalStorage->nextIndex += indexCount;
		}
		}

		std::vector<SkinnedAssembly> skinnedAssemblies;
		std::vector<std::size_t> skinnedPlacementBases; // by assembly, its first record among the transaction's
		{
		BT_ZONE_SCOPE("ObjectManager::MaterializeStaticImportTransaction::BuildSkinnedTypes");
		for (const auto& meshTemplate : meshTemplates) {
			AddSkinnedTemplate(skinnedAssemblies, meshTemplate.skinnedAssemblySlots, meshTemplate.skinnedAssemblyBounds, meshTemplate.skinnedBoundsScale);
		}
		FitSkinnedAssemblies(skinnedAssemblies);
		CollectGroupShadowSpheres(group, [&](const br::render::PreparedStaticMeshTemplateRef& meshTemplate) {
			// As culling bounds it: a skinned assembly by the sphere and scale of its templates, anything else by its own.
			const SkinnedAssembly* assembly = FindSkinnedAssembly(skinnedAssemblies, meshTemplate.skinnedAssemblySlots);
			auto sphere = assembly ? assembly->whole.sphere : meshTemplate.skinnedAssemblyBounds.sphere;
			sphere.w *= (std::max)(assembly ? assembly->scale : meshTemplate.skinnedBoundsScale, 1.0f);
			return sphere;
		}, removalPayload);
		for (const SkinnedAssembly& assembly : skinnedAssemblies) {
			skinnedPlacementBases.push_back(transaction.skinnedAssemblyPlacements.size());
			for (std::uint32_t transformIndex = 0; transformIndex < transformCount; ++transformIndex) {
				for (std::uint32_t slot = 0; slot < assembly.slots->size(); ++slot) {
					br::render::MaterializedStaticImportTransaction::PendingSkinnedAssemblyPlacement pending{};
					pending.groupIndex = groupIndex;
					pending.placement = SkinnedPlacementOf(assembly, slot,
						static_cast<std::uint32_t>(instanceTransformRange.offset / sizeof(PerInstanceTransformCB)) + transformIndex,
						group.sourceGroupID, group.stableGroupID, transformIndex);
					transaction.skinnedAssemblyPlacements.push_back(pending);
				}
			}
		}
		}

		{
			BT_ZONE_SCOPE("ObjectManager::MaterializeStaticImportTransaction::SetupDrawRecordRows");
			std::size_t localDrawRecordOrdinal = 0;
			for (std::size_t transformIndex = 0; transformIndex < transformCount; ++transformIndex) {
				const auto instanceTransformOffset = instanceTransformRange.offset + transformIndex * sizeof(PerInstanceTransformCB);
				for (std::size_t meshTemplateIndex = 0; meshTemplateIndex < meshTemplates.size(); ++meshTemplateIndex) {
					const auto& meshTemplate = meshTemplates[meshTemplateIndex];
					const auto drawRecordOffset = drawRecordRange.offset + localDrawRecordOrdinal * sizeof(InstanceDrawRecordCB);
					const auto drawRecordIndex = static_cast<unsigned int>(drawRecordOffset / sizeof(InstanceDrawRecordCB));

					InstanceDrawRecordCB record{};
					record.meshTemplateIndex = meshTemplate.meshTemplateIndex;
					record.instanceTransformIndex = static_cast<std::uint32_t>(instanceTransformOffset / sizeof(PerInstanceTransformCB));
					record.skinnedAssemblyPlacementIndex = 0xFFFFFFFFu;
					record.skinningTypeSlot = br::render::FirstSkinnedTypeSlot(meshTemplate.skinnedAssemblySlots);
					if (const SkinnedAssembly* assembly = FindSkinnedAssembly(skinnedAssemblies, meshTemplate.skinnedAssemblySlots)) {
						const std::size_t first = skinnedPlacementBases[static_cast<std::size_t>(assembly - skinnedAssemblies.data())] +
							transformIndex * assembly->slots->size();
						transaction.skinnedAssemblyPlacements[first].drawRecordRowIndices.push_back(transaction.drawRecordRows.size());
					}
					transaction.drawRecordRows.push_back(record);

					if (drawInfo) {
						drawInfo->drawInfo.indices.push_back(drawRecordIndex);
					}
					instanceDrawRecordIndices.push_back(drawRecordIndex);
					const auto targetRange = workloadRouteRanges[meshTemplateIndex];
					for (const auto bucketIndex : workloadRouteIndices.subspan(targetRange.first, targetRange.count)) {
						if (bucketIndex < removalBucketCount && removalBuckets[bucketIndex].inserts) {
							removalBuckets[bucketIndex].inserts->push_back(SortedUnsignedIntBuffer::ActiveDrawSetEntry{
								.drawRecordIndex = drawRecordIndex,
								.generation = 0u
							});
							auto& bucket = removalBuckets[bucketIndex];
							const auto& range = transaction.activeDrawSetRemovalStorage->ranges[bucket.storageRangeIndex];
							transaction.activeDrawSetRemovalStorage->indices[
								range.firstIndex + bucket.writeCount++] = drawRecordIndex;
						}
					}
					++localDrawRecordOrdinal;
				}
			}
		}
	}

	{
		BT_ZONE_SCOPE("ObjectManager::MaterializeStaticImportTransaction::BuildRemovalPayloads");
		for (std::size_t groupIndex = 0; groupIndex < groupCount; ++groupIndex) {
			const auto drawInfoIndex = transaction.drawInfoIndicesByGroup[groupIndex];
			if (drawInfoIndex == UINT32_MAX || drawInfoIndex >= transaction.drawInfos.size()) {
				continue;
			}
			const auto& drawInfo = transaction.drawInfos[drawInfoIndex];
			auto payload = BuildStaticObjectRemovalPayload(
				std::span<const Components::ObjectDrawInfo>(&drawInfo, 1));
			const auto& routePayload = transaction.removalPayloads[groupIndex];
			payload.sharedActiveDrawSetRemovals = routePayload.sharedActiveDrawSetRemovals;
			payload.firstActiveDrawSetRemovalRange = routePayload.firstActiveDrawSetRemovalRange;
			payload.activeDrawSetRemovalRangeCount = routePayload.activeDrawSetRemovalRangeCount;
			payload.shadowSpheres = routePayload.shadowSpheres;
			payload.shadowMeshTemplates = routePayload.shadowMeshTemplates;
			payload.shadowMaxScale = routePayload.shadowMaxScale;
			transaction.removalPayloads[groupIndex] = std::move(payload);
		}
	}

	transaction.materializeUs = static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - materializeBegin).count());
	{
		BT_ZONE_SCOPE("ObjectManager::MaterializeStaticImportTransaction::RetireBuildData");
		RetireStaticImportBuildScratch(buildScratch);
	}
	if (reservationOwnsBuildScratch) {
		reservation.build = {};
	}
	transaction.reservation = std::move(reservation);
	return transaction;
}

void ObjectManager::PublishSkinnedPlacementSourceVersionLocked() {
	const auto snapshotStart = basic_telemetry::NowNs();
	m_publishedSkinnedPlacementRecords =
		std::make_shared<const std::vector<SkinnedAssemblyPlacementGPU>>(
			m_skinnedAssemblyPlacementCPU.begin(), m_skinnedAssemblyPlacementCPU.end());
	auto activePlacementEntries =
		std::make_shared<std::vector<br::render::PublishedActiveSkinnedPlacement>>();
	if (m_activeSkinnedAssemblyPlacements) {
		const auto activeEntries = m_activeSkinnedAssemblyPlacements->SnapshotActiveEntries();
		activePlacementEntries->reserve(activeEntries.size());
		for (const auto& entry : activeEntries) {
			activePlacementEntries->push_back({ entry.drawRecordIndex, entry.generation });
		}
	}
	m_publishedActiveSkinnedPlacementEntries = std::move(activePlacementEntries);
	const auto placementBytes = std::as_bytes(std::span(*m_publishedSkinnedPlacementRecords));
	m_skinnedPlacementJournal.ReplaceImage(placementBytes,
		m_publishedSkinnedPlacementRecords->size(),
		(std::max<std::size_t>)(1u, m_publishedSkinnedPlacementRecords->size()));
	static_assert(sizeof(br::render::PublishedActiveSkinnedPlacement) ==
		sizeof(SortedUnsignedIntBuffer::ActiveDrawSetEntry));
	const auto activeBytes = std::as_bytes(std::span(*m_publishedActiveSkinnedPlacementEntries));
	m_activeSkinnedPlacementJournal.ReplaceImage(activeBytes,
		m_publishedActiveSkinnedPlacementEntries->size(),
		(std::max<std::size_t>)(1u, m_publishedActiveSkinnedPlacementEntries->size()));
	m_objectBufferGraphDirty.store(true, std::memory_order_release);
	basic_telemetry::AddCounter("SARP.AsyncState.ObjectPlacementSnapshot.Published");
	basic_telemetry::Record("SARP.AsyncState.ObjectPlacementSnapshot.BuildNs",
		basic_telemetry::NowNs() - snapshotStart);
}

void ObjectManager::StageSkinnedAssemblyPlacementRows(std::vector<std::uint32_t> indices) {
	if (indices.empty() || !m_skinnedAssemblyPlacements) return;
	std::sort(indices.begin(), indices.end());
	indices.erase(std::unique(indices.begin(), indices.end()), indices.end());
	const auto& rows = m_skinnedAssemblyPlacementCPU;
	std::size_t runStart = 0;
	while (runStart < indices.size()) {
		std::size_t runEnd = runStart + 1;
		while (runEnd < indices.size() && indices[runEnd] == indices[runEnd - 1] + 1u) ++runEnd;
		const auto first = indices[runStart];
		const auto count = static_cast<std::size_t>(indices[runEnd - 1] - first + 1u);
		if (first < rows.size()) {
			const auto clamped = (std::min)(count, rows.size() - first);
			m_skinnedAssemblyPlacements->StageRange(first,
				std::span<const SkinnedAssemblyPlacementGPU>(rows.data() + first, clamped));
		}
		runStart = runEnd;
	}
}

void ObjectManager::PublishSkinnedAssemblyPlacements(br::render::MaterializedStaticImportTransaction& transaction) {
	if (transaction.skinnedAssemblyPlacements.empty()) return;
	std::vector<std::uint32_t> placements;
	placements.reserve(transaction.skinnedAssemblyPlacements.size());
	std::vector<SkinnedAssemblyPlacementGPU> objectPlacements;
	std::uint32_t nextPlacementIndex = 0u;
	for (std::size_t pendingIndex = 0; pendingIndex < transaction.skinnedAssemblyPlacements.size(); ++pendingIndex) {
		auto& pending = transaction.skinnedAssemblyPlacements[pendingIndex];
		if (const std::uint32_t slotCount = pending.placement.slotCount; slotCount != 0u) {
			objectPlacements.clear();
			for (std::uint32_t slot = 0; slot < slotCount; ++slot) objectPlacements.push_back(transaction.skinnedAssemblyPlacements[pendingIndex + slot].placement);
			nextPlacementIndex = AllocateSkinnedAssemblyPlacements(objectPlacements);
		}
		const std::uint32_t placementIndex = nextPlacementIndex++;
		placements.push_back(placementIndex);
		pending.placement = m_skinnedAssemblyPlacementCPU[placementIndex];
		for (const auto rowIndex : pending.drawRecordRowIndices) {
			if (rowIndex < transaction.drawRecordRows.size()) {
				transaction.drawRecordRows[rowIndex].skinnedAssemblyPlacementIndex = placementIndex;
			}
		}
		if (pending.groupIndex < transaction.drawInfoIndicesByGroup.size()) {
			const auto drawInfoIndex = transaction.drawInfoIndicesByGroup[pending.groupIndex];
			if (drawInfoIndex != UINT32_MAX && drawInfoIndex < transaction.drawInfos.size()) {
				transaction.drawInfos[drawInfoIndex].skinnedAssemblyPlacementIndices.push_back(placementIndex);
			}
		}
		if (pending.groupIndex < transaction.removalPayloads.size()) {
			transaction.removalPayloads[pending.groupIndex].skinnedAssemblyPlacementIndices.push_back(placementIndex);
		}
	}
	ActivateSkinnedPlacementsLocked(std::move(placements));
}

void ObjectManager::ActivateSkinnedPlacementsLocked(std::vector<std::uint32_t> placements) {
	if (placements.empty()) return;
	std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry> activeEntries;
	activeEntries.reserve(placements.size());
	for (const auto index : placements) activeEntries.push_back({ index, m_skinnedAssemblyPlacementCPU[index].generation });
	StageSkinnedAssemblyPlacementRows(std::move(placements));
	m_activeSkinnedAssemblyPlacements->AppendActiveEntries(activeEntries);
	m_activeSkinnedAssemblyPlacements->SetLiveSize(m_activeSkinnedAssemblyPlacements->LiveSize() + activeEntries.size());
	PublishSkinnedPlacementSourceVersionLocked();
	spdlog::info("Skinned assembly placements: published={} total={} activeEntries={}.",
		activeEntries.size(), m_skinnedAssemblyPlacementCPU.size(), m_activeSkinnedAssemblyPlacements->Size());
}

std::uint32_t ObjectManager::AllocateSkinnedAssemblyPlacements(std::span<SkinnedAssemblyPlacementGPU> placements) {
	const std::uint32_t first = m_skinnedAssemblyPlacementRows.Allocate(static_cast<std::uint32_t>(placements.size()));
	if (m_skinnedAssemblyPlacementCPU.size() < m_skinnedAssemblyPlacementRows.End()) {
		m_skinnedAssemblyPlacementCPU.resize(m_skinnedAssemblyPlacementRows.End());
	}
	for (std::size_t slot = 0; slot < placements.size(); ++slot) {
		SkinnedAssemblyPlacementGPU& row = m_skinnedAssemblyPlacementCPU[first + slot];
		placements[slot].generation = (std::max)(row.generation, 1u);
		row = placements[slot];
	}
	return first;
}

void ObjectManager::FreeSkinnedAssemblyPlacement(std::uint32_t placementIndex) {
	if (m_skinnedAssemblyPlacementRows.IsFree(placementIndex)) return;
	auto& placement = m_skinnedAssemblyPlacementCPU[placementIndex];
	++placement.generation;
	if (placement.generation == 0u) {
		++placement.generation;
	}
	m_skinnedAssemblyPlacementRows.Free(placementIndex);
}

void ObjectManager::RequestStaticImportGraphCapacityHint(
	std::uint64_t transformRows, std::uint64_t drawRecords) {
	ZoneScopedN("ObjectManager::RequestStaticImportGraphCapacityHint");
	const auto clampedRows = [](std::uint64_t value) {
		return static_cast<size_t>((std::min<std::uint64_t>)(
			value, (std::numeric_limits<size_t>::max)()));
	};
	const auto transforms = clampedRows(transformRows);
	const auto records = clampedRows(drawRecords);
	const auto perObjectBytes = CapacityHintBytes(
		transforms, sizeof(PerObjectCB), 512ull * 1024ull);
	const auto instanceTransformBytes = CapacityHintBytes(
		transforms, sizeof(PerInstanceTransformCB), 512ull * 1024ull);
	const auto normalMatrixBytes = CapacityHintBytes(
		transforms, sizeof(DirectX::XMFLOAT4X4), 512ull * 1024ull);
	const auto drawRecordBytes = CapacityHintBytes(
		records, sizeof(InstanceDrawRecordCB), 1024ull * 1024ull);
	bool capacityAdvanced = false;
	if (perObjectBytes != 0) {
		capacityAdvanced = m_perObjectBuffers->RequestVersionedGraphCapacityBytes(perObjectBytes);
	}
	if (instanceTransformBytes != 0) {
		capacityAdvanced = m_perInstanceTransformBuffers->RequestVersionedGraphCapacityBytes(
			instanceTransformBytes) || capacityAdvanced;
	}
	if (normalMatrixBytes != 0) {
		capacityAdvanced = m_normalMatrixBuffer->RequestVersionedGraphCapacityBytes(
			normalMatrixBytes) || capacityAdvanced;
	}
	if (drawRecordBytes != 0) {
		capacityAdvanced = m_instanceDrawRecordBuffers->RequestVersionedGraphCapacityBytes(
			drawRecordBytes) || capacityAdvanced;
	}
	if (capacityAdvanced) {
		basic_telemetry::AddCounter("SARP.ObjectBuffer.StaticCapacityHintUpdates");
	}
	basic_telemetry::AddCounter("SARP.ObjectBuffer.StaticCapacityHintSamples");
	basic_telemetry::SetGauge("SARP.ObjectBuffer.StaticCapacityHintTransformRows",
		static_cast<std::int64_t>((std::min<std::uint64_t>)(
			transformRows, (std::numeric_limits<std::int64_t>::max)())));
	basic_telemetry::SetGauge("SARP.ObjectBuffer.StaticCapacityHintDrawRecords",
		static_cast<std::int64_t>((std::min<std::uint64_t>)(
			drawRecords, (std::numeric_limits<std::int64_t>::max)())));
	basic_telemetry::SetGauge("SARP.ObjectBuffer.StaticCapacityHintBytes",
		static_cast<std::int64_t>((std::min<std::uint64_t>)(
			static_cast<std::uint64_t>(perObjectBytes) + instanceTransformBytes +
				normalMatrixBytes + drawRecordBytes,
			(static_cast<std::uint64_t>((std::numeric_limits<std::int64_t>::max)())))));
}

void ObjectManager::StageStaticImportTransactionUploads(
	br::render::MaterializedStaticImportTransaction& transaction,
	bool includeDrawRecords)
{
	ZoneScopedN("ObjectManager::StageStaticImportTransactionUploads");
	const auto firstValidRange = [](const std::vector<org::DynamicBuffer::PagedAllocation>& ranges)
		-> const org::DynamicBuffer::PagedAllocation* {
		for (const auto& range : ranges) if (range.IsValid()) return &range;
		return nullptr;
	};

	if (!transaction.transformRowsStaged) {
		if (!transaction.normalRows.empty()) {
			if (const auto* range = firstValidRange(transaction.reservation.normalMatrixRanges))
				m_normalMatrixBuffer->StageWriteRange(transaction.normalRows.data(), transaction.normalRows.size() * sizeof(DirectX::XMFLOAT4X4), range->offset);
		}
		if (!transaction.perObjectRows.empty()) {
			if (const auto* range = firstValidRange(transaction.reservation.perObjectRanges))
				m_perObjectBuffers->StageWriteRange(transaction.perObjectRows.data(), transaction.perObjectRows.size() * sizeof(PerObjectCB), range->offset);
			if (const auto* range = firstValidRange(transaction.reservation.instanceTransformRanges))
				m_perInstanceTransformBuffers->StageWriteRange(transaction.perObjectRows.data(), transaction.perObjectRows.size() * sizeof(PerInstanceTransformCB), range->offset);
		}
		transaction.transformRowsStaged = true;
	}

	if (includeDrawRecords && !transaction.drawRecordRowsStaged) {
		if (!transaction.drawRecordRows.empty()) {
			if (const auto* range = firstValidRange(transaction.reservation.instanceDrawRecordRanges))
				m_instanceDrawRecordBuffers->StageWriteRange(transaction.drawRecordRows.data(), transaction.drawRecordRows.size() * sizeof(InstanceDrawRecordCB), range->offset);
		}
		transaction.drawRecordRowsStaged = true;
	}
}

br::render::StaticImportPublishResult ObjectManager::PublishStaticImportTransaction(br::render::MaterializedStaticImportTransaction transaction) {
	ZoneScopedN("ObjectManager::PublishStaticImportTransaction");
	std::lock_guard mutationLock(m_staticPublicationMutationMutex);
	RecordGeometryRequirementLocked();
	ZoneValue(static_cast<int64_t>(transaction.reservation.drawRecords));
	br::render::StaticImportPublishResult result;
	result.transactionID = transaction.reservation.id;
	result.drawRecords = transaction.reservation.drawRecords;
	result.preparedBytes = transaction.reservation.preparedBytes;
	TracyPlot("ObjectManager.StaticImportTransaction.PublishInputGroups", static_cast<int64_t>(transaction.reservation.groupCount));
	TracyPlot("ObjectManager.StaticImportTransaction.PublishInputDrawRecords", static_cast<int64_t>(transaction.reservation.drawRecords));
	TracyPlot("ObjectManager.StaticImportTransaction.PublishInputBytes", static_cast<int64_t>(transaction.reservation.preparedBytes));

	const auto publishBegin = std::chrono::steady_clock::now();
	// Placement indices are part of the draw-record contract. Publish and patch
	// them before staging draw records so every assembly component shares the
	// fitted assembly-wide coarse culling sphere.
	PublishSkinnedAssemblyPlacements(transaction);
	StageStaticImportTransactionUploads(transaction);

	AssignStaticImportTransactionGenerations(transaction);

	{
		ZoneScopedN("ObjectManager::PublishStaticImportTransaction::ActiveDrawSetInserts");
		TracyPlot("ObjectManager.StaticImportTransaction.ActiveWorkloads", static_cast<int64_t>(transaction.activeDrawSetInserts.size()));
		for (const auto& [workloadKey, entries] : transaction.activeDrawSetInserts) {
			if (entries.empty()) {
				continue;
			}
			ZoneScopedN("ObjectManager::PublishStaticImportTransaction::ActiveDrawSetInserts::AppendWorkload");
			ZoneValue(static_cast<int64_t>(entries.size()));
			auto buffer = EnsureActiveDrawSetIndices(workloadKey, entries.size());
			buffer->AppendActiveEntries(entries);
			buffer->SetLiveSize(buffer->LiveSize() + entries.size());
			result.activeDrawSetSpans[workloadKey] = buffer->Size();
		}
	}

	{
		ZoneScopedN("ObjectManager::PublishStaticImportTransaction::FinalizeResult");
		result.groupsImported = 0;
		StaticShadowChange shadows;
		for (const auto& payload : transaction.removalPayloads) {
			if (!payload.drawRecordIndices.empty()) {
				++result.groupsImported;
				CollectStaticShadowsLocked(payload, shadows);
			}
		}
		ReportStaticShadowsLocked(shadows, true);
		result.drawInfos = std::move(transaction.drawInfos);
		result.removalPayloads = std::move(transaction.removalPayloads);
	}

	++m_stats.staticDirectBulkAddCalls;
	m_stats.staticDirectGroupsSubmitted += transaction.reservation.groupCount;
	m_stats.staticDirectGroupsImported += result.groupsImported;
	m_stats.staticDirectTransformRows += transaction.perObjectRows.size();
	m_stats.staticDirectDrawRecords += transaction.drawRecordRows.size();
	m_stats.staticDirectPacketPublishUs += static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - publishBegin).count());
	m_stats.staticDirectImportUs += static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - publishBegin).count());
	m_stats.bulkReservedPerObjectBytes += transaction.perObjectRows.size() * sizeof(PerObjectCB);
	m_stats.bulkReservedInstanceTransformBytes += transaction.perObjectRows.size() * sizeof(PerInstanceTransformCB);
	m_stats.bulkReservedNormalMatrixRows += transaction.normalRows.size();
	m_stats.bulkReservedDrawRecordBytes += transaction.drawRecordRows.size() * sizeof(InstanceDrawRecordCB);
	m_stats.instanceDrawRecordsAllocated += transaction.drawRecordRows.size();
	++m_stats.bulkReserveCalls;

	TracyPlot("ObjectManager.StaticImportTransaction.PublishedGroups", static_cast<int64_t>(result.groupsImported));
	TracyPlot("ObjectManager.StaticImportTransaction.PublishedDrawRecords", static_cast<int64_t>(result.drawRecords));
	SealDesiredBufferStateLocked();
	return result;
}

br::render::StaticImportBulkPublishResult ObjectManager::PublishStaticImportTransactionsBulk(std::span<br::render::MaterializedStaticImportTransaction*> transactions) {
	ZoneScopedN("ObjectManager::PublishStaticImportTransactionsBulk");
	std::lock_guard mutationLock(m_staticPublicationMutationMutex);
	br::render::StaticImportBulkPublishResult result;
	if (transactions.empty()) {
		return result;
	}
	RecordGeometryRequirementLocked();
	ZoneValue(static_cast<int64_t>(transactions.size()));

	std::uint64_t inputGroups = 0;
	std::uint64_t transformRows = 0;
	std::uint64_t drawRecordRows = 0;
	std::unordered_map<DrawWorkloadKey, std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>, DrawWorkloadKey::Hasher> activeDrawSetInserts;

	for (const auto* transactionPtr : transactions) {
		assert(transactionPtr);
		const auto& transaction = *transactionPtr;
		inputGroups += transaction.reservation.groupCount;
		result.drawRecords += transaction.reservation.drawRecords;
		result.preparedBytes += transaction.reservation.preparedBytes;
		transformRows += transaction.perObjectRows.size();
		drawRecordRows += transaction.drawRecordRows.size();
	}
	result.transactionID = transactions.front()->reservation.id;
	TracyPlot("ObjectManager.StaticImportTransaction.BulkInputTransactions", static_cast<int64_t>(transactions.size()));
	TracyPlot("ObjectManager.StaticImportTransaction.BulkInputGroups", static_cast<int64_t>(inputGroups));
	TracyPlot("ObjectManager.StaticImportTransaction.BulkInputDrawRecords", static_cast<int64_t>(result.drawRecords));
	TracyPlot("ObjectManager.StaticImportTransaction.BulkInputBytes", static_cast<int64_t>(result.preparedBytes));

	const auto publishBegin = std::chrono::steady_clock::now();
	for (auto* transactionPtr : transactions) {
		assert(transactionPtr);
		PublishSkinnedAssemblyPlacements(*transactionPtr);
	}
	{
		ZoneScopedN("ObjectManager::PublishStaticImportTransactionsBulk::StageUploadRows");
		for (auto* transactionPtr : transactions) {
			assert(transactionPtr);
			StageStaticImportTransactionUploads(*transactionPtr);
		}
	}

	AssignStaticImportTransactionGenerations(transactions);

	std::unordered_map<DrawWorkloadKey, std::size_t, DrawWorkloadKey::Hasher> activeDrawSetInsertCounts;
	activeDrawSetInsertCounts.reserve(transactions.size());
	for (const auto* transactionPtr : transactions) {
		assert(transactionPtr);
		for (const auto& [workloadKey, entries] : transactionPtr->activeDrawSetInserts) {
			activeDrawSetInsertCounts[workloadKey] += entries.size();
		}
	}
	activeDrawSetInserts.reserve(activeDrawSetInsertCounts.size());
	for (const auto& [workloadKey, count] : activeDrawSetInsertCounts) {
		activeDrawSetInserts[workloadKey].reserve(count);
	}
	for (auto* transactionPtr : transactions) {
		assert(transactionPtr);
		auto& transaction = *transactionPtr;
		for (auto& [workloadKey, entries] : transaction.activeDrawSetInserts) {
			if (entries.empty()) {
				continue;
			}
			auto& dst = activeDrawSetInserts[workloadKey];
			dst.insert(
				dst.end(),
				std::make_move_iterator(entries.begin()),
				std::make_move_iterator(entries.end()));
		}
	}
	{
		ZoneScopedN("ObjectManager::PublishStaticImportTransactionsBulk::ActiveDrawSetInserts");
		TracyPlot("ObjectManager.StaticImportTransaction.BulkActiveWorkloads", static_cast<int64_t>(activeDrawSetInserts.size()));
		for (const auto& [workloadKey, entries] : activeDrawSetInserts) {
			if (entries.empty()) {
				continue;
			}
			const auto insertBegin = std::chrono::steady_clock::now();
			auto buffer = EnsureActiveDrawSetIndices(workloadKey, entries.size());
			buffer->AppendActiveEntries(entries);
			buffer->SetLiveSize(buffer->LiveSize() + entries.size());
			result.activeDrawSetSpans[workloadKey] = buffer->Size();
			m_stats.activeDrawSetInsertCalls += 1;
			m_stats.activeDrawSetInsertIndices += entries.size();
			m_stats.activeDrawSetInsertUs += static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - insertBegin).count());
		}
	}

	{
		ZoneScopedN("ObjectManager::PublishStaticImportTransactionsBulk::FinalizeResult");
		result.transactions.reserve(transactions.size());
		StaticShadowChange shadows;
		for (auto* transactionPtr : transactions) {
			assert(transactionPtr);
			auto& transaction = *transactionPtr;
			br::render::StaticImportTransactionPublishRecord record;
			record.transactionID = transaction.reservation.id;
			record.drawRecords = transaction.reservation.drawRecords;
			record.preparedBytes = transaction.reservation.preparedBytes;
			for (const auto& payload : transaction.removalPayloads) {
				if (!payload.drawRecordIndices.empty()) {
					++record.groupsImported;
					CollectStaticShadowsLocked(payload, shadows);
				}
			}
			record.removalPayloads = std::move(transaction.removalPayloads);
			result.groupsImported += record.groupsImported;
			result.transactions.push_back(std::move(record));
		}
		ReportStaticShadowsLocked(shadows, true);
		TracyPlot("ObjectManager.StaticImportTransaction.BulkTransactionRecords", static_cast<int64_t>(result.transactions.size()));
	}

	const auto publishUs = static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - publishBegin).count());
	++m_stats.staticDirectBulkAddCalls;
	m_stats.staticDirectGroupsSubmitted += inputGroups;
	m_stats.staticDirectGroupsImported += result.groupsImported;
	m_stats.staticDirectTransformRows += transformRows;
	m_stats.staticDirectDrawRecords += drawRecordRows;
	m_stats.staticDirectPacketPublishUs += publishUs;
	m_stats.staticDirectImportUs += publishUs;
	m_stats.bulkReservedPerObjectBytes += transformRows * sizeof(PerObjectCB);
	m_stats.bulkReservedInstanceTransformBytes += transformRows * sizeof(PerInstanceTransformCB);
	m_stats.bulkReservedNormalMatrixRows += transformRows;
	m_stats.bulkReservedDrawRecordBytes += drawRecordRows * sizeof(InstanceDrawRecordCB);
	m_stats.instanceDrawRecordsAllocated += drawRecordRows;
	m_stats.bulkReserveCalls += transactions.size();

	TracyPlot("ObjectManager.StaticImportTransaction.BulkPublishedGroups", static_cast<int64_t>(result.groupsImported));
	TracyPlot("ObjectManager.StaticImportTransaction.BulkPublishedDrawRecords", static_cast<int64_t>(result.drawRecords));
	result.mutationCoverageGeneration =
		m_objectBufferMutationGeneration.fetch_add(1u, std::memory_order_acq_rel) + 1u;
	// The issued generation is itself desired state: its publication cut waits
	// until a sealed root covers it. A batch that staged no journal row (every
	// transaction empty) would otherwise leave the mailbox clean, so no later
	// seal ever captured this generation and the cut waited forever.
	m_objectBufferGraphDirty.store(true, std::memory_order_release);
	basic_telemetry::AddCounter("SARP.VersionedBuffer.Object.MutationCoverageIssued");
	basic_telemetry::SetGauge("SARP.VersionedBuffer.Object.LatestMutationCoverage",
		static_cast<std::int64_t>(result.mutationCoverageGeneration));
	return result;
}

void ObjectManager::CancelStaticImportTransaction(br::render::StaticImportReservation reservation, std::uint64_t retireFrame) {
	ZoneScopedN("ObjectManager::CancelStaticImportTransaction");
	const auto frame = retireFrame == 0 ? MakeDeferredRetireFrame() : retireFrame;
	std::vector<DeferredBufferRangeRetire> retires;
	const auto addRanges = [&retires, frame](const std::shared_ptr<org::DynamicBuffer>& buffer, const std::vector<org::DynamicBuffer::PagedAllocation>& ranges) {
		if (!buffer) {
			return;
		}
		for (const auto& range : ranges) {
			if (!range.IsValid()) {
				continue;
			}
			retires.push_back(DeferredBufferRangeRetire{
				.buffer = buffer,
				.offset = range.offset,
				.size = range.allocationSize,
				.retireFrame = frame
			});
		}
	};
	addRanges(reservation.perObjectBuffer, reservation.perObjectRanges);
	addRanges(reservation.instanceTransformBuffer, reservation.instanceTransformRanges);
	addRanges(reservation.normalMatrixBuffer, reservation.normalMatrixRanges);
	addRanges(reservation.instanceDrawRecordBuffer, reservation.instanceDrawRecordRanges);
	EnqueueDeferredBufferRangeRetires(std::move(retires));
	TracyPlot("ObjectManager.StaticImportTransaction.CanceledGroups", static_cast<int64_t>(reservation.groupCount));
}

br::render::StaticImportPacket ObjectManager::BuildStaticImportPacket(br::render::StaticImportPacketPlan plan) {
	br::render::StaticImportPacket packet;
	if (plan.prepared.groups.empty()) {
		return packet;
	}

	const auto packetBuildBegin = std::chrono::steady_clock::now();
	packet.groupCount = plan.prepared.groups.size();
	packet.transformRows = plan.prepared.transformRows;
	packet.drawRecords = plan.prepared.drawRecords;
	packet.preparedBytes = plan.prepared.preparedBytes;
	packet.prepareUs = plan.prepared.prepareUs;
	packet.transformBuildUs = plan.prepared.transformBuildUs;
	packet.workloadBuildUs = plan.prepared.workloadBuildUs;
	packet.drawInfos.resize(plan.prepared.groups.size());
	packet.transformRanges.resize(plan.prepared.groups.size());

	const auto scopeBuildBegin = std::chrono::steady_clock::now();
	std::unordered_map<std::uint64_t, size_t> scopeIndices;
	packet.scopes.reserve(plan.prepared.groups.size());
	for (size_t groupIndex = 0; groupIndex < plan.prepared.groups.size(); ++groupIndex) {
		const auto& group = plan.prepared.groups[groupIndex];
		const std::uint64_t scopeID = group.allocationScopeID != 0 ? group.allocationScopeID : group.stableGroupID;
		auto [scopeIt, inserted] = scopeIndices.emplace(scopeID, packet.scopes.size());
		if (inserted) {
			br::render::StaticImportPacket::Scope scope;
			scope.id = scopeID;
			packet.scopes.push_back(std::move(scope));
		}
		auto& scope = packet.scopes[scopeIt->second];
		scope.groupIndices.push_back(groupIndex);

		br::render::StaticImportPacket::GroupTransformRange range;
		range.first = scope.perObjectCBs.size();
		range.count = group.perObjectCBs.size();
		range.stableGroupID = group.stableGroupID;
		range.sourceGroupID = group.sourceGroupID;
		packet.transformRanges[groupIndex] = range;
		scope.perObjectCBs.insert(scope.perObjectCBs.end(), group.perObjectCBs.begin(), group.perObjectCBs.end());
		scope.normalMatrices.insert(scope.normalMatrices.end(), group.normalMatrices.begin(), group.normalMatrices.end());
	}
	packet.scopeBuildUs = static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - scopeBuildBegin).count());

	const auto drawRecordBuildBegin = std::chrono::steady_clock::now();
	for (size_t groupIndex = 0; groupIndex < plan.prepared.groups.size(); ++groupIndex) {
		const auto& group = plan.prepared.groups[groupIndex];
		const auto meshTemplates = group.MeshTemplates();
		auto& drawInfo = packet.drawInfos[groupIndex];
		const std::uint64_t scopeID = group.allocationScopeID != 0 ? group.allocationScopeID : group.stableGroupID;
		auto scopeIndexIt = scopeIndices.find(scopeID);
		if (scopeIndexIt == scopeIndices.end() || groupIndex >= packet.transformRanges.size()) {
			continue;
		}
		auto& scope = packet.scopes[scopeIndexIt->second];
		const auto range = packet.transformRanges[groupIndex];
		if (range.count == 0 || meshTemplates.empty()) {
			continue;
		}

		drawInfo.meshTemplateIndices.reserve(meshTemplates.size());
		drawInfo.instanceDrawRecordIndices.reserve(range.count * meshTemplates.size());
		drawInfo.instanceDrawRecordViews.reserve(range.count * meshTemplates.size());
		drawInfo.drawInfo.indices.reserve(range.count * meshTemplates.size());
		drawInfo.drawInfo.views.reserve(range.count * meshTemplates.size());
		drawInfo.drawInfo.drawWorkloadKeysPerDraw.reserve(range.count * meshTemplates.size());
		for (const auto& meshTemplate : meshTemplates) {
			drawInfo.meshTemplateIndices.push_back(meshTemplate.meshTemplateIndex);
		}

		for (size_t transformIndex = 0; transformIndex < range.count; ++transformIndex) {
			const auto transformOrdinal = range.first + transformIndex;
			for (size_t meshTemplateIndex = 0; meshTemplateIndex < meshTemplates.size(); ++meshTemplateIndex) {
				const auto& meshTemplate = meshTemplates[meshTemplateIndex];
				br::render::StaticImportPacket::PatchableDrawRecord record;
				record.groupIndex = groupIndex;
				record.scopeTransformOrdinal = transformOrdinal;
				record.meshTemplateIndex = meshTemplate.meshTemplateIndex;
				record.meshIdentity = meshTemplate.meshIdentity;
				record.skinnedAssemblySlots = meshTemplate.skinnedAssemblySlots;
				record.skinnedAssemblyBounds = meshTemplate.skinnedAssemblyBounds;
				record.skinnedBoundsScale = meshTemplate.skinnedBoundsScale;
				if (meshTemplateIndex < group.workloadKeysByMeshTemplate.size()) {
					record.workloadKeys = group.workloadKeysByMeshTemplate[meshTemplateIndex];
				}
				scope.drawRecords.push_back(std::move(record));
			}
		}
	}
	packet.drawRecordBuildUs = static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - drawRecordBuildBegin).count());
	packet.packetBuildUs = static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - packetBuildBegin).count());
	return packet;
}

std::vector<Components::ObjectDrawInfo> ObjectManager::PublishStaticImportPacket(br::render::StaticImportPacket packet) {
	ZoneScopedN("ObjectManager::PublishStaticImportPacket");
	std::vector<Components::ObjectDrawInfo> drawInfos;
	if (packet.drawInfos.empty()) {
		return drawInfos;
	}
	TracyPlot("ObjectManager.StaticImportPacket.Groups", static_cast<int64_t>(packet.groupCount));
	TracyPlot("ObjectManager.StaticImportPacket.TransformRows", static_cast<int64_t>(packet.transformRows));
	TracyPlot("ObjectManager.StaticImportPacket.DrawRecords", static_cast<int64_t>(packet.drawRecords));
	TracyPlot("ObjectManager.StaticImportPacket.PreparedBytes", static_cast<int64_t>(packet.preparedBytes));
	TracyPlot("ObjectManager.StaticImportPacket.Scopes", static_cast<int64_t>(packet.scopes.size()));

	const auto importBegin = std::chrono::steady_clock::now();
	const auto resizeBegin = std::chrono::steady_clock::now();
	{
		ZoneScopedN("ObjectManager::PublishStaticImportPacket::PublishResizes");
		(void)org::PublishReadyDeferredBackingResizes(false);
	}
	m_stats.staticDirectResizePublishUs += static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - resizeBegin).count());

	{
		ZoneScopedN("ObjectManager::PublishStaticImportPacket::PublishBuildStats");
		++m_stats.staticDirectBulkAddCalls;
		m_stats.staticDirectGroupsSubmitted += packet.groupCount;
		m_stats.staticDirectTransformBuildUs += packet.transformBuildUs;
		m_stats.staticDirectWorkloadBuildUs += packet.workloadBuildUs;
		m_stats.staticDirectScopeBuildUs += packet.scopeBuildUs;
		m_stats.staticDirectDrawRecordBuildUs += packet.drawRecordBuildUs;
		m_stats.staticDirectPacketBuildUs += packet.packetBuildUs;

		size_t totalTransformRows = 0;
		for (const auto& scope : packet.scopes) {
			totalTransformRows += scope.perObjectCBs.size();
		}

		m_stats.staticDirectTransformRows += totalTransformRows;
		m_stats.perObjectRowsAllocated += totalTransformRows;
		m_stats.perInstanceTransformRowsAllocated += totalTransformRows;
		m_stats.normalMatrixRowsAllocated += totalTransformRows;
		for (const auto& drawInfo : packet.drawInfos) {
			m_stats.meshTemplateRowsReferenced += drawInfo.meshTemplateIndices.size();
		}
	}

	{
		ZoneScopedN("ObjectManager::PublishStaticImportPacket::MoveDrawInfos");
		drawInfos = std::move(packet.drawInfos);
	}
	std::unordered_map<DrawWorkloadKey, std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>, DrawWorkloadKey::Hasher> activeDrawSetInserts;
	std::vector<br::render::StaticImportPacket::Scope*> scopeByGroup(drawInfos.size(), nullptr);
	for (auto& scope : packet.scopes) {
		for (const auto groupIndex : scope.groupIndices) {
			if (groupIndex < scopeByGroup.size()) {
				scopeByGroup[groupIndex] = &scope;
			}
		}
	}

	std::vector<size_t> transformCounts(drawInfos.size(), 0);
	std::vector<size_t> transformFlatFirstByGroup(drawInfos.size(), 0);
	std::vector<PerObjectCB> packetPerObjectRows;
	std::vector<DirectX::XMFLOAT4X4> packetNormalRows;
	packetPerObjectRows.reserve(static_cast<size_t>(packet.transformRows));
	packetNormalRows.reserve(static_cast<size_t>(packet.transformRows));

	std::vector<org::DynamicBuffer::PagedAllocation> normalMatrixRanges;
	std::vector<org::DynamicBuffer::PagedAllocation> perObjectRanges;
	std::vector<org::DynamicBuffer::PagedAllocation> instanceTransformRanges;
	const auto pageUploadBegin = std::chrono::steady_clock::now();
	{
		ZoneScopedN("ObjectManager::PublishStaticImportPacket::TransformPages");
		{
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::TransformPages::BuildGroupRangePayloads");
			for (size_t groupIndex = 0; groupIndex < drawInfos.size(); ++groupIndex) {
				if (groupIndex >= packet.transformRanges.size()) {
					continue;
				}
				const auto* scope = scopeByGroup[groupIndex];
				const auto range = packet.transformRanges[groupIndex];
				if (!scope ||
					range.count == 0 ||
					range.first + range.count > scope->perObjectCBs.size() ||
					range.first + range.count > scope->normalMatrices.size()) {
					continue;
				}
				transformFlatFirstByGroup[groupIndex] = packetPerObjectRows.size();
				transformCounts[groupIndex] = range.count;
				packetPerObjectRows.insert(
					packetPerObjectRows.end(),
					scope->perObjectCBs.begin() + range.first,
					scope->perObjectCBs.begin() + range.first + range.count);
				packetNormalRows.insert(
					packetNormalRows.end(),
					scope->normalMatrices.begin() + range.first,
					scope->normalMatrices.begin() + range.first + range.count);
			}
		}

		{
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::TransformPages::AllocateNormalRangesBatch");
			normalMatrixRanges = m_normalMatrixBuffer->AllocateRangesBatch(
				transformCounts,
				sizeof(DirectX::XMFLOAT4X4));
		}
		{
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::TransformPages::AllocatePerObjectRangesBatch");
			perObjectRanges = m_perObjectBuffers->AllocateRangesBatch(
				transformCounts,
				sizeof(PerObjectCB));
		}
		{
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::TransformPages::AllocateInstanceTransformRangesBatch");
			instanceTransformRanges = m_perInstanceTransformBuffers->AllocateRangesBatch(
				transformCounts,
				sizeof(PerInstanceTransformCB));
		}

		{
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::TransformPages::PatchNormalIndices");
			const auto normalPatchBegin = std::chrono::steady_clock::now();
			for (size_t groupIndex = 0; groupIndex < drawInfos.size(); ++groupIndex) {
				if (groupIndex >= normalMatrixRanges.size() || !normalMatrixRanges[groupIndex].IsValid()) {
					continue;
				}
				const auto rowCount = transformCounts[groupIndex];
				const auto flatFirst = transformFlatFirstByGroup[groupIndex];
				for (size_t i = 0; i < rowCount; ++i) {
					packetPerObjectRows[flatFirst + i].normalMatrixBufferIndex = static_cast<uint32_t>(
						(normalMatrixRanges[groupIndex].offset + i * sizeof(DirectX::XMFLOAT4X4)) / sizeof(DirectX::XMFLOAT4X4));
				}
			}
			m_stats.staticDirectNormalPatchUs += static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - normalPatchBegin).count());
		}

		const auto firstValidRange = [](const std::vector<org::DynamicBuffer::PagedAllocation>& ranges) -> const org::DynamicBuffer::PagedAllocation* {
			for (const auto& range : ranges) {
				if (range.IsValid()) {
					return &range;
				}
			}
			return nullptr;
		};
		if (const auto* firstNormalRange = firstValidRange(normalMatrixRanges)) {
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::TransformPages::StageNormalRange");
			m_normalMatrixBuffer->StageWriteRange(
				packetNormalRows.data(),
				packetNormalRows.size() * sizeof(DirectX::XMFLOAT4X4),
				firstNormalRange->offset);
		}
		if (const auto* firstPerObjectRange = firstValidRange(perObjectRanges)) {
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::TransformPages::StagePerObjectRange");
			m_perObjectBuffers->StageWriteRange(
				packetPerObjectRows.data(),
				packetPerObjectRows.size() * sizeof(PerObjectCB),
				firstPerObjectRange->offset);
		}
		if (const auto* firstInstanceTransformRange = firstValidRange(instanceTransformRanges)) {
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::TransformPages::StageInstanceTransformRange");
			m_perInstanceTransformBuffers->StageWriteRange(
				packetPerObjectRows.data(),
				packetPerObjectRows.size() * sizeof(PerInstanceTransformCB),
				firstInstanceTransformRange->offset);
		}

		{
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::TransformPages::FinalizeGroupRanges");
			for (size_t groupIndex = 0; groupIndex < drawInfos.size(); ++groupIndex) {
				if (groupIndex >= perObjectRanges.size() ||
					groupIndex >= instanceTransformRanges.size() ||
					groupIndex >= normalMatrixRanges.size()) {
					continue;
				}
				auto& drawInfo = drawInfos[groupIndex];
				drawInfo.perObjectCBRange = ToBufferRange(perObjectRanges[groupIndex]);
				drawInfo.perInstanceTransformRange = ToBufferRange(instanceTransformRanges[groupIndex]);
				drawInfo.normalMatrixRange = ToBufferRange(normalMatrixRanges[groupIndex]);
				drawInfo.perObjectCBIndex = static_cast<uint32_t>(drawInfo.perObjectCBRange.offset / sizeof(PerObjectCB));
				drawInfo.normalMatrixIndex = static_cast<uint32_t>(drawInfo.normalMatrixRange.offset / sizeof(DirectX::XMFLOAT4X4));
			}
		}

		m_stats.bulkReservedPerObjectBytes += packetPerObjectRows.size() * sizeof(PerObjectCB);
		m_stats.bulkReservedInstanceTransformBytes += packetPerObjectRows.size() * sizeof(PerInstanceTransformCB);
		m_stats.bulkReservedNormalMatrixRows += packetNormalRows.size();
	}
	m_stats.staticDirectPageUploadUs += static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - pageUploadBegin).count());

	// Publish the skinned-assembly placements of each transform: one for each skeleton that poses its templates.
	// Material/subset draw records deliberately do not participate in this list.
	{
		std::vector<std::uint32_t> placements;
		for (std::size_t groupIndex = 0; groupIndex < drawInfos.size() && groupIndex < packet.transformRanges.size(); ++groupIndex) {
			std::vector<SkinnedAssembly> assemblies;
			for (const auto& scope : packet.scopes) {
				for (const auto& record : scope.drawRecords) {
					if (record.groupIndex != groupIndex) continue;
					AddSkinnedTemplate(assemblies, record.skinnedAssemblySlots, record.skinnedAssemblyBounds, record.skinnedBoundsScale);
				}
			}
			FitSkinnedAssemblies(assemblies);
			if (assemblies.empty() || groupIndex >= instanceTransformRanges.size() || !instanceTransformRanges[groupIndex].IsValid()) continue;
			const auto& groupRange = packet.transformRanges[groupIndex];
			const auto transformBase = static_cast<std::uint32_t>(instanceTransformRanges[groupIndex].offset / sizeof(PerInstanceTransformCB));
			std::vector<SkinnedAssemblyPlacementGPU> objectPlacements;
			for (const SkinnedAssembly& assembly : assemblies) {
				for (std::uint32_t local = 0; local < groupRange.count; ++local) {
					objectPlacements.clear();
					for (std::uint32_t slot = 0; slot < assembly.slots->size(); ++slot) {
						objectPlacements.push_back(SkinnedPlacementOf(assembly, slot, transformBase + local, groupRange.sourceGroupID, groupRange.stableGroupID, local));
					}
					std::uint32_t placementIndex = AllocateSkinnedAssemblyPlacements(objectPlacements);
					for (std::size_t slot = 0; slot < objectPlacements.size(); ++slot) {
						drawInfos[groupIndex].skinnedAssemblyPlacementIndices.push_back(placementIndex);
						placements.push_back(placementIndex++);
					}
				}
			}
		}
		ActivateSkinnedPlacementsLocked(std::move(placements));
	}

	const auto drawRecordUploadBegin = std::chrono::steady_clock::now();
	{
		ZoneScopedN("ObjectManager::PublishStaticImportPacket::DrawRecordPages");
		std::vector<std::vector<const br::render::StaticImportPacket::PatchableDrawRecord*>> drawRecordsByGroup(drawInfos.size());
		std::vector<size_t> drawRecordCounts(drawInfos.size(), 0);
		{
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::DrawRecordPages::BuildGroupRecordLists");
			for (const auto& scope : packet.scopes) {
				for (const auto& sourceRecord : scope.drawRecords) {
					if (sourceRecord.groupIndex >= drawInfos.size() || sourceRecord.groupIndex >= packet.transformRanges.size()) {
						continue;
					}
					const auto range = packet.transformRanges[sourceRecord.groupIndex];
					if (sourceRecord.scopeTransformOrdinal < range.first ||
						sourceRecord.scopeTransformOrdinal >= range.first + range.count) {
						continue;
					}
					drawRecordsByGroup[sourceRecord.groupIndex].push_back(&sourceRecord);
				}
			}
			for (size_t groupIndex = 0; groupIndex < drawRecordsByGroup.size(); ++groupIndex) {
				drawRecordCounts[groupIndex] = drawRecordsByGroup[groupIndex].size();
			}
		}

		std::vector<org::DynamicBuffer::PagedAllocation> instanceDrawRecordRanges;
		{
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::DrawRecordPages::AllocateDrawRecordRangesBatch");
			instanceDrawRecordRanges = m_instanceDrawRecordBuffers->AllocateRangesBatch(
				drawRecordCounts,
				sizeof(InstanceDrawRecordCB));
		}

		std::vector<InstanceDrawRecordCB> packetDrawRecords;
		packetDrawRecords.reserve(static_cast<size_t>(packet.drawRecords));
		std::size_t visibilityDirtyStart = std::numeric_limits<std::size_t>::max();
		std::size_t visibilityDirtyEnd = 0;
		{
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::DrawRecordPages::EnsureVisibilityGenerations");
			const auto firstRangeIt = std::find_if(
				instanceDrawRecordRanges.begin(),
				instanceDrawRecordRanges.end(),
				[](const auto& range) { return range.IsValid(); });
			if (firstRangeIt != instanceDrawRecordRanges.end()) {
				const auto lastRangeIt = std::find_if(
					instanceDrawRecordRanges.rbegin(),
					instanceDrawRecordRanges.rend(),
					[](const auto& range) { return range.IsValid(); });
				const auto maxDrawRecordIndexExclusive = static_cast<std::size_t>(
					(lastRangeIt->offset + lastRangeIt->size) / sizeof(InstanceDrawRecordCB));
				if (maxDrawRecordIndexExclusive > m_drawRecordVisibilityGenerations.size()) {
					m_drawRecordVisibilityGenerations.resize(maxDrawRecordIndexExclusive, 0u);
				}
			}
		}
		{
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::DrawRecordPages::MaterializeAndPatchDrawInfos");
			for (size_t groupIndex = 0; groupIndex < drawRecordsByGroup.size(); ++groupIndex) {
				if (groupIndex >= instanceDrawRecordRanges.size() ||
					groupIndex >= instanceTransformRanges.size() ||
					groupIndex >= packet.transformRanges.size() ||
					!instanceDrawRecordRanges[groupIndex].IsValid() ||
					!instanceTransformRanges[groupIndex].IsValid()) {
					continue;
				}
				auto& drawInfo = drawInfos[groupIndex];
				const auto transformRange = packet.transformRanges[groupIndex];
				const auto& drawRecordRange = instanceDrawRecordRanges[groupIndex];
				drawInfo.instanceDrawRecordRange = ToBufferRange(drawRecordRange);
				for (size_t drawRecordOrdinal = 0; drawRecordOrdinal < drawRecordsByGroup[groupIndex].size(); ++drawRecordOrdinal) {
					const auto& sourceRecord = *drawRecordsByGroup[groupIndex][drawRecordOrdinal];
					const auto localTransformOrdinal = sourceRecord.scopeTransformOrdinal - transformRange.first;
					const auto instanceTransformOffset =
						instanceTransformRanges[groupIndex].offset + localTransformOrdinal * sizeof(PerInstanceTransformCB);
					const auto drawRecordOffset =
						drawRecordRange.offset + drawRecordOrdinal * sizeof(InstanceDrawRecordCB);
					const auto drawRecordIndex = static_cast<unsigned int>(drawRecordOffset / sizeof(InstanceDrawRecordCB));
					if (drawRecordIndex > org::clod::PackedVisibleClusterInstanceMask) {
						spdlog::warn("ObjectManager::PublishStaticImportPacket: instance draw record index {} exceeds packed visible-cluster 22-bit capacity", drawRecordIndex);
					}
					m_stats.maxDrawRecordIndex = std::max<std::uint64_t>(m_stats.maxDrawRecordIndex, drawRecordIndex);
					const auto drawRecordGeneration = ActivateDrawRecordCPU(drawRecordIndex);
					visibilityDirtyStart = (std::min)(visibilityDirtyStart, static_cast<std::size_t>(drawRecordIndex));
					visibilityDirtyEnd = (std::max)(visibilityDirtyEnd, static_cast<std::size_t>(drawRecordIndex) + 1u);

					InstanceDrawRecordCB drawRecord{};
					drawRecord.meshTemplateIndex = sourceRecord.meshTemplateIndex;
					drawRecord.instanceTransformIndex = static_cast<uint32_t>(instanceTransformOffset / sizeof(PerInstanceTransformCB));
					drawRecord.skinnedAssemblyPlacementIndex = 0xFFFFFFFFu;
					drawRecord.skinningTypeSlot = br::render::FirstSkinnedTypeSlot(sourceRecord.skinnedAssemblySlots);
					drawRecord.expectedMeshIdentityLo = static_cast<uint32_t>(sourceRecord.meshIdentity);
					drawRecord.expectedMeshIdentityHi = static_cast<uint32_t>(sourceRecord.meshIdentity >> 32u);
					if (sourceRecord.skinnedAssemblySlots && !sourceRecord.skinnedAssemblySlots->empty()) {
						const auto& slots = *sourceRecord.skinnedAssemblySlots;
						for (const auto placementIndex : drawInfo.skinnedAssemblyPlacementIndices) {
							const auto placements = std::span<const SkinnedAssemblyPlacementGPU>(m_skinnedAssemblyPlacementCPU).subspan(placementIndex);
							if (placements.front().slotCount != slots.size() || placements.front().instanceTransformIndex != drawRecord.instanceTransformIndex) continue;
							if (std::ranges::equal(slots, placements.first(slots.size()), [](const auto& slot, const auto& placement) {
								return slot.typeSlot == placement.skinningTypeSlot && slot.transformIndex == placement.slotTransformIndex;
							})) {
								drawRecord.skinnedAssemblyPlacementIndex = placementIndex;
								break;
							}
						}
					}
					packetDrawRecords.push_back(drawRecord);

					drawInfo.drawInfo.indices.push_back(drawRecordIndex);
					drawInfo.drawInfo.drawWorkloadKeysPerDraw.push_back(sourceRecord.workloadKeys);
					drawInfo.instanceDrawRecordIndices.push_back(drawRecordIndex);
					if (!sourceRecord.workloadKeys.empty()) {
						++m_stats.staticDirectWorkloadCacheHits;
					}
					for (const auto& workloadKey : sourceRecord.workloadKeys) {
						activeDrawSetInserts[workloadKey].push_back(SortedUnsignedIntBuffer::ActiveDrawSetEntry{
							.drawRecordIndex = drawRecordIndex,
							.generation = drawRecordGeneration
						});
						AppendActiveDrawSetRemoval(drawInfo, workloadKey, drawRecordIndex);
					}
				}
			}
		}

		if (visibilityDirtyStart < visibilityDirtyEnd) {
			JournalDrawRecordVisibilityRange(
				visibilityDirtyStart, visibilityDirtyEnd - visibilityDirtyStart);
		}

		if (!packetDrawRecords.empty()) {
			ZoneScopedN("ObjectManager::PublishStaticImportPacket::DrawRecordPages::StageDrawRecordRange");
			const auto firstRangeIt = std::find_if(
				instanceDrawRecordRanges.begin(),
				instanceDrawRecordRanges.end(),
				[](const auto& range) { return range.IsValid(); });
			if (firstRangeIt != instanceDrawRecordRanges.end()) {
				m_instanceDrawRecordBuffers->StageWriteRange(
					packetDrawRecords.data(),
					packetDrawRecords.size() * sizeof(InstanceDrawRecordCB),
					firstRangeIt->offset);
			}
		}

		const auto drawRecordBytes = packetDrawRecords.size() * sizeof(InstanceDrawRecordCB);
		m_stats.bulkReservedDrawRecordBytes += drawRecordBytes;
		m_stats.instanceDrawRecordsAllocated += packetDrawRecords.size();
		m_stats.staticDirectDrawRecords += packetDrawRecords.size();
	}
	m_stats.staticDirectDrawRecordUploadUs += static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - drawRecordUploadBegin).count());

	++m_stats.bulkReserveCalls;

	{
		ZoneScopedN("ObjectManager::PublishStaticImportPacket::ActiveDrawSetInserts");
		TracyPlot("ObjectManager.StaticImportPacket.ActiveWorkloadBuckets", static_cast<int64_t>(activeDrawSetInserts.size()));
		for (const auto& [workloadKey, entries] : activeDrawSetInserts) {
			if (!entries.empty()) {
				ZoneScopedN("ObjectManager::PublishStaticImportPacket::ActiveDrawSetInserts::InsertMany");
				ZoneValue(entries.size());
				const auto insertBegin = std::chrono::steady_clock::now();
				AppendActiveDrawSetEntries(workloadKey, entries);
				const auto insertEnd = std::chrono::steady_clock::now();
				m_stats.activeDrawSetInsertCalls += 1;
				m_stats.activeDrawSetInsertIndices += entries.size();
				m_stats.activeDrawSetInsertUs += static_cast<std::uint64_t>(
					std::chrono::duration_cast<std::chrono::microseconds>(insertEnd - insertBegin).count());
			}
		}
	}

	{
		ZoneScopedN("ObjectManager::PublishStaticImportPacket::FinalizeStats");
		const auto finalizeBegin = std::chrono::steady_clock::now();
		for (const auto& drawInfo : drawInfos) {
			if (!drawInfo.instanceDrawRecordIndices.empty()) {
				++m_stats.staticDirectGroupsImported;
			}
		}
		m_stats.staticDirectFinalizeUs += static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - finalizeBegin).count());
	}
	m_stats.staticDirectPacketPublishUs += static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - importBegin).count());
	m_stats.staticDirectImportUs += static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - importBegin).count());

	return drawInfos;
}

std::vector<Components::ObjectDrawInfo> ObjectManager::CommitPreparedStaticGroupsBulk(const br::render::PreparedStaticGroupsBulkPlan& plan) {
	br::render::StaticImportPacketPlan packetPlan;
	packetPlan.prepared = plan;
	return PublishStaticImportPacket(BuildStaticImportPacket(std::move(packetPlan)));
}

std::vector<Components::ObjectDrawInfo> ObjectManager::AddStaticGroupsBulk(const std::vector<br::render::StaticGroupBuildInfo>& groups) {
	auto plan = PrepareStaticGroupsBulkPlan(groups);
	return CommitPreparedStaticGroupsBulk(plan);
}

br::render::StaticObjectRemovalPayload ObjectManager::BuildStaticObjectRemovalPayload(std::span<const Components::ObjectDrawInfo> drawInfos) const {
	br::render::StaticObjectRemovalPayload payload;
	payload.drawInfoCount = drawInfos.size();
	std::size_t bufferRangeCount = 0;
	std::size_t activeRemovalCount = 0;
	std::size_t drawRecordCount = 0;
	std::size_t skinnedPlacementCount = 0;
	for (const auto& drawInfo : drawInfos) {
		auto selectedRangeCount = [](const auto& ownedPages, const auto& views) {
			if (!ownedPages.empty()) return ownedPages.size();
			if (!views.empty()) return views.size();
			return std::size_t{ 1 };
		};
		bufferRangeCount += selectedRangeCount(
			drawInfo.ownedPerObjectCBPages, drawInfo.perObjectCBViews);
		bufferRangeCount += drawInfo.ownedPerInstanceTransformPages.empty()
			? (drawInfo.perInstanceTransformViews.empty() ? 1u : drawInfo.perInstanceTransformViews.size())
			: drawInfo.ownedPerInstanceTransformPages.size();
		bufferRangeCount += drawInfo.ownedInstanceDrawRecordPages.empty()
			? (drawInfo.drawInfo.views.empty() ? 1u : drawInfo.drawInfo.views.size())
			: drawInfo.ownedInstanceDrawRecordPages.size();
		bufferRangeCount += selectedRangeCount(
			drawInfo.ownedNormalMatrixPages, drawInfo.normalMatrixViews);
		activeRemovalCount += drawInfo.activeDrawSetRemovals.size();
		drawRecordCount += !drawInfo.instanceDrawRecordIndices.empty()
			? drawInfo.instanceDrawRecordIndices.size()
			: drawInfo.drawInfo.indices.size();
		skinnedPlacementCount += drawInfo.skinnedAssemblyPlacementIndices.size();
	}
	payload.bufferRanges.reserve(bufferRangeCount);
	payload.activeDrawSetRemovals.reserve(activeRemovalCount);
	payload.drawRecordIndices.reserve(drawRecordCount);
	payload.skinnedAssemblyPlacementIndices.reserve(skinnedPlacementCount);

	const auto addRange = [&payload](
		const std::shared_ptr<org::DynamicBuffer>& buffer,
		const Components::ObjectDrawInfo::BufferRange& range,
		br::render::StaticObjectRemovalPayload::BufferKind kind)
	{
		if (buffer && range.IsValid()) {
			payload.bufferRanges.push_back(br::render::StaticObjectRemovalPayload::BufferRetireRange{ buffer, range, kind });
		}
	};
	const auto addRanges = [&addRange](
		const std::shared_ptr<org::DynamicBuffer>& buffer,
		const std::vector<Components::ObjectDrawInfo::BufferRange>& ranges,
		br::render::StaticObjectRemovalPayload::BufferKind kind)
	{
		for (const auto& range : ranges) {
			addRange(buffer, range, kind);
		}
	};
	const auto addView = [&payload](
		const std::shared_ptr<org::DynamicBuffer>& buffer,
		const std::shared_ptr<org::BufferView>& view,
		br::render::StaticObjectRemovalPayload::BufferKind kind)
	{
		if (!buffer || !view) {
			return;
		}
		payload.bufferRanges.push_back(br::render::StaticObjectRemovalPayload::BufferRetireRange{
			buffer,
			Components::ObjectDrawInfo::BufferRange{ view->GetOffset(), view->GetSize(), 1, view->GetSize() },
			kind
		});
	};

	for (const auto& drawInfo : drawInfos) {
		if (!drawInfo.ownedPerObjectCBPages.empty()) {
			addRanges(m_perObjectBuffers, drawInfo.ownedPerObjectCBPages, br::render::StaticObjectRemovalPayload::BufferKind::PerObject);
		} else if (!drawInfo.perObjectCBViews.empty()) {
			for (const auto& view : drawInfo.perObjectCBViews) {
				addView(m_perObjectBuffers, view, br::render::StaticObjectRemovalPayload::BufferKind::PerObject);
			}
		} else if (drawInfo.perObjectCBView) {
			addView(m_perObjectBuffers, drawInfo.perObjectCBView, br::render::StaticObjectRemovalPayload::BufferKind::PerObject);
		} else {
			addRange(m_perObjectBuffers, drawInfo.perObjectCBRange, br::render::StaticObjectRemovalPayload::BufferKind::PerObject);
		}

		if (!drawInfo.ownedPerInstanceTransformPages.empty()) {
			addRanges(m_perInstanceTransformBuffers, drawInfo.ownedPerInstanceTransformPages, br::render::StaticObjectRemovalPayload::BufferKind::InstanceTransform);
		} else if (!drawInfo.perInstanceTransformViews.empty()) {
			for (const auto& view : drawInfo.perInstanceTransformViews) {
				addView(m_perInstanceTransformBuffers, view, br::render::StaticObjectRemovalPayload::BufferKind::InstanceTransform);
			}
		} else {
			addRange(m_perInstanceTransformBuffers, drawInfo.perInstanceTransformRange, br::render::StaticObjectRemovalPayload::BufferKind::InstanceTransform);
		}

		if (!drawInfo.ownedInstanceDrawRecordPages.empty()) {
			addRanges(m_instanceDrawRecordBuffers, drawInfo.ownedInstanceDrawRecordPages, br::render::StaticObjectRemovalPayload::BufferKind::InstanceDrawRecord);
		} else if (!drawInfo.drawInfo.views.empty()) {
			for (const auto& view : drawInfo.drawInfo.views) {
				addView(m_instanceDrawRecordBuffers, view, br::render::StaticObjectRemovalPayload::BufferKind::InstanceDrawRecord);
			}
		} else {
			addRange(m_instanceDrawRecordBuffers, drawInfo.instanceDrawRecordRange, br::render::StaticObjectRemovalPayload::BufferKind::InstanceDrawRecord);
		}

		if (!drawInfo.ownedNormalMatrixPages.empty()) {
			addRanges(m_normalMatrixBuffer, drawInfo.ownedNormalMatrixPages, br::render::StaticObjectRemovalPayload::BufferKind::NormalMatrix);
		} else if (!drawInfo.normalMatrixViews.empty()) {
			for (const auto& view : drawInfo.normalMatrixViews) {
				addView(m_normalMatrixBuffer, view, br::render::StaticObjectRemovalPayload::BufferKind::NormalMatrix);
			}
		} else if (drawInfo.normalMatrixView) {
			addView(m_normalMatrixBuffer, drawInfo.normalMatrixView, br::render::StaticObjectRemovalPayload::BufferKind::NormalMatrix);
		} else {
			addRange(m_normalMatrixBuffer, drawInfo.normalMatrixRange, br::render::StaticObjectRemovalPayload::BufferKind::NormalMatrix);
		}

		if (!drawInfo.activeDrawSetRemovals.empty()) {
			payload.activeDrawSetRemovals.insert(
				payload.activeDrawSetRemovals.end(),
				drawInfo.activeDrawSetRemovals.begin(),
				drawInfo.activeDrawSetRemovals.end());
		} else {
			for (size_t i = 0; i < drawInfo.drawInfo.indices.size(); ++i) {
				const auto index = drawInfo.drawInfo.indices[i];
				if (i >= drawInfo.drawInfo.drawWorkloadKeysPerDraw.size()) {
					continue;
				}
				for (const auto& workloadKey : drawInfo.drawInfo.drawWorkloadKeysPerDraw[i]) {
					auto bucketIt = std::find_if(
						payload.activeDrawSetRemovals.begin(),
						payload.activeDrawSetRemovals.end(),
						[&workloadKey](const auto& bucket) { return bucket.workloadKey == workloadKey; });
					if (bucketIt == payload.activeDrawSetRemovals.end()) {
						auto& bucket = payload.activeDrawSetRemovals.emplace_back();
						bucket.workloadKey = workloadKey;
						bucket.indices.push_back(index);
					} else {
						bucketIt->indices.push_back(index);
					}
				}
			}
		}

		if (!drawInfo.instanceDrawRecordIndices.empty()) {
			payload.drawRecordIndices.insert(
				payload.drawRecordIndices.end(),
				drawInfo.instanceDrawRecordIndices.begin(),
				drawInfo.instanceDrawRecordIndices.end());
		} else {
			payload.drawRecordIndices.insert(
				payload.drawRecordIndices.end(),
				drawInfo.drawInfo.indices.begin(),
				drawInfo.drawInfo.indices.end());
		}
		payload.skinnedAssemblyPlacementIndices.insert(
			payload.skinnedAssemblyPlacementIndices.end(),
			drawInfo.skinnedAssemblyPlacementIndices.begin(),
			drawInfo.skinnedAssemblyPlacementIndices.end());
	}

	return payload;
}

void ObjectManager::RemoveObject(const Components::ObjectDrawInfo* drawInfo) {
#ifdef _DEBUG
	if (drawInfo == nullptr) {
		throw std::runtime_error("ObjectDrawInfo is null");
		return;
	}
#endif // _DEBUG

	RemoveObjectsBulk({ drawInfo });
}

void ObjectManager::RemoveObjectsBulk(
	const std::vector<const Components::ObjectDrawInfo*>& drawInfos,
	const br::render::RemoveObjectsBulkOptions& options)
{
	ZoneScopedN("ObjectManager::RemoveObjectsBulk");
	if (drawInfos.empty()) {
		return;
	}
	ZoneValue(drawInfos.size());
	std::vector<br::render::StaticObjectRemovalPayload> payloads;
	payloads.reserve(drawInfos.size());
	for (const auto* drawInfo : drawInfos) {
		if (!drawInfo) {
			continue;
		}
		payloads.push_back(BuildStaticObjectRemovalPayload(std::span<const Components::ObjectDrawInfo>(drawInfo, 1)));
	}
	RemoveStaticObjectsBulk(payloads, options);
}


void ObjectManager::RemoveObjectsBulk(const std::vector<const Components::ObjectDrawInfo *> &drawInfos) {
	RemoveObjectsBulk(drawInfos, {});
}

br::render::StaticObjectRemovalResult ObjectManager::RemoveStaticObjectsBulk(
	std::span<const br::render::StaticObjectRemovalPayload> payloads,
	const br::render::RemoveObjectsBulkOptions& options)
{
	ZoneScopedN("ObjectManager::RemoveStaticObjectsBulk");
	if (payloads.empty()) {
		return {};
	}
	std::lock_guard mutationLock(m_staticPublicationMutationMutex);
	ZoneValue(payloads.size());
	const auto removeBegin = std::chrono::steady_clock::now();
	++m_stats.bulkRemoveCalls;
	for (const auto& payload : payloads) {
		m_stats.bulkRemoveObjects += payload.drawInfoCount;
	}

	std::unordered_map<DrawWorkloadKey, std::size_t, DrawWorkloadKey::Hasher> activeDrawSetRemoveCounts;
	std::vector<DeferredBufferRangeRetire> deferredRetires;
	std::vector<std::uint32_t> tombstoneDrawRecordIndices;
	std::uint64_t pageDeallocUs = 0;
	std::uint64_t collectUs = 0;
	std::size_t totalBufferRanges = 0;
	std::size_t skippedInstanceDrawRecordRanges = 0;
	std::size_t totalDrawRecordIndices = 0;
	std::size_t totalSkinnedAssemblyPlacements = 0;
	for (const auto& payload : payloads) {
		totalBufferRanges += payload.inlineBufferRangeCount + payload.bufferRanges.size();
		totalDrawRecordIndices += payload.drawRecordIndices.size();
		totalSkinnedAssemblyPlacements += payload.skinnedAssemblyPlacementIndices.size();
	}
	TracyPlot("ObjectManager.RemoveStaticObjectsBulk.Payloads", static_cast<int64_t>(payloads.size()));
	TracyPlot("ObjectManager.RemoveStaticObjectsBulk.BufferRanges", static_cast<int64_t>(totalBufferRanges));
	TracyPlot("ObjectManager.RemoveStaticObjectsBulk.DrawRecordIndices", static_cast<int64_t>(totalDrawRecordIndices));
	if (options.deferBufferRangeRetirement) {
		deferredRetires.reserve(totalBufferRanges);
	}
	tombstoneDrawRecordIndices.reserve(totalDrawRecordIndices);

	const auto retireOrDeallocateRange = [this, &options, &pageDeallocUs, &deferredRetires](
		const std::shared_ptr<org::DynamicBuffer>& buffer,
		std::uint64_t offset,
		std::uint64_t size)
	{
		if (!buffer) {
			return;
		}
		if (options.deferBufferRangeRetirement) {
			deferredRetires.push_back(DeferredBufferRangeRetire{
				buffer,
				offset,
				size,
				options.retireFrame
			});
			return;
		}
		const auto begin = std::chrono::steady_clock::now();
		buffer->DeallocateRange(offset, size);
		pageDeallocUs += static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin).count());
	};
	const auto retireOrDeallocateView = [&retireOrDeallocateRange](const std::shared_ptr<org::DynamicBuffer>& buffer, const std::shared_ptr<org::BufferView>& view) {
		if (buffer && view) {
			retireOrDeallocateRange(buffer, view->GetOffset(), view->GetSize());
		}
	};
	const auto retireOrDeallocateOwnedRanges = [this, &options, &pageDeallocUs](const std::shared_ptr<org::DynamicBuffer>& buffer, const std::vector<Components::ObjectDrawInfo::BufferRange>& ranges) {
		if (!buffer) {
			return;
		}
		std::vector<Components::ObjectDrawInfo::BufferRange> sortedRanges;
		sortedRanges.reserve(ranges.size());
		for (const auto& range : ranges) {
			if (range.IsValid()) {
				sortedRanges.push_back(range);
			}
		}
		std::sort(sortedRanges.begin(), sortedRanges.end(), [](const auto& lhs, const auto& rhs) {
			return lhs.offset < rhs.offset;
		});
		if (options.deferBufferRangeRetirement) {
			EnqueueDeferredBufferRangeRetires(buffer, sortedRanges, options.retireFrame);
			return;
		}
		const auto begin = std::chrono::steady_clock::now();
		for (const auto& range : sortedRanges) {
			if (range.IsValid()) {
				buffer->DeallocateRange(range.offset, range.size);
			}
		}
		pageDeallocUs += static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - begin).count());
	};

	{
		ZoneScopedN("ObjectManager::RemoveObjectsBulk::CollectRetiresAndActiveRemovals");
		for (const auto& payload : payloads) {
			const auto retirePayloadRange = [&](const auto& retireRange) {
				if (!options.retireInstanceDrawRecordRanges &&
					retireRange.kind == br::render::StaticObjectRemovalPayload::BufferKind::InstanceDrawRecord) {
					++skippedInstanceDrawRecordRanges;
					return;
				}
				if (retireRange.range.IsValid()) {
					retireOrDeallocateRange(retireRange.buffer, retireRange.range.offset, retireRange.range.size);
				}
			};
			for (const auto& retireRange : std::span{ payload.inlineBufferRanges }.first(payload.inlineBufferRangeCount)) {
				retirePayloadRange(retireRange);
			}
			for (const auto& retireRange : payload.bufferRanges) {
				retirePayloadRange(retireRange);
			}
			const auto collectBegin = std::chrono::steady_clock::now();
			ForEachActiveDrawSetRemoval(payload, [&](const DrawWorkloadKey& workloadKey, auto indices) {
				activeDrawSetRemoveCounts[workloadKey] += indices.size();
			});
			collectUs += static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - collectBegin).count());
			tombstoneDrawRecordIndices.insert(
				tombstoneDrawRecordIndices.end(),
				payload.drawRecordIndices.begin(),
				payload.drawRecordIndices.end());
		}
	}
	if (!deferredRetires.empty()) {
		ZoneScopedN("ObjectManager::RemoveStaticObjectsBulk::EnqueueDeferredRetiresBatch");
		EnqueueDeferredBufferRangeRetires(std::move(deferredRetires));
	}
	TracyPlot(
		"ObjectManager.RemoveStaticObjectsBulk.SkippedInstanceDrawRecordRetireRanges",
		static_cast<int64_t>(skippedInstanceDrawRecordRanges));
	if (!tombstoneDrawRecordIndices.empty()) {
		ZoneScopedN("ObjectManager::RemoveStaticObjectsBulk::TombstoneDrawRecordsBatch");
		ZoneValue(tombstoneDrawRecordIndices.size());
		TombstoneDrawRecords(tombstoneDrawRecordIndices);
		StaticShadowChange shadows;
		for (const auto& payload : payloads) CollectStaticShadowsLocked(payload, shadows);
		ReportStaticShadowsLocked(shadows, false);
	}

	if (totalSkinnedAssemblyPlacements != 0u) {
		std::size_t invalidated = 0u;
		std::vector<std::uint32_t> freedRows;
		freedRows.reserve(totalSkinnedAssemblyPlacements);
			for (const auto& payload : payloads) {
			for (const auto placementIndex : payload.skinnedAssemblyPlacementIndices) {
				if (placementIndex >= m_skinnedAssemblyPlacementCPU.size()) continue;
				FreeSkinnedAssemblyPlacement(placementIndex);
				freedRows.push_back(placementIndex);
				++invalidated;
			}
		}
		if (invalidated != 0u) {
			StageSkinnedAssemblyPlacementRows(std::move(freedRows));
			const auto currentLive = m_activeSkinnedAssemblyPlacements->LiveSize();
			m_activeSkinnedAssemblyPlacements->SetLiveSize(currentLive > invalidated ? currentLive - invalidated : 0u);
			m_activeSkinnedAssemblyPlacements->AddActiveTombstoneEstimate(invalidated);
			const auto stale = m_activeSkinnedAssemblyPlacements->ActiveTombstoneEstimate();
			const auto span = m_activeSkinnedAssemblyPlacements->Size();
			if (stale >= 256u && stale * 3u >= span) {
				auto entries = m_activeSkinnedAssemblyPlacements->SnapshotActiveEntries();
				std::erase_if(entries, [this](const SortedUnsignedIntBuffer::ActiveDrawSetEntry& entry) {
					return entry.drawRecordIndex >= m_skinnedAssemblyPlacementCPU.size() ||
						m_skinnedAssemblyPlacementCPU[entry.drawRecordIndex].generation != entry.generation;
				});
				m_activeSkinnedAssemblyPlacements->AssignActiveSnapshot(std::move(entries));
			}
			PublishSkinnedPlacementSourceVersionLocked();
			spdlog::info("Skinned assembly placements: invalidated={} live={} activeEntries={} staleEstimate={}.",
				invalidated, m_activeSkinnedAssemblyPlacements->LiveSize(),
				m_activeSkinnedAssemblyPlacements->Size(), m_activeSkinnedAssemblyPlacements->ActiveTombstoneEstimate());
		}
	}

	m_stats.bulkRemovePageDeallocUs += pageDeallocUs;
	m_stats.bulkRemoveCollectUs += collectUs;
	TracyPlot("ObjectManager.RemoveObjectsBulk.ActiveBuckets", static_cast<int64_t>(activeDrawSetRemoveCounts.size()));

	std::size_t activeRemoveIndexCount = 0;
	for (const auto& [workloadKey, removeCount] : activeDrawSetRemoveCounts) {
		if (removeCount == 0) {
			continue;
		}
		activeRemoveIndexCount += removeCount;
		auto activeDrawSetIt = m_activeDrawSetIndices.find(workloadKey);
		if (activeDrawSetIt == m_activeDrawSetIndices.end() || !activeDrawSetIt->second) {
			spdlog::warn(
				"ObjectManager::RemoveObjectsBulk: missing active draw set while removing {} indices blend={} phase={} clodOnly={}",
				removeCount,
				workloadKey.BlendBits(),
				workloadKey.renderPhase.hash,
				workloadKey.clodOnly);
			continue;
		}
		ZoneScopedN("ObjectManager::RemoveStaticObjectsBulk::ActiveDrawSetTombstone");
		ZoneValue(removeCount);
		const auto activeRemoveBegin = std::chrono::steady_clock::now();
		const auto currentLive = activeDrawSetIt->second->LiveSize();
		activeDrawSetIt->second->SetLiveSize(currentLive > removeCount ? currentLive - removeCount : 0u);
		activeDrawSetIt->second->AddActiveTombstoneEstimate(removeCount);
		TracyPlot("ObjectManager.RemoveStaticObjectsBulk.ActiveSetSize", static_cast<int64_t>(activeDrawSetIt->second->Size()));
		TracyPlot("ObjectManager.RemoveStaticObjectsBulk.ActiveSetLiveSize", static_cast<int64_t>(activeDrawSetIt->second->LiveSize()));
		TracyPlot("ObjectManager.RemoveStaticObjectsBulk.ActiveSetTombstoneEstimate", static_cast<int64_t>(activeDrawSetIt->second->ActiveTombstoneEstimate()));
		MaybeQueueActiveDrawSetCompaction(workloadKey, activeDrawSetIt->second);
		const auto activeRemoveEnd = std::chrono::steady_clock::now();
		m_stats.activeDrawSetRemoveCalls += 1;
		m_stats.activeDrawSetRemoveIndices += removeCount;
		m_stats.activeDrawSetRemoveUs += static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::microseconds>(activeRemoveEnd - activeRemoveBegin).count());
	}
	TracyPlot("ObjectManager.RemoveStaticObjectsBulk.ActiveRemoveIndices", static_cast<int64_t>(activeRemoveIndexCount));

	m_stats.bulkRemoveUs += static_cast<std::uint64_t>(
		std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now() - removeBegin).count());
	const auto mutationCoverageGeneration =
		m_objectBufferMutationGeneration.fetch_add(1, std::memory_order_acq_rel) + 1u;
	// Seal the new generation even when no payload staged a row (see
	// PublishStaticImportTransactionsBulk).
	m_objectBufferGraphDirty.store(true, std::memory_order_release);
	SealDesiredBufferStateLocked();
	return { mutationCoverageGeneration };
}

br::render::StaticObjectRemovalResult ObjectManager::RemoveStaticObjectsBulk(
	std::span<const br::render::StaticObjectRemovalPayload> payloads) {
	return RemoveStaticObjectsBulk(payloads, {});
}

br::render::StaticVisibilityUpdateResult ObjectManager::SetStaticObjectsVisibleBulk(
	std::span<br::render::StaticObjectResidencyHandle*> handles,
	bool visible)
{
	ZoneScopedN("ObjectManager::SetStaticObjectsVisibleBulk");
	std::lock_guard mutationLock(m_staticPublicationMutationMutex);
	br::render::StaticVisibilityUpdateResult spans;
	std::unordered_map<DrawWorkloadKey, std::vector<SortedUnsignedIntBuffer::ActiveDrawSetEntry>, DrawWorkloadKey::Hasher> inserts;
	StaticShadowChange shadows;
	for (auto* handle : handles) {
		if (!handle || handle->visible == visible) continue;
		auto& payload = handle->destructionPayload;
		CollectStaticShadowsLocked(payload, shadows);
		if (!visible) {
			TombstoneDrawRecords(payload.drawRecordIndices);
			ForEachActiveDrawSetRemoval(payload, [&](const DrawWorkloadKey& workloadKey, auto indices) {
				auto found = m_activeDrawSetIndices.find(workloadKey);
				if (found == m_activeDrawSetIndices.end() || !found->second) return;
				const auto count = static_cast<std::uint64_t>(indices.size());
				const auto currentLive = found->second->LiveSize();
				found->second->SetLiveSize(currentLive > count ? currentLive - count : 0u);
				found->second->AddActiveTombstoneEstimate(count);
				MaybeQueueActiveDrawSetCompaction(workloadKey, found->second);
				spans[workloadKey] = found->second->Size();
			});
		} else {
			std::unordered_map<std::uint32_t, std::uint32_t> generations;
			generations.reserve(payload.drawRecordIndices.size());
			for (const auto index : payload.drawRecordIndices) generations[index] = ActivateDrawRecord(index);
			ForEachActiveDrawSetRemoval(payload, [&](const DrawWorkloadKey& workloadKey, auto indices) {
				auto& entries = inserts[workloadKey];
				entries.reserve(entries.size() + indices.size());
				for (const auto index : indices) {
					if (const auto found = generations.find(index); found != generations.end()) {
						entries.push_back({ index, found->second });
					}
				}
			});
		}
		handle->visible = visible;
	}
	for (auto& [workloadKey, entries] : inserts) {
		if (entries.empty()) continue;
		auto buffer = EnsureActiveDrawSetIndices(workloadKey, entries.size());
		buffer->AppendActiveEntries(entries);
		buffer->SetLiveSize(buffer->LiveSize() + entries.size());
		spans[workloadKey] = buffer->Size();
	}
	ReportStaticShadowsLocked(shadows, visible);
	SealDesiredBufferStateLocked();
	return spans;
}

void ObjectManager::UpdatePerObjectBuffer(org::BufferView* view, PerObjectCB& data) {
	std::lock_guard<std::mutex> lock(m_objectUpdateMutex);
	m_perObjectBuffers->UpdateView(view, &data);
}

void ObjectManager::UpdateNormalMatrixBuffer(org::BufferView* view, void* data) {
	std::lock_guard<std::mutex> lock(m_normalMatrixUpdateMutex);
	m_normalMatrixBuffer->UpdateView(view, data);
}

org::runtime::BulkWriteHandle ObjectManager::BeginPerObjectBulkWrite(size_t minimumSize) {
	return m_perObjectBuffers->BeginBulkWrite(minimumSize);
}

void ObjectManager::EndPerObjectBulkWrite(size_t dirtyOffset, size_t dirtySize) {
	m_perObjectBuffers->EndBulkWrite(dirtyOffset, dirtySize);
}

org::runtime::BulkWriteHandle ObjectManager::BeginPerInstanceTransformBulkWrite(size_t minimumSize) {
	return m_perInstanceTransformBuffers->BeginBulkWrite(minimumSize);
}

void ObjectManager::EndPerInstanceTransformBulkWrite(size_t dirtyOffset, size_t dirtySize) {
	m_perInstanceTransformBuffers->EndBulkWrite(dirtyOffset, dirtySize);
}

org::runtime::BulkWriteHandle ObjectManager::BeginNormalMatrixBulkWrite(size_t minimumSize) {
	return m_normalMatrixBuffer->BeginBulkWrite(minimumSize);
}

void ObjectManager::EndNormalMatrixBulkWrite(size_t dirtyOffset, size_t dirtySize) {
	m_normalMatrixBuffer->EndBulkWrite(dirtyOffset, dirtySize);
}

const std::shared_ptr<org::DynamicBuffer>& ObjectManager::MovedRowBuffer(std::size_t index) const {
	static_assert(br::render::kMovedRowVariants == std::array{ br::render::kObjectPerObjectVariant,
		br::render::kObjectInstanceTransformVariant, br::render::kObjectNormalMatrixVariant });
	return index == 0 ? m_perObjectBuffers : index == 1 ? m_perInstanceTransformBuffers : m_normalMatrixBuffer;
}

void ObjectManager::NoteMovedRows(std::uint64_t variant, const org::runtime::BulkWriteHandle& written,
	std::span<const std::pair<size_t, size_t>> rows) {
	const auto index = static_cast<std::size_t>(std::ranges::find(br::render::kMovedRowVariants, variant) - br::render::kMovedRowVariants.begin());
	if (index >= m_movedRows.size()) throw std::invalid_argument("ObjectManager::NoteMovedRows: not a moved row buffer");
	auto& tracker = m_movedRows[index];
	const auto sequence = MovedRowBuffer(index)->VersionedGraphWriteSequence();
	for (const auto& [begin, end] : rows)
		tracker.Written(begin / tracker.Stride(), std::as_bytes(std::span(written.data + begin, end - begin)), sequence);
}

std::shared_ptr<const br::render::MovedObjectRows> ObjectManager::CaptureMovedRows(const br::render::PublishedRendererState* published) {
	const auto objects = published ? published->drawRecords.payload.Get<br::render::PublishedObjectBufferState>() : nullptr;
	if (!objects) return nullptr;
	auto moved = std::make_shared<br::render::MovedObjectRows>();
	bool any = false;
	for (std::size_t i = 0; i < m_movedRows.size(); ++i) {
		const auto version = objects->FindVersion(br::render::kMovedRowVariants[i]);
		if (!version) continue;
		moved->buffers[i] = m_movedRows[i].Capture(version->writeSequence, version->elementCount);
		any |= !moved->buffers[i].rows.empty();
	}
	return any ? moved : nullptr;
}

br::render::MovedRowBuffers ObjectManager::MovedRowBufferResolvers() {
	return { ProvideResolver(Builtin::PerObjectBuffer), ProvideResolver(Builtin::PerInstanceTransformBuffer),
		ProvideResolver(Builtin::NormalMatrixBuffer) };
}

std::shared_ptr<org::Resource> ObjectManager::ProvideResource(org::ResourceIdentifier const& key) {
	// Not operator[]: the graph build calls this, and it must not insert into the map.
	const auto it = m_resources.find(key);
	return it != m_resources.end() ? it->second : nullptr;
}

std::vector<org::ResourceIdentifier> ObjectManager::GetSupportedKeys() {
	std::vector<org::ResourceIdentifier> keys;
	keys.reserve(m_resources.size());
	for (auto const& [key, _] : m_resources)
		keys.push_back(key);

	return keys;
}

std::shared_ptr<org::IResourceResolver> ObjectManager::ProvideResolver(org::ResourceIdentifier const& key) {
	const auto it = m_graphBufferResolvers.find(key);
	return it != m_graphBufferResolvers.end() ? it->second : nullptr;
}

std::vector<org::ResourceIdentifier> ObjectManager::GetSupportedResolverKeys() {
	std::vector<org::ResourceIdentifier> keys;
	keys.reserve(m_graphBufferResolvers.size());
	for (const auto& [key, _] : m_graphBufferResolvers) keys.push_back(key);
	return keys;
}
