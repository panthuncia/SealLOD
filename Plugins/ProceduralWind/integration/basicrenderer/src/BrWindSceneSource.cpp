#include "ProceduralWindIntegration/BrWindSceneSource.h"

#include "Resources/Buffers/Buffer.h"

#include "Render/PassExecutionContext.h"
#include "Resources/GloballyIndexedResource.h"

#include <BasicRenderer/Diagnostics/CLodTelemetry.h>
#include <BasicRenderer/Diagnostics/OutputTypes.h>
#include <BasicRenderer/Extensions/RenderContext.h>
#include <BasicRenderer/Extensions/ShaderBuffers.h>
#include <BasicRenderer/Extensions/WindPaletteService.h>
#include <BasicRenderer/Scene/Animation/Skeleton.h>
#include <BasicRenderer/Streaming/PoseState.h>
#include <BasicRenderer/Streaming/RendererStateArtifacts.h>
#include <BasicRenderer/Streaming/VersionedGpuBuffer.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace br::wind {

namespace {

// Row vectors, as the shaders have it.
DirectX::XMMATRIX ToMatrix(const org::clod::ClusterLODAssemblyTransform& t)
{
    return DirectX::XMMATRIX(
        t.row0.x, t.row1.x, t.row2.x, 0.0f, t.row0.y, t.row1.y, t.row2.y, 0.0f,
        t.row0.z, t.row1.z, t.row2.z, 0.0f, t.row0.w, t.row1.w, t.row2.w, 1.0f);
}

// An upper bound of how much the matrix lengthens a vector (SkinningMaxAxisScale_RowVector); exact without shear.
float LargestScale(const DirectX::XMMATRIX& matrix)
{
    float largest = 0.0f;
    for (int row = 0; row < 3; ++row) {
        float sum = 0.0f;
        for (int other = 0; other < 3; ++other) sum += std::abs(DirectX::XMVectorGetX(DirectX::XMVector3Dot(matrix.r[row], matrix.r[other])));
        largest = (std::max)(largest, sum);
    }
    return std::sqrt(largest);
}

const UpdateContext* FrameUpdate(const org::IHostExecutionData* hostData)
{
    return hostData ? hostData->Get<UpdateContext>() : nullptr;
}

std::shared_ptr<const br::render::PublishedObjectBufferState> PublishedObjects(const UpdateContext& update)
{
    if (!update.publishedRendererState) return nullptr;
    return update.publishedRendererState->drawRecords.payload.Get<br::render::PublishedObjectBufferState>();
}

// What the wind passes' Update (and the build-time seed) took from the frame before wind was a module, with the same checks:
// the palette service, the pose state, the object buffer state and both placement buffer versions.
bool ReadPublishedScene(const UpdateContext& update, WindSceneFrame& out)
{
    if (!update.windPaletteService || !update.poses) return false;
    const auto publishedObjects = PublishedObjects(update);
    if (!publishedObjects) return false;
    const auto placementVersion = publishedObjects->FindVersion(br::render::kObjectSkinnedPlacementVariant);
    const auto activePlacementVersion = publishedObjects->FindVersion(br::render::kObjectActiveSkinnedPlacementVariant);
    if (!placementVersion || !activePlacementVersion) return false;
    out.activeInstanceRevision = update.poses->activeInstanceRevision;
    out.placementRecordCount = static_cast<std::uint32_t>(placementVersion->elementCount);
    out.skinnedPlacements = placementVersion->resource;
    out.activeSkinnedPlacements = activePlacementVersion->resource;
    out.activeSkinnedPlacementElementCount = static_cast<std::uint64_t>(activePlacementVersion->elementCount);
    const auto& activePlacementEntries = publishedObjects->activePlacementEntries;
    out.displacementBounds = update.skinDisplacementBounds;
    out.activePlacementEntryCount = activePlacementEntries ? static_cast<std::uint32_t>(activePlacementEntries->size()) : 0u;
    return true;
}

WindFrameSettings ToWindSettings(const ProceduralWindFrameSettings& settings)
{
    WindFrameSettings out;
    out.displacementScale = settings.displacementScale;
    out.innerRadius = settings.innerRadius;
    out.outerRadius = settings.outerRadius;
    out.skeletonLodQualityCurve = settings.skeletonLodQualityCurve;
    out.skeletonLodStaticCutoff = settings.skeletonLodStaticCutoff;
    out.skeletonLodHysteresis = settings.skeletonLodHysteresis;
    out.forcedSkeletonLod = settings.forcedSkeletonLod;
    out.skeletonLodCapacityTarget = settings.skeletonLodCapacityTarget;
    out.skeletonLodLateReserve = settings.skeletonLodLateReserve;
    out.occlusionCullingEnabled = settings.occlusionCullingEnabled;
    return out;
}

std::vector<WindBoneInvariant> ToWindInvariants(std::span<const SkeletonWindBoneInvariant> invariants)
{
    std::vector<WindBoneInvariant> out;
    out.reserve(invariants.size());
    for (const auto& invariant : invariants) {
        WindBoneInvariant converted;
        converted.flags = invariant.flags;
        converted.branchAxis = { invariant.branchAxis.x, invariant.branchAxis.y, invariant.branchAxis.z };
        converted.branchTangent = { invariant.branchTangent.x, invariant.branchTangent.y, invariant.branchTangent.z };
        out.push_back(converted);
    }
    return out;
}

} // namespace

bool BrWindSceneSource::ReadFrame(const org::IHostExecutionData* hostData, WindHostFrame& out) const
{
    out = WindHostFrame{};
    const auto* update = FrameUpdate(hostData);
    if (!update) return false;
    out.settings = ToWindSettings(update->proceduralWind);
    const auto views = update->Views();
    const auto view = std::ranges::find(views, update->primaryViewID, &PreparedViewFrameData::id);
    if (view != views.end()) {
        out.cameraIndex = view->cameraBufferIndex;
        out.depthHistory = static_cast<bool>(view->depthHistory);
    }
    if (update->outputType == static_cast<unsigned int>(OutputType::SKELETONS)) out.debugView = WindDebugView::Skeletons;
    else if (update->outputType == static_cast<unsigned int>(OutputType::SKELETON_BOUNDING_SPHERES)) out.debugView = WindDebugView::BoundingSpheres;
    out.outputWidth = update->outputResolution.x;
    out.outputHeight = update->outputResolution.y;
    return true;
}

bool BrWindSceneSource::ReadScene(const org::IHostExecutionData* hostData, WindSceneFrame& out) const
{
    const auto* update = FrameUpdate(hostData);
    return update && ReadPublishedScene(*update, out);
}

bool BrWindSceneSource::HasBuildFrame() const
{
    return br::render::BuildUpdateContext() != nullptr;
}

bool BrWindSceneSource::ReadBuildScene(WindSceneFrame& out) const
{
    const auto* update = br::render::BuildUpdateContext();
    return update && ReadPublishedScene(*update, out);
}

WindTransientRegion BrWindSceneSource::ReserveTransientRegion(const org::IHostExecutionData* hostData, std::uint32_t capacityMatrices) const
{
    const auto* update = FrameUpdate(hostData);
    if (!update || !update->windPaletteService) return {};
    const auto region = update->windPaletteService->ReserveTransientWindRegion(capacityMatrices);
    WindTransientRegion out;
    out.transformBaseMatrices = region.transformBaseMatrices;
    out.previousTransformBaseMatrices = region.previousTransformBaseMatrices;
    out.inverseSkinBaseMatrices = region.inverseSkinBaseMatrices;
    out.capacityMatrices = region.capacityMatrices;
    out.valid = region.valid;
    return out;
}

void BrWindSceneSource::EnsureTransientInstanceSlots(const org::IHostExecutionData* hostData, std::uint32_t rowCount) const
{
    const auto* update = FrameUpdate(hostData);
    if (update && update->windPaletteService) update->windPaletteService->EnsureTransientWindInstanceSlots(rowCount);
}

std::uint32_t BrWindSceneSource::TransientSkinSlotBase() const
{
    return kSkinningTransientSlotBase;
}

void BrWindSceneSource::ForEachWindSkeleton(const org::IHostExecutionData* hostData,
    const std::function<void(const WindSkeletonInstance&)>& visit) const
{
    const auto* update = FrameUpdate(hostData);
    if (!update || !update->poses) return;
    for (const auto& instance : update->poses->activeInstances) {
        if (!instance.baseSkeleton || !instance.baseSkeleton->HasWindSimulationGroups()) continue;
        visit(WindSkeletonInstance{ instance.baseSkeleton, instance.instanceSlot });
    }
}

void BrWindSceneSource::ForEachActivePlacement(const org::IHostExecutionData* hostData,
    const std::function<void(std::uint32_t skinningTypeSlot, const DirectX::XMFLOAT4& bindSphere, float scale)>& visit) const
{
    const auto* update = FrameUpdate(hostData);
    const auto publishedObjects = update ? PublishedObjects(*update) : nullptr;
    if (!publishedObjects) return;
    const auto& placementRecords = publishedObjects->placementRecords;
    const auto& activeEntries = publishedObjects->activePlacementEntries;
    if (!placementRecords || !activeEntries) return;
    for (const auto& activeEntry : *activeEntries) {
        if (activeEntry.drawRecordIndex >= placementRecords->size()) continue;
        const auto& placement = (*placementRecords)[activeEntry.drawRecordIndex];
        if (placement.generation != activeEntry.generation) continue;
        DirectX::XMFLOAT4 sphere = placement.localBoundingSphere;
        sphere.w *= (std::max)(placement.boundsScale, 1.0f);
        float scale = 1.0f;
        org::clod::ClusterLODAssemblyTransform toObject;
        if (placement.slotTransformIndex != 0xFFFFFFFFu && update->windPaletteService &&
            update->windPaletteService->FindSlotTransform(placement.slotTransformIndex, toObject)) {
            const DirectX::XMMATRIX matrix = ToMatrix(toObject);
            const DirectX::XMMATRIX inverse = DirectX::XMMatrixInverse(nullptr, matrix);
            const float radius = sphere.w * LargestScale(inverse);
            DirectX::XMStoreFloat4(&sphere, DirectX::XMVector3Transform(DirectX::XMVectorSet(sphere.x, sphere.y, sphere.z, 1.0f), inverse));
            sphere.w = radius;
            scale = LargestScale(matrix);
        }
        visit(placement.skinningTypeSlot, sphere, scale);
    }
}

void BrWindSceneSource::SetWindReach(const org::IHostExecutionData* hostData, std::uint32_t instanceSlot, float reach) const
{
    const auto* update = FrameUpdate(hostData);
    if (update && update->windPaletteService) update->windPaletteService->SetWindReach(instanceSlot, reach);
}

bool BrWindSceneSource::DescribeSkeleton(const void* skeletonIdentity, WindSkeletonDescription& out) const
{
    if (!skeletonIdentity) return false;
    // ForEachWindSkeleton's skeletons are the pose state's base skeletons.
    const auto& skeleton = *static_cast<const Skeleton*>(skeletonIdentity);
    out = WindSkeletonDescription{};
    out.profileIdentity = std::string(skeleton.GetWindProfileIdentity());
    out.boneCount = skeleton.GetBoneCount();

    const auto& authored = skeleton.GetDynamicWindMetadata();
    out.authored.enabled = authored.enabled;
    out.authored.gustAttenuation = authored.gustAttenuation;
    out.authored.skeletonLodQualityBias = authored.skeletonLodQualityBias;
    out.authored.groups.reserve(authored.groups.size());
    for (const auto& group : authored.groups) {
        WindAuthoredGroup converted;
        converted.flags = group.flags;
        converted.profileGroupId = group.profileGroupId;
        converted.influence = group.influence;
        converted.minInfluence = group.minInfluence;
        converted.maxInfluence = group.maxInfluence;
        converted.shiftTop = group.shiftTop;
        out.authored.groups.push_back(converted);
    }
    out.authored.bones.reserve(authored.bones.size());
    for (const auto& bone : authored.bones) {
        WindAuthoredBone converted;
        converted.chainOriginBoneIndex = bone.chainOriginBoneIndex;
        converted.indexInBoneChain = bone.indexInBoneChain;
        converted.chainBoneCount = bone.chainBoneCount;
        out.authored.bones.push_back(converted);
    }

    const auto lodVariants = skeleton.GetSkeletonLodVariants();
    out.lodVariants.reserve(lodVariants.size());
    for (const auto& variant : lodVariants) {
        WindSkeletonLodVariant converted;
        converted.level = variant.level;
        converted.normalizedQuality = variant.normalizedQuality;
        converted.collapseError = variant.collapseError;
        converted.parentIndices = variant.parentIndices;
        converted.inverseBindMatrices = variant.inverseBindMatrices;
        converted.bindGlobalMatrices = variant.bindGlobalMatrices;
        converted.windSimulationGroupIndices = variant.windSimulationGroupIndices;
        converted.windBoneInvariants = ToWindInvariants(variant.windBoneInvariants);
        converted.windResponseScales = variant.windResponseScales;
        converted.baseToLodBone = variant.baseToLodBone;
        converted.lodToBaseBone = variant.lodToBaseBone;
        out.lodVariants.push_back(std::move(converted));
    }

    out.windSimulationGroupIndices = skeleton.GetWindSimulationGroupIndices();
    out.parentIndices = skeleton.GetParentIndices();
    out.windBoneInvariants = ToWindInvariants(skeleton.GetWindBoneInvariants());
    out.bindGlobalMatrices = skeleton.GetBindGlobalMatrices();
    out.inverseBindMatrices = skeleton.GetInverseBindMatrices();
    out.boneNames = skeleton.GetBoneNames();
    return true;
}

void BrWindSceneSource::PublishVisibilityTelemetry(const WindVisibilityTelemetry& telemetry) const
{
    org::clod::PublishCLodTelemetrySnapshot(org::clod::g_dynamicWindVisibility, org::clod::DynamicWindVisibilitySnapshot{
        .phase1Accepted = telemetry.phase1Accepted,
        .phase2Accepted = telemetry.phase2Accepted,
        .deferred = telemetry.deferred,
        .capacityRejects = telemetry.capacityRejects,
        .bucketOverflow = telemetry.bucketOverflow,
        .deferredOverflow = telemetry.deferredOverflow,
    });
}

} // namespace br::wind
