#pragma once

// What the procedural wind passes need from the scene they animate: the frame's wind settings and main view, the published
// skinned placements and their buffers, the skeletons that have wind simulation groups (with their LOD variants and authored
// wind metadata), the host's transient bone palette range, and a sink for the GPU visibility telemetry. A host implements
// IWindSceneSource; BasicRenderer's implementation is in integration/basicrenderer/ (BrWindSceneSource.h). Nothing here
// names a renderer type.

#include <DirectXMath.h>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace org { class GloballyIndexedResource; }
namespace org { struct IHostExecutionData; }

namespace br::wind {

// The frame's procedural wind settings, as the host's settings give them (BasicRenderer: ProceduralWindFrameSettings).
struct WindFrameSettings {
    float displacementScale = 0.0f;
    float innerRadius = 0.0f;
    float outerRadius = 0.0f;
    std::vector<float> skeletonLodQualityCurve;
    float skeletonLodStaticCutoff = 0.0f;
    float skeletonLodHysteresis = 0.0f;
    std::int32_t forcedSkeletonLod = -1;
    float skeletonLodCapacityTarget = 0.95f;
    float skeletonLodLateReserve = 0.10f;
    bool occlusionCullingEnabled = true;
};

// The wind debug views the host's output selection can ask for.
enum class WindDebugView : std::uint8_t {
    None,
    Skeletons,        // the active wind skeletons, coloured by LOD
    BoundingSpheres,  // the skinned placements' bounding spheres
};

// What a frame's host data tells the wind passes, read on the render thread.
struct WindHostFrame {
    WindFrameSettings settings;
    std::uint32_t cameraIndex = 0u;    // the main view's row of the camera buffer (wind.view's WindLoadCamera)
    bool depthHistory = false;         // the main view's linear depth holds last frame's depth
    WindDebugView debugView = WindDebugView::None;
    std::uint32_t outputWidth = 0u;    // the debug view's target
    std::uint32_t outputHeight = 0u;
};

// The host's transient bone palette range the wind passes write this frame (BasicRenderer: TransientWindRegion).
struct WindTransientRegion {
    std::uint32_t transformBaseMatrices = 0u;
    std::uint32_t previousTransformBaseMatrices = 0u;
    std::uint32_t inverseSkinBaseMatrices = 0u;
    std::uint32_t capacityMatrices = 0u;
    bool valid = false;
};

// The scene a frame (or, at a graph build, the last frame before it) publishes to the wind passes.
struct WindSceneFrame {
    std::uint64_t activeInstanceRevision = 0u;   // changes with the set of live skeleton instances
    std::uint32_t placementRecordCount = 0u;     // rows of skinnedPlacements; a skeleton's transient row has its record's index
    // The skinned placement records (one per skinned assembly) and the active placement list, as GPU buffers.
    std::shared_ptr<org::GloballyIndexedResource> skinnedPlacements;
    std::shared_ptr<org::GloballyIndexedResource> activeSkinnedPlacements;
    std::uint64_t activeSkinnedPlacementElementCount = 0u; // the active list buffer's resident element count
    std::uint32_t activePlacementEntryCount = 0u;          // the active list's entries on the CPU
    // By skinning type slot, the largest offset the type's materials displace its surface by, object units, which the placements'
    // bounding spheres do not hold. Slots past the end and a null list: none. A change of the values is another list.
    std::shared_ptr<const std::vector<float>> displacementBounds;
};

// A live skeleton instance with wind simulation groups: its skeleton (held while the wind passes cache what they derived from
// it; the pointer is its identity) and its row of the skinning instance table.
struct WindSkeletonInstance {
    std::shared_ptr<const void> skeleton;
    std::uint32_t instanceSlot = 0u;
};

// A bone's precomputed wind frame (BasicRenderer: SkeletonWindBoneInvariant).
struct WindBoneInvariant {
    std::uint32_t flags = 0u;
    std::array<float, 3> branchAxis{ 0.0f, 0.0f, 1.0f };
    std::array<float, 3> branchTangent{ 1.0f, 0.0f, 0.0f };
};

// A skeleton's authored wind metadata (BasicRenderer: DynamicWindMetadata), the fields the wind passes read.
struct WindAuthoredGroup {
    std::uint32_t flags = 0u;
    std::uint32_t profileGroupId = 0xFFFFFFFFu;
    float influence = 1.0f;
    float minInfluence = 0.0f;
    float maxInfluence = 0.0f;
    float shiftTop = 0.0f;
};

struct WindAuthoredBone {
    std::uint32_t chainOriginBoneIndex = 0xFFFFFFFFu;
    std::uint32_t indexInBoneChain = 0u;
    std::uint32_t chainBoneCount = 0u;
};

struct WindAuthoredMetadata {
    static constexpr std::uint32_t GroupFlagDualInfluence = 1u << 0u;
    static constexpr std::uint32_t GroupFlagTrunk = 1u << 1u;

    bool enabled = false;
    float gustAttenuation = 0.0f;
    float skeletonLodQualityBias = 1.0f;
    std::vector<WindAuthoredGroup> groups;
    std::vector<WindAuthoredBone> bones;
};

// One LOD variant of a skeleton (BasicRenderer: SkeletonLodVariant). The spans stay valid while the skeleton is held.
struct WindSkeletonLodVariant {
    std::uint32_t level = 0u;
    float normalizedQuality = 1.0f;
    float collapseError = 0.0f;
    std::span<const std::int32_t> parentIndices;
    std::span<const DirectX::XMFLOAT4X4> inverseBindMatrices;
    std::span<const DirectX::XMFLOAT4X4> bindGlobalMatrices;
    std::span<const std::uint32_t> windSimulationGroupIndices;
    std::vector<WindBoneInvariant> windBoneInvariants;
    std::span<const float> windResponseScales;
    std::span<const std::uint32_t> baseToLodBone;
    std::span<const std::uint32_t> lodToBaseBone;
};

// What the wind passes derive a skeleton's simulation layout from. The spans stay valid while the skeleton is held.
struct WindSkeletonDescription {
    std::string profileIdentity;                 // the wind profile the skeleton's model resolves to
    std::uint32_t boneCount = 0u;
    WindAuthoredMetadata authored;
    std::vector<WindSkeletonLodVariant> lodVariants; // empty: the base skeleton only
    std::span<const std::uint32_t> windSimulationGroupIndices;
    std::span<const std::int32_t> parentIndices;
    std::vector<WindBoneInvariant> windBoneInvariants;
    std::span<const DirectX::XMMATRIX> bindGlobalMatrices;
    std::span<const DirectX::XMMATRIX> inverseBindMatrices;
    std::span<const std::string> boneNames;
};

// What the GPU visibility counters read back to, for the host's telemetry.
struct WindVisibilityTelemetry {
    std::uint32_t phase1Accepted = 0u;
    std::uint32_t phase2Accepted = 0u;
    std::uint32_t deferred = 0u;
    std::uint32_t capacityRejects = 0u;
    std::uint32_t bucketOverflow = 0u;
    std::uint32_t deferredOverflow = 0u;
};

class IWindSceneSource {
public:
    virtual ~IWindSceneSource() = default;

    // The frame's values (org::UpdateExecutionContext::hostData, org::PassPrepareContext::preparationData). False when
    // hostData carries none; `out` then holds the defaults.
    virtual bool ReadFrame(const org::IHostExecutionData* hostData, WindHostFrame& out) const = 0;
    // The frame's published scene. False when any part of it is missing (no frame data, no pose state, no placement buffers).
    virtual bool ReadScene(const org::IHostExecutionData* hostData, WindSceneFrame& out) const = 0;

    // Inside a frame-graph build, the scene of the last frame before it, so the new graph's first declaration matches what
    // its first frame finds. HasBuildFrame: whether there is such a frame at all; ReadBuildScene: false when part of its
    // scene is missing. Build thread only.
    virtual bool HasBuildFrame() const = 0;
    virtual bool ReadBuildScene(WindSceneFrame& out) const = 0;

    // The transient palette range for this frame (capacity in matrices), and room for `rowCount` transient skinning rows.
    // Render thread, during Update; hostData is the frame's.
    virtual WindTransientRegion ReserveTransientRegion(const org::IHostExecutionData* hostData, std::uint32_t capacityMatrices) const = 0;
    virtual void EnsureTransientInstanceSlots(const org::IHostExecutionData* hostData, std::uint32_t rowCount) const = 0;
    // The first skinning-instance slot of the host's transient range: an instance's transient skeleton is written at this base
    // plus the index of its placement record, where the host's skinning reads it.
    virtual std::uint32_t TransientSkinSlotBase() const { return 65536u; }

    // The farthest the wind moves a point of the skeleton at this instance slot from its bind pose, object units: the host must cull
    // the skeleton's instances with bounds that hold the bind pose grown by it, as the wind passes do. Called when it changes.
    virtual void SetWindReach(const org::IHostExecutionData* hostData, std::uint32_t instanceSlot, float reach) const = 0;

    // Every live skeleton instance with wind simulation groups, in the host's instance order.
    virtual void ForEachWindSkeleton(const org::IHostExecutionData* hostData,
        const std::function<void(const WindSkeletonInstance&)>& visit) const = 0;
    // Every active skinned placement whose record is current (generation matches, index in range): its skinning type slot, the
    // sphere (centre, radius) that holds its bind pose in the skeleton's space, and the largest scale from there to the object's.
    virtual void ForEachActivePlacement(const org::IHostExecutionData* hostData,
        const std::function<void(std::uint32_t skinningTypeSlot, const DirectX::XMFLOAT4& bindSphere, float scale)>& visit) const = 0;
    // A skeleton from ForEachWindSkeleton (WindSkeletonInstance::skeleton.get()). False when it cannot be described.
    virtual bool DescribeSkeleton(const void* skeleton, WindSkeletonDescription& out) const = 0;

    // Publishes a visibility telemetry readback. Any thread.
    virtual void PublishVisibilityTelemetry(const WindVisibilityTelemetry& telemetry) const = 0;
};

} // namespace br::wind
