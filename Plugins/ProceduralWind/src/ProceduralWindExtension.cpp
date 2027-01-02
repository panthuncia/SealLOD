#include "ProceduralWind/ProceduralWindExtension.h"

#include "WindStructuredBuffer.h"

#include "Interfaces/IDynamicDeclaredResources.h"
#include "Render/MemoryIntrospectionAPI.h"
#include "Render/PassBuilders.h"
#include "Render/PassExecutionContext.h"
#include "Render/RenderGraph/RenderGraph.h"
#include "RenderPasses/Base/RenderPass.h"
#include "RenderPasses/Base/TypedRenderGraphPass.h"
#include "Resources/Buffers/Buffer.h"
#include "Resources/GloballyIndexedResource.h"

#include <ORGModuleServices/Modules/ModuleHost.h>
#include <ORGModuleServices/Modules/ModulePipelineService.h>
#include <ORGModuleServices/Modules/ModuleRootAbi.h>
#include <ORGModuleServices/Modules/PassRevision.h>
#include <ORGModuleServices/Modules/ReadbackService.h>
#include <ORGModuleServices/Modules/RecordHelpers.h>
#include <ORGModuleServices/Modules/SettingsService.h>
#include <ORGModuleServices/Modules/ShaderInterfaceService.h>
#include <ORGModuleServices/PathText.h>

#include <BasicTelemetry/Tracy.h>
#include <spdlog/fmt/fmt.h>
#include <spdlog/spdlog.h>
#include <tracy/Tracy.hpp>

#include <DirectXMath.h>

#include <algorithm>
#include <unordered_set>
#include <array>
#include <bit>
#include <cctype>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace br::wind {

// What wind's passes take from the host, shared by every pass of the extension instance. The services are the host's, null
// for one it does not offer.
struct ProceduralWindExtension::PassHost {
    org::modules::IModulePipelineService* pipelines = nullptr;
    org::modules::IShaderInterfaceService* interfaces = nullptr;
    org::modules::ISettingsService* settings = nullptr;
    org::modules::IReadbackService* readback = nullptr;
    std::shared_ptr<const IWindSceneSource> scene;
};

namespace {

constexpr std::uint32_t kThreadsPerGroup = 64u;
constexpr std::uint32_t kMaximumWindLodVariants = 16u;
constexpr std::uint32_t kLatePhaseBit = 0x80000000u;
constexpr std::uint32_t kDepthDescriptorMask = 0x7fffffffu;
constexpr std::uint32_t kWindBoneFlagTrunk = 1u << 0u;

// The staged shaders, under the "WindShaders/" root (ProceduralWindExtensionDesc::shaderDirectory).
constexpr const wchar_t* kWindShaderPath = L"WindShaders/ProceduralWind.hlsl";
constexpr const wchar_t* kWindDebugShaderPath = L"WindShaders/ProceduralWindDebug.hlsl";

// The symbolic anchors and epoch wind places its passes against; the host binds them (ModuleBindings).
constexpr const char* kAnchorBeforeCulling = "vis.before-culling";                           // the opaque view's first culling pass
constexpr const char* kAnchorAfterEarlyDepthDownsample = "vis.after-early-depth-downsample"; // the early linear depth pyramid is built
constexpr const char* kAnchorBeforeLateCulling = "vis.before-late-culling";                  // the opaque view's second culling pass
constexpr const char* kAnchorBeforeShadowCulling = "vis.before-shadow-culling";              // the shadow views' first culling pass
constexpr const char* kAnchorAfterTonemap = "post.after-tonemap";
constexpr const char* kEpochOverlay = "overlay";

// One warning per key for the life of the process: a missing service or interface is reported once, not every rebuild.
void WarnOnce(const std::string& key, const std::string& message)
{
    static std::mutex mutex;
    static std::set<std::string> warned;
    std::scoped_lock lock(mutex);
    if (warned.insert(key).second) spdlog::warn("ProceduralWind: {}", message);
}

std::filesystem::path WindTelemetryPath()
{
	if (const char* benchmarkOutput = std::getenv("SARP_SCENE_OUT"); benchmarkOutput && *benchmarkOutput)
		return std::filesystem::path(benchmarkOutput).concat(".wind.log");
	return {};
}

void EmitWindTelemetry(const std::string& line)
{
	spdlog::info("{}", line);
	const auto path = WindTelemetryPath();
	if (path.empty()) return;
	// Kept open: opening the file for each line (through MO2's virtual file system) was about 0.5 ms a line.
	static std::mutex mutex;
	static std::ofstream output;
	static std::filesystem::path openPath;
	const std::scoped_lock lock(mutex);
	if (openPath != path) {
		output.close();
		output.clear();
		output.open(path, std::ios::app);
		openPath = path;
	}
	if (output) output << line << '\n' << std::flush;
}

struct WindBoneGPU {
    std::uint32_t skinningSlot = 0u;
    std::uint32_t jointIndex = 0u;
    std::uint32_t parentEntry = kInvalidSimulationGroup;
    std::uint32_t simulationGroup = kInvalidSimulationGroup;
    std::uint32_t phaseSeed = 0u;
    std::uint32_t flags = 0u;
    float influence = 0.0f;
    float meanBend = 0.0f;
    float parallelAmplitude = 0.0f;
    float perpendicularRatio = 0.0f;
    float torsionRatio = 0.0f;
    float frequencyScale = 1.0f;
    float maximumAngle = 0.0f;
    float gustAttenuation = 0.0f;
    std::array<float, 2> pad0{};
    std::array<float, 3> frequencies{};
    float pad1 = 0.0f;
    std::array<float, 3> weights{};
    float pad2 = 0.0f;
    std::array<float, 3> branchAxis{ 0.0f, 0.0f, 1.0f };
    float pad3 = 0.0f;
    std::array<float, 3> branchTangent{ 1.0f, 0.0f, 0.0f };
    float pad4 = 0.0f;
    DirectX::XMFLOAT4X4 bindGlobal{};
    DirectX::XMFLOAT4X4 inverseBind{};
};

struct WindTypeGPU {
    std::uint32_t firstBone = 0u;
    std::uint32_t boneCount = 0u;
    std::uint32_t sourceSkinningSlot = 0u;
    std::uint32_t bucketBase = 0u;
    std::uint32_t bucketCapacity = 0u;
    std::uint32_t diagnosticsDescriptor = 0u;
    std::uint32_t activeEntriesDescriptor = 0u;
    std::uint32_t recordCount = 0u;
    std::uint32_t deferredEntriesDescriptor = 0u;
    std::uint32_t processedTypeCountsDescriptor = 0u;
	std::uint32_t remapDescriptor = 0u;
	std::uint32_t remapOffset = 0u;
	std::uint32_t sourceBoneCount = 0u;
	std::uint32_t lodLevel = 0u;
	std::uint32_t baseTypeLookupDescriptor = 0u;
	std::uint32_t baseTypeLookupCount = 0u;
	std::uint32_t variantCount = 0u;
	float normalizedQuality = 0.0f;
	float collapseError = 0.0f;
	float qualityBias = 1.0f;
	float displacementBound = 0.0f; // WindSceneFrame::displacementBounds
};

// The farthest SimulateWindInstancesCS can move a point that lies in `sphere` (centre, radius; object units) in the bind pose, at
// this forcing before a bone's own influence. A bone rotates what hangs on it about its pivot, after the bones below it have moved it,
// so each turn adds at most its angle times the distance to its pivot. That distance grows by what the point has moved so far, and is
// never more than the way along the joints. Quadratic in the depth of the skeleton: call it on a change only.
float WindPoseReach(std::span<const WindTypeGPU> types, std::span<const WindBoneGPU> bones, const DirectX::XMFLOAT4& sphere, float strength,
    float gustStrength)
{
    if (strength <= 0.0f) return 0.0f;
    const auto length = [](float x, float y, float z) { return std::sqrt(x * x + y * y + z * z); };
    float reach = 0.0f;
    for (const auto& type : types) {
        const auto variant = bones.subspan(type.firstBone, type.boneCount);
        std::vector<float> angles(variant.size()), toSphere(variant.size());
        for (std::size_t i = 0; i < variant.size(); ++i) {
            const auto& bone = variant[i];
            const auto& pivot = bone.bindGlobal;
            toSphere[i] = length(sphere.x - pivot._41, sphere.y - pivot._42, sphere.z - pivot._43) + sphere.w;
            if (bone.simulationGroup == kInvalidSimulationGroup || bone.maximumAngle <= 0.0f || bone.influence <= 0.0f) continue;
            const float forcing = bone.influence * strength * (1.0f + gustStrength * (1.0f - bone.gustAttenuation));
            const float harmonics = std::abs(bone.weights[0]) + std::abs(bone.weights[1]) + std::abs(bone.weights[2]);
            const float swing = bone.parallelAmplitude * harmonics;
            const float bend = std::hypot(1.25f * (std::abs(bone.meanBend) + swing), swing * bone.perpendicularRatio); // 1.25: the lee side's
            angles[i] = (std::min)(bend * forcing, bone.maximumAngle) + (std::min)(swing * bone.torsionRatio * forcing, bone.maximumAngle);
        }
        for (std::size_t joint = 0; joint < variant.size(); ++joint) {
            float moved = 0.0f, along = toSphere[joint];
            for (std::size_t bone = joint, depth = 0; depth < 128u; ++depth) { // the shader's limit
                moved += angles[bone] * (std::min)(along, toSphere[bone] + moved);
                const auto parentEntry = variant[bone].parentEntry;
                if (parentEntry == kInvalidSimulationGroup) break;
                const std::size_t parent = parentEntry - type.firstBone;
                along += length(variant[bone].bindGlobal._41 - variant[parent].bindGlobal._41, variant[bone].bindGlobal._42 - variant[parent].bindGlobal._42,
                    variant[bone].bindGlobal._43 - variant[parent].bindGlobal._43);
                bone = parent;
            }
            reach = (std::max)(reach, moved);
        }
    }
    return reach;
}

struct WindActiveInstanceGPU {
    std::uint32_t instanceTransformIndex = 0u;
    std::uint32_t stableSceneId = 0u;
    std::uint32_t transformOffsetMatrices = 0u;
    std::uint32_t placementIndex = 0u;
	float screenFraction = 0.0f;
	std::uint32_t priorityKey = 0u;
	float windWeight = 1.0f;
	std::uint32_t phaseSeed = 0u;
};

struct DynamicWindVisibleSkeletonGPU {
	std::uint32_t instanceTransformIndex = 0u;
	std::uint32_t transientSkinningSlot = 0xFFFFFFFFu;
	std::uint32_t stableSceneId = 0u;
	std::uint32_t typeId = 0u;
	std::uint32_t skeletonLod = 0u;
	std::uint32_t priorityKey = 0u;
};

struct WindIndirectCommand {
    std::uint32_t typeId = 0u;
    std::uint32_t pad0 = 0u;
    std::uint32_t pad1 = 0u;
    std::array<std::uint32_t, 3> dispatch{}; // D3D12_DISPATCH_ARGUMENTS: thread groups x, y, z
};

struct WindAllocationRecordGPU {
	std::uint32_t previousAcceptedCount = 0u;
	std::uint32_t acceptedCount = 0u;
	std::uint32_t typeMatrixBase = 0u;
	std::uint32_t baseTypeId = 0u;
};

struct WindTransientConstants {
    std::uint32_t types, bones, activeInstances, typeCounters;
    std::uint32_t counters, placements, indirectCommands, skinningInfo;
    std::uint32_t forwardSkin, inverseSkin, inverseBind, placementCount;
    // frameState: the DynamicWindFrameGPU's descriptor; the shaders read the palette half and the clock from it.
    std::uint32_t typeCount, frameState, inverseBase, matrixCapacity;
    std::uint32_t cameraIndex, phaseAndDepthDescriptor, fieldSlice0, fieldSlice1;
    std::uint32_t fieldDimensions;
    float fieldCellSize, fieldOriginX, fieldOriginY;
    float fieldInterpolation, elapsedSeconds, windX, windY;
    float strength, gustStrength;
	std::array<float, 6> qualityCurveScreen;
	std::array<float, 6> qualityCurveValue;
	float staticCutoff;
	float lodHysteresis;
	std::int32_t forcedLod;
	float capacityTarget;
	float lateReserve;
	std::uint32_t allocationRecords;
	bool operator==(const WindTransientConstants&) const = default;
};

static_assert(sizeof(WindBoneGPU) == 256u);
static_assert(sizeof(WindTypeGPU) == 84u);
static_assert(sizeof(WindActiveInstanceGPU) == 32u);
static_assert(sizeof(WindIndirectCommand) == 24u);

// The packed size of each slice of the runtime's resident field pair (UpdateFieldPair), at least one element.
std::array<std::uint32_t, 2> ResidentFieldSliceCapacities(const ProceduralWindRuntime& runtime)
{
    const auto pair = runtime.SnapshotResidentPair();
    std::array<std::uint32_t, 2> capacities{ 1u, 1u };
    if (!pair.valid) return capacities;
    for (std::size_t slice = 0; slice < 2u; ++slice)
        capacities[slice] = (std::max)(1u, static_cast<std::uint32_t>((pair.rgba16f[slice].size() + 1u) / 2u));
    return capacities;
}

} // namespace

// A skeleton's wind types, bones and remaps (relative to the block), built once per skeleton and profile revision.
struct WindTypeBlock {
    std::vector<WindTypeGPU> types;          // firstBone / remapOffset relative to the block
    std::vector<WindBoneGPU> bones;          // parentEntry relative to the block
    std::vector<std::uint32_t> remaps;
    std::string layoutSummary;
};

// The type blocks of the scene's wind skeletons, shared by every graph's wind passes (ProceduralWindRuntime::GraphCache). A new graph's first
// Update finds the blocks the running graph built and only concatenates them (building them was about 3 ms of Visibility's first
// frame after an attach). An entry whose skeleton is gone is built again: a new skeleton can take its address.
struct WindTypeBlockCache {
    struct Entry {
        std::weak_ptr<const void> skeleton;
        std::shared_ptr<const WindTypeBlock> block;
    };
    std::mutex mutex;
    std::uint64_t profileRevision = ~0ull;
    std::unordered_map<const void*, Entry> blocks;
    // What the wind telemetry last logged, for all graphs: a new graph with the same layout logs nothing. Each graph logged its
    // layout (several KB through spdlog and an appended file) at its first Update, most of the 3 ms that pass took at an attach.
    std::string loggedLayoutSummary;
    std::uint32_t loggedRegisteredTypes = ~0u;
    std::uint32_t loggedPlacementCount = ~0u;
    // The capacities the running graph's wind buffers grew to (WindSharedResources::ForEachSizedBuffer order). A new graph makes
    // its buffers at these sizes on the build thread (SeedDeclarations), so its first Update does not grow them on the render thread
    // (about 1.5 ms of that Update), and a staged recording binds the backings its first run uses.
    std::vector<std::uint32_t> capacities;
    // The wind's clock and when the telemetry is read next. The shaders take the wind's phases from the clock, so it goes on when a
    // new graph takes over. Only the running graph's Update touches them.
    float elapsedSeconds = 0.0f;
    float nextTelemetrySeconds = 2.0f;
};

std::shared_ptr<WindTypeBlockCache> ProceduralWindRuntime::GraphCache()
{
    std::scoped_lock lock(m_mutex);
    if (!m_graphCache) m_graphCache = std::make_shared<WindTypeBlockCache>();
    return m_graphCache;
}

namespace {

struct WindSharedResources {
    std::shared_ptr<org::GloballyIndexedResource> inverseBindResource;
    // What the passes' declarations depend on (Declared): whether the inverse-bind table and the placement buffers are
    // known. A pass declares again when this changes from what it declared with.
    struct DeclaredState {
        bool inverseBind = false, placements = false, activePlacements = false;
        bool operator==(const DeclaredState&) const = default;
    };
    DeclaredState Declared() const {
        return {inverseBindResource != nullptr, skinnedPlacements != nullptr, activeSkinnedPlacements != nullptr};
    }
    // What a declaration depends on that got a view of these placement buffers, or none yet: then it is made again once there is one.
    DeclaredState Declared(bool placementsView, bool activePlacementsView) const {
        auto declared = Declared();
        declared.placements = declared.placements && placementsView;
        declared.activePlacements = declared.activePlacements && activePlacementsView;
        return declared;
    }
    // Inside a frame-graph build, at the passes' first declaration: what the first frame's Updates will find (the
    // inverse-bind table from the registry, the placement buffers from the frame the build started after,
    // IWindSceneSource::ReadBuildScene), so the new graph's first frame does not declare the passes again. Once per graph.
    void SeedDeclarations(const org::ResourceRegistryView* registry)
    {
        if (seeded || !scene || !scene->HasBuildFrame()) return;
        seeded = true;
        if (registry)
            inverseBindResource = registry->RequestSharedAs<org::GloballyIndexedResource>(kWindInInverseBindMatrices);
        // As UpdateTypes finds them.
        WindSceneFrame frame;
        if (!scene->ReadBuildScene(frame)) return;
        skinnedPlacements = frame.skinnedPlacements;
        activeSkinnedPlacements = frame.activeSkinnedPlacements;
        {
            std::vector<std::uint32_t> capacities;
            {
                std::scoped_lock lock(typeBlocks->mutex);
                capacities = typeBlocks->capacities;
            }
            size_t index = 0;
            ForEachSizedBuffer([&](auto& buffer) {
                if (index < capacities.size() && capacities[index] > buffer->Capacity()) buffer->Resize(capacities[index]);
                ++index;
            });
        }
        // The membership table follows the resident transforms whether or not any wind type is registered: sized here as the
        // first UpdateTypes would, so a recording of the new graph made ahead (staged, M6 step 9) still binds its backing.
        visibleSkeletonMembership->EnsureSize((std::max)(1u, frame.placementRecordCount));
    }
    bool seeded = false;
    // The buffers UpdateTypes grows to the scene's wind types and placements.
    template <class F>
    void ForEachSizedBuffer(F&& f)
    {
        f(boneEntries); f(boneRemaps); f(baseTypeLookup); f(windTypes); f(activeInstances); f(typeCounters);
        f(processedTypeCounts); f(deferredEntries); f(indirectCommands); f(allocationRecords); f(visibleSkeletons);
    }
    WindSharedResources(std::shared_ptr<ProceduralWindRuntime> runtimeIn, std::shared_ptr<const ProceduralWindExtension::PassHost> hostIn)
        : WindSharedResources(runtimeIn, std::move(hostIn), ResidentFieldSliceCapacities(*runtimeIn)) {
        typeBlocks = runtime->GraphCache();
    }
    // The field slices are made at the resident pair's size: the first UpdateFieldPair of a new graph then fills them in place,
    // so a recording of the graph made ahead (staged, M6 step 9) still binds their backings at its first run.
    WindSharedResources(std::shared_ptr<ProceduralWindRuntime> runtimeIn, std::shared_ptr<const ProceduralWindExtension::PassHost> hostIn,
        std::array<std::uint32_t, 2> fieldSliceCapacities)
        : runtime(std::move(runtimeIn))
		, host(std::move(hostIn))
		, scene(host->scene)
		, settingsService(host->settings)
		, readbackService(host->readback)
        , fieldSlices{ WindStructuredBuffer<std::uint32_t>::CreateShared(fieldSliceCapacities[0], "ProceduralWind.FieldSlice0"),
                       WindStructuredBuffer<std::uint32_t>::CreateShared(fieldSliceCapacities[1], "ProceduralWind.FieldSlice1") }
		, frameState(WindStructuredBuffer<DynamicWindFrameGPU>::CreateShared(1u, "ProceduralWind.FrameState"))
        , boneEntries(WindStructuredBuffer<WindBoneGPU>::CreateShared(1u, "ProceduralWind.BoneEntries"))
		, boneRemaps(WindStructuredBuffer<std::uint32_t>::CreateShared(1u, "ProceduralWind.BoneRemaps"))
		, baseTypeLookup(WindStructuredBuffer<std::uint32_t>::CreateShared(1u, "ProceduralWind.BaseTypeBySkeletonSlot"))
        , windTypes(WindStructuredBuffer<WindTypeGPU>::CreateShared(1u, "ProceduralWind.Types"))
        , activeInstances(WindStructuredBuffer<WindActiveInstanceGPU>::CreateShared(1u, "ProceduralWind.ActiveInstances", true))
        , typeCounters(WindStructuredBuffer<std::uint32_t>::CreateShared(1u, "ProceduralWind.TypeCounters", true))
        , processedTypeCounts(WindStructuredBuffer<std::uint32_t>::CreateShared(1u, "ProceduralWind.ProcessedTypeCounts", true))
        , deferredEntries(WindStructuredBuffer<std::uint32_t>::CreateShared(1u, "ProceduralWind.DeferredEntries", true))
        , allocationCounters(WindStructuredBuffer<std::uint32_t>::CreateShared(15u, "ProceduralWind.AllocationCounters", true))
		, diagnostics(WindStructuredBuffer<std::uint32_t>::CreateShared(112u, "ProceduralWind.Diagnostics", true))
		, indirectCommands(WindStructuredBuffer<WindIndirectCommand>::CreateShared(1u, "ProceduralWind.IndirectCommands", true))
		, allocationRecords(WindStructuredBuffer<WindAllocationRecordGPU>::CreateShared(1u, "ProceduralWind.AllocationRecords", true))
		, visibleSkeletons(WindStructuredBuffer<DynamicWindVisibleSkeletonGPU>::CreateShared(1u, "ProceduralWind.VisibleSkeletons", true))
		, visibleSkeletonCounter(WindStructuredBuffer<std::uint32_t>::CreateShared(1u, "ProceduralWind.VisibleSkeletonCounter", true))
		, visibleSkeletonMembership(WindStructuredBuffer<std::uint32_t>::CreateShared(1u, "ProceduralWind.VisibleSkeletonMembership", true))
    {
		const auto tagResource = [](const auto& resource) {
			org::memory::SetResourceUsageHint(*resource, "Procedural wind");
		};
		tagResource(fieldSlices[0]);
		tagResource(fieldSlices[1]);
		tagResource(frameState);
		tagResource(boneEntries);
		tagResource(boneRemaps);
		tagResource(baseTypeLookup);
		tagResource(windTypes);
		tagResource(activeInstances);
		tagResource(typeCounters);
		tagResource(processedTypeCounts);
		tagResource(deferredEntries);
		tagResource(allocationCounters);
		tagResource(diagnostics);
		tagResource(indirectCommands);
		tagResource(allocationRecords);
		tagResource(visibleSkeletons);
		tagResource(visibleSkeletonCounter);
		tagResource(visibleSkeletonMembership);
		static std::once_flag resetTelemetry;
		std::call_once(resetTelemetry, [] {
			const auto path = WindTelemetryPath();
			if (!path.empty()) std::ofstream(path, std::ios::trunc);
		});
	}

    // The transient palette's capacity in matrices: the host setting, clamped.
    std::uint32_t TransientBoneCapacity() const
    {
        const std::int64_t requested = settingsService ? settingsService->GetInt(kWindTransientBoneCapacitySetting, 0) : 0;
        return static_cast<std::uint32_t>(std::clamp<std::int64_t>(requested, 1024, 1048576));
    }

    void RequestTelemetryReadback()
    {
        if (!readbackService || registeredTypeCount == 0u || residentPlacementCount == 0u || typeBlocks->elapsedSeconds < typeBlocks->nextTelemetrySeconds) return;
        typeBlocks->nextTelemetrySeconds = typeBlocks->elapsedSeconds + 2.0f;
        readbackService->RequestAfterGraph(allocationCounters.get(), {},
            [telemetrySink = scene](org::modules::ReadbackResult&& result) {
                if (result.data.size() < 15u * sizeof(std::uint32_t)) return;
                std::array<std::uint32_t, 15> c{};
                std::memcpy(c.data(), result.data.data(), (std::min)(result.data.size(), sizeof(c)));
				if (telemetrySink) telemetrySink->PublishVisibilityTelemetry(WindVisibilityTelemetry{
					.phase1Accepted = c[9],
					.phase2Accepted = c[13],
					.deferred = c[10],
					.capacityRejects = c[2],
					.bucketOverflow = c[3],
					.deferredOverflow = c[14],
				});
				EmitWindTelemetry(fmt::format(
					"ProceduralWind GPU telemetry: allocatedBones={} commands={} capacityRejects={} bucketOverflow={} allocatedAssemblies={} livePlacements={} stalePlacements={} frustumRejected={} distanceRejected={} visibleBucketed={} deferred={} deferredWritten={} lateOccluded={} lateAccepted={} deferredOverflow={}.",
					c[0], c[1], c[2], c[3], c[4], c[5], c[6], c[7], c[8], c[9], c[10], c[11], c[12], c[13], c[14]));
            });
        const float currentScale = displacementScale;
        const float currentStrength = state.strength;
        readbackService->RequestAfterGraph(diagnostics.get(), {},
            [currentScale, currentStrength](org::modules::ReadbackResult&& result) {
				if (result.data.size() < 112u * sizeof(std::uint32_t)) return;
				std::array<std::uint32_t, 112> d{};
                std::memcpy(d.data(), result.data.data(), (std::min)(result.data.size(), sizeof(d)));
                const auto asFloat = [&d](std::size_t index) {
                    float value = 0.0f;
                    std::memcpy(&value, &d[index], sizeof(value));
                    return value;
                };
				EmitWindTelemetry(fmt::format(
                    "ProceduralWind simulation telemetry: settingScale={:.3f} runtimeStrength={:.3f} effectiveScale={:.3f} "
                    "windGroupBones={} movedBones={} matrixWrites={} finiteWrites={} nonFiniteWrites={} "
                    "maxForcing={:.6f} maxBendRadians={:.6f} maxTorsionRadians={:.6f} "
                    "maxJointDisplacementOS={:.6f} maxSkinMatrixDelta={:.6f} maxBindIdentityError={:.6f} "
                    "maxBindOriginMappingError={:.6f}.",
                    currentScale, currentStrength, currentScale * currentStrength,
                    d[14], d[15], d[21], d[12], d[13],
					asFloat(16), asFloat(17), asFloat(18), asFloat(19), asFloat(20), asFloat(22), asFloat(23)));
				std::ostringstream desired, actual, simulated, animatedInstances;
				for (std::size_t lod = 0; lod < 16u; ++lod) {
					if (lod != 0u) { desired << ','; actual << ','; simulated << ','; animatedInstances << ','; }
					desired << d[40u + lod]; actual << d[24u + lod]; simulated << d[72u + lod];
					animatedInstances << d[96u + lod];
				}
				EmitWindTelemetry(fmt::format(
					"ProceduralWind skeleton LOD telemetry: desired=[{},static={}] actual=[{}] simulatedWrites=[{}] animatedInstances=[{}] "
					"transitions={} staticFallbacks={} duplicateAllocations={} duplicateStableId={} duplicateLods={}->{} "
					"duplicateTransform={} missingVariant={} invalidSourceJoint={} invalidParent={} invalidPaletteWrites={} "
					"maxDriverDepth={} maxPaletteOffset={} transformBase={} matrixCapacity={} sampledPaletteIndex={} "
					"sampledInstanceOffset={} sampledType={}.",
					desired.str(), d[56], actual.str(), simulated.str(), animatedInstances.str(), d[57], d[58], d[59], d[60],
					d[61] & 0xffffu, d[61] >> 16u, d[62], d[63], d[64], d[65], d[67], d[88], d[89],
					d[66], d[68], d[69], d[70], d[71]));
				EmitWindTelemetry(fmt::format(
					"ProceduralWind radius telemetry: fullStrengthPlacements={} fadingPlacements={}.",
					d[90], d[91]));
            });
    }

    void UpdateFieldPair()
    {
        // Every frame asks; the field changes rarely. Copying the pair to compare its revision was about 50 us of each frame.
        if (fieldReady && runtime->ResidentPairRevision() == fieldRevision) return;
        const auto pair = runtime->SnapshotResidentPair();
        if (!pair.valid) {
            // The world has no field: the shaders take the prevailing wind.
            fieldReady = false;
            residentPair = {};
            return;
        }
        if (pair.revision == fieldRevision && fieldReady) return;
        bool ready = true;
        for (std::size_t slice = 0; slice < 2u; ++slice) {
            std::vector<std::uint32_t> packed((pair.rgba16f[slice].size() + 1u) / 2u, 0u);
            for (std::size_t i = 0; i < pair.rgba16f[slice].size(); ++i)
                packed[i / 2u] |= static_cast<std::uint32_t>(pair.rgba16f[slice][i]) << ((i & 1u) * 16u);
            fieldSlices[slice]->ReplaceData(std::move(packed));
            ready = ready && fieldSlices[slice]->ResidentCapacity() >= (pair.rgba16f[slice].size() + 1u) / 2u;
        }
        fieldRevision = pair.revision;
        fieldReady = ready;
        residentPair = ready ? pair : ResidentWindPair{};
        TracyPlot("ProceduralWind.ResidentDirectionLower", static_cast<std::int64_t>(pair.bracket.lower));
        TracyPlot("ProceduralWind.ResidentDirectionUpper", static_cast<std::int64_t>(pair.bracket.upper));
    }

	void AdvanceAndPublishFrame(float deltaTime, const WindFrameSettings& settings)
	{
		const float previousElapsedSeconds = typeBlocks->elapsedSeconds;
		typeBlocks->elapsedSeconds += (std::max)(0.0f, deltaTime);
		state = runtime->SnapshotWindState();
		displacementScale = std::clamp(
			settings.displacementScale,
			0.0f,
			100.0f);
		const auto& resident = residentPair;
		DynamicWindFrameGPU frame{};
		frame.fieldSlice0 = fieldSlices[0]->GetSRVInfo(0).slot.index;
		frame.fieldSlice1 = fieldSlices[1]->GetSRVInfo(0).slot.index;
		frame.fieldDimensions =
			(resident.metadata.width & 0xffffu) |
			((resident.metadata.height & 0xffffu) << 16u);
		frame.fieldValid = fieldReady && resident.valid ? 1u : 0u;
		frame.fieldCellSize = resident.metadata.cellSize;
		frame.fieldOriginX = resident.metadata.origin.x;
		frame.fieldOriginY = resident.metadata.origin.y;
		frame.fieldInterpolation = resident.bracket.interpolation;
		frame.currentTime = typeBlocks->elapsedSeconds;
		frame.previousTime = previousElapsedSeconds;
		frame.deltaTime = (std::max)(0.0f, deltaTime);
		frame.strength = state.strength;
		frame.windX = state.directionToWS.x;
		frame.windY = state.directionToWS.y;
		frame.gustStrength = state.gustStrength;
		frame.treeDisplacementScale = displacementScale;
		frame.transformBaseMatrices = transientRegion.transformBaseMatrices;
		frame.previousTransformBaseMatrices = transientRegion.previousTransformBaseMatrices;
		frameState->ReplaceData({ frame });
	}

    // Layout of one wind base skeleton: every LOD variant's type row and bone
    // entries with block-relative offsets and no instance slot. Blocks depend only
    // on the skeleton and the profile revision, so streaming instances in and out
    // concatenates cached blocks instead of re-deriving every bone.
    std::shared_ptr<const WindTypeBlock> BuildTypeBlock(const WindSkeletonDescription& typeSkeleton) const
    {
        auto block = std::make_shared<WindTypeBlock>();
        const auto& authoredWind = typeSkeleton.authored;
        const auto profile = runtime->ResolveProfile(typeSkeleton.profileIdentity);
        const auto& lodVariants = typeSkeleton.lodVariants;
        const std::uint32_t sourceBoneCount = typeSkeleton.boneCount;
        const std::uint32_t availableVariants = lodVariants.empty() ? 1u : (std::min)(kMaximumWindLodVariants, static_cast<std::uint32_t>(lodVariants.size()));
        const auto baseGroups = typeSkeleton.windSimulationGroupIndices;
        const auto baseParents = typeSkeleton.parentIndices;
        const auto baseInvariants = std::span<const WindBoneInvariant>(typeSkeleton.windBoneInvariants);
        const auto baseBindGlobals = typeSkeleton.bindGlobalMatrices;
        const auto baseInverseBinds = typeSkeleton.inverseBindMatrices;
        const auto boneNames = typeSkeleton.boneNames;
        // Phase seeds depend on (profile identity, chain-origin bone name) only.
        std::vector<std::uint32_t> phaseSeedByJoint(sourceBoneCount, 0u);
        for (std::uint32_t sourceJoint = 0u; sourceJoint < sourceBoneCount; ++sourceJoint) {
            std::uint32_t phaseJoint = sourceJoint;
            if (authoredWind.enabled && sourceJoint < authoredWind.bones.size()) {
                const std::uint32_t chainOrigin = authoredWind.bones[sourceJoint].chainOriginBoneIndex;
                if (chainOrigin != 0xFFFFFFFFu && chainOrigin < sourceBoneCount) phaseJoint = chainOrigin;
            }
            // Type slots are runtime registration details and must not affect
            // animation. A NIF may expose a different local skin palette per mesh;
            // profile + chain-origin name keeps matching drivers phase-aligned
            // across those palettes while remaining deterministic across runs.
            std::uint32_t stablePhase = 2166136261u;
            const auto hashPhaseText = [&stablePhase](std::string_view text) {
                for (const unsigned char ch : text) {
                    stablePhase ^= static_cast<std::uint32_t>(std::tolower(ch));
                    stablePhase *= 16777619u;
                }
            };
            hashPhaseText(typeSkeleton.profileIdentity);
            if (phaseJoint < boneNames.size()) hashPhaseText(boneNames[phaseJoint]);
            else stablePhase ^= phaseJoint * 2891336453u + 277803737u;
            phaseSeedByJoint[sourceJoint] = stablePhase;
        }
        std::ostringstream layoutSummary;
        layoutSummary << " source=" << sourceBoneCount << " lods=[";
        for (std::uint32_t lod = 0u; lod < availableVariants; ++lod) {
            const WindSkeletonLodVariant* variant = lodVariants.empty() ? nullptr : &lodVariants[lod];
            const std::uint32_t boneCount = variant ? static_cast<std::uint32_t>(variant->lodToBaseBone.size()) : sourceBoneCount;
            if (lod != 0u) layoutSummary << ',';
            layoutSummary << boneCount;
            if (variant) layoutSummary << "@q" << fmt::format("{:.3f}", variant->normalizedQuality)
                << "/e" << fmt::format("{:.3f}", variant->collapseError);
            if (variant) {
                std::uint32_t invalidRemaps = 0u;
                std::uint32_t invalidParents = 0u;
                for (const auto mapped : variant->baseToLodBone) invalidRemaps += mapped >= boneCount ? 1u : 0u;
                for (std::uint32_t compact = 0u; compact < variant->parentIndices.size(); ++compact) {
                    const auto parent = variant->parentIndices[compact];
                    invalidParents += parent >= 0 && static_cast<std::uint32_t>(parent) >= compact ? 1u : 0u;
                }
                const bool aligned = variant->level == lod && variant->baseToLodBone.size() == sourceBoneCount &&
                    variant->parentIndices.size() == boneCount && variant->inverseBindMatrices.size() == boneCount &&
                    variant->bindGlobalMatrices.size() == boneCount && variant->windSimulationGroupIndices.size() == boneCount;
                if (!aligned || invalidRemaps != 0u || invalidParents != 0u) {
                    spdlog::error(
                        "ProceduralWind invalid skeleton LOD: lod={} sourceBones={} compactBones={} aligned={} invalidRemaps={} invalidParents={}.",
                        lod, sourceBoneCount, boneCount, aligned, invalidRemaps, invalidParents);
                }
            }
            WindTypeGPU type{};
            type.firstBone = static_cast<std::uint32_t>(block->bones.size());
            type.boneCount = boneCount;
            type.remapOffset = static_cast<std::uint32_t>(block->remaps.size());
            type.sourceBoneCount = sourceBoneCount;
            type.lodLevel = lod;
            type.variantCount = availableVariants;
            type.normalizedQuality = variant ? variant->normalizedQuality : 1.0f;
            type.collapseError = variant ? variant->collapseError : 0.0f;
            type.qualityBias = authoredWind.skeletonLodQualityBias;
            if (variant) block->remaps.insert(block->remaps.end(), variant->baseToLodBone.begin(), variant->baseToLodBone.end());
            else for (std::uint32_t bone = 0; bone < sourceBoneCount; ++bone) block->remaps.push_back(bone);
            const auto groups = variant ? variant->windSimulationGroupIndices : baseGroups;
            const auto parents = variant ? variant->parentIndices : baseParents;
            const auto invariants = variant ? std::span<const WindBoneInvariant>(variant->windBoneInvariants) : baseInvariants;
            for (std::uint32_t joint = 0u; joint < boneCount; ++joint) {
                WindBoneGPU entry{};
                const std::uint32_t sourceJoint = variant ? variant->lodToBaseBone[joint] : joint;
                entry.jointIndex = sourceJoint;
                entry.phaseSeed = sourceJoint < phaseSeedByJoint.size() ? phaseSeedByJoint[sourceJoint] : 0u;
                entry.simulationGroup = joint < groups.size() ? groups[joint] : kInvalidSimulationGroup;
                if (joint < parents.size() && parents[joint] >= 0)
                    entry.parentEntry = type.firstBone + static_cast<std::uint32_t>(parents[joint]);
                std::uint32_t profileGroup = entry.simulationGroup;
                if (entry.simulationGroup < authoredWind.groups.size() && authoredWind.groups[entry.simulationGroup].profileGroupId != 0xFFFFFFFFu)
                    profileGroup = authoredWind.groups[entry.simulationGroup].profileGroupId;
                const auto found = std::ranges::find(profile.groups, profileGroup, &WindSimulationGroupProfile::id);
                if (found != profile.groups.end()) {
                    if (found->isTrunk) entry.flags |= kWindBoneFlagTrunk;
                    entry.influence = found->influence;
                    entry.meanBend = found->meanBendRadians;
                    entry.parallelAmplitude = found->parallelAmplitudeRadians;
                    entry.perpendicularRatio = found->perpendicularRatio;
                    entry.torsionRatio = found->torsionRatio;
                    entry.frequencyScale = found->frequencyScale;
                    entry.maximumAngle = found->maximumAngleRadians;
                }
                if (authoredWind.enabled && entry.simulationGroup < authoredWind.groups.size()) {
                    const auto& authoredGroup = authoredWind.groups[entry.simulationGroup];
                    if ((authoredGroup.flags & WindAuthoredMetadata::GroupFlagTrunk) != 0u)
                        entry.flags |= kWindBoneFlagTrunk;
                    entry.influence = authoredGroup.influence;
                    if ((authoredGroup.flags & WindAuthoredMetadata::GroupFlagDualInfluence) != 0u &&
                        sourceJoint < authoredWind.bones.size()) {
                        const auto& bone = authoredWind.bones[sourceJoint];
                        const float denominator = static_cast<float>(bone.chainBoneCount > 1u ? bone.chainBoneCount - 1u : 1u);
                        const float chainT = std::clamp(
                            static_cast<float>(bone.indexInBoneChain) / denominator + authoredGroup.shiftTop,
                            0.0f,
                            1.0f);
                        entry.influence = std::lerp(authoredGroup.minInfluence, authoredGroup.maxInfluence, chainT);
                    }
                }
                entry.gustAttenuation = std::clamp(authoredWind.gustAttenuation, 0.0f, 1.0f);
                entry.frequencies = profile.harmonicFrequenciesHz;
                entry.weights = profile.harmonicWeights;
                if (joint < invariants.size()) {
                    const auto& invariant = invariants[joint];
                    entry.flags |= invariant.flags;
                    entry.branchAxis = invariant.branchAxis;
                    entry.branchTangent = invariant.branchTangent;
                }
                const DirectX::XMMATRIX inverseBind = variant
                    ? DirectX::XMLoadFloat4x4(&variant->inverseBindMatrices[joint])
                    : (joint < baseInverseBinds.size() ? baseInverseBinds[joint] : DirectX::XMMatrixIdentity());
                const DirectX::XMMATRIX bindGlobal = variant
                    ? DirectX::XMLoadFloat4x4(&variant->bindGlobalMatrices[joint])
                    : (joint < baseBindGlobals.size() ? baseBindGlobals[joint] : DirectX::XMMatrixInverse(nullptr, inverseBind));
                // Collapsed drivers are not phase-aligned and rotate around different pivots in
                // the source hierarchy. Summing their count as one angular response produces
                // extreme local rotations (especially in the three-bone tier), so retain a
                // modest compensation while keeping the compact driver stable.
                const float responseScale = std::clamp(
                    variant && joint < variant->windResponseScales.size() ? variant->windResponseScales[joint] : 1.0f,
                    1.0f,
                    2.0f);
                entry.meanBend *= responseScale;
                entry.parallelAmplitude *= responseScale;
                entry.maximumAngle *= responseScale;
                DirectX::XMStoreFloat4x4(&entry.inverseBind, inverseBind);
                DirectX::XMStoreFloat4x4(&entry.bindGlobal, bindGlobal);
                block->bones.push_back(entry);
            }
            block->types.push_back(type);
        }
        layoutSummary << ']';
        block->layoutSummary = layoutSummary.str();
        return block;
    }

    // Asks for room for `count` elements and returns how many there are now. A table grows at once or a few frames later
    // (WindStructuredBuffer::TryResize); until then only what fits may be written, and what is left out stays at rest.
    template <class Buffer>
    std::size_t RoomFor(const Buffer& buffer, std::size_t count)
    {
        (void)buffer->TryEnsureCapacityForIndex((std::max)(count, std::size_t{ 1 }) - 1u);
        const std::size_t room = buffer->Capacity();
        if (room < count) tablesShort = true;
        return room;
    }

    // Whether tables that were too small have grown since (or failed to, and are asked again).
    bool ShortTablesGrew()
    {
        if (!tablesShort) return false;
        bool pending = false;
        ForEachSizedBuffer([&](auto& buffer) { pending = pending || buffer->HasPendingBackingResize(); });
        return !pending;
    }

    // Concatenates cached blocks for the current instance set and uploads the
    // bone/remap/lookup tables. Type rows are kept in lastTypes for bucket
    // assignment, which runs independently whenever placement counts move.
    void RebuildLayout(const org::IHostExecutionData* hostData, std::uint64_t profileRevision)
    {
        BT_ZONE_SCOPE("ProceduralWind::UpdateTypes::Layout");
        std::scoped_lock blockLock(typeBlocks->mutex);
        if (typeBlocks->profileRevision != profileRevision) {
            typeBlocks->blocks.clear();
            typeBlocks->profileRevision = profileRevision;
        }
        std::vector<WindBoneGPU> next;
        std::vector<std::uint32_t> nextRemaps;
        std::vector<WindTypeGPU> types;
        std::string layoutSummary;
        std::uint32_t registeredTypes = 0u;
        // The live instances whose skeletons have wind simulation groups, in the host's instance order.
        std::vector<WindSkeletonInstance> activeInstancesView;
        scene->ForEachWindSkeleton(hostData, [&](const WindSkeletonInstance& instance) {
            if (instance.skeleton) activeInstancesView.push_back(instance);
        });
        std::uint32_t lookupCount = 0u;
        for (const auto& instance : activeInstancesView) {
            lookupCount = (std::max)(lookupCount, instance.instanceSlot + 1u);
        }
        std::vector<std::uint32_t> sourceSlotToBaseType((std::max)(1u, lookupCount), 0xFFFFFFFFu);
        std::unordered_map<const void*, std::uint32_t> firstVariantByBaseSkeleton;
        std::unordered_set<const void*> liveSkeletons;
        const auto findBlock = [&](const WindSkeletonInstance& instance) -> const WindTypeBlock* {
            const void* skeleton = instance.skeleton.get();
            auto& cached = typeBlocks->blocks[skeleton];
            if (!cached.block || cached.skeleton.expired()) {
                WindSkeletonDescription description;
                if (!scene->DescribeSkeleton(skeleton, description)) {
                    typeBlocks->blocks.erase(skeleton);
                    return nullptr;
                }
                cached = { instance.skeleton, BuildTypeBlock(description) };
            }
            return cached.block.get();
        };
        std::size_t wantedTypes = 0u, wantedBones = 0u, wantedRemaps = 0u;
        for (const auto& instance : activeInstancesView) {
            if (liveSkeletons.contains(instance.skeleton.get())) continue;
            const auto* block = findBlock(instance);
            if (!block) continue;
            liveSkeletons.insert(instance.skeleton.get());
            wantedTypes += block->types.size();
            wantedBones += block->bones.size();
            wantedRemaps += block->remaps.size();
        }
        const std::size_t boneRoom = RoomFor(boneEntries, wantedBones);
        const std::size_t remapRoom = RoomFor(boneRemaps, wantedRemaps);
        const std::size_t typeRoom = (std::min)({ RoomFor(windTypes, wantedTypes), RoomFor(typeCounters, wantedTypes),
            RoomFor(processedTypeCounts, wantedTypes), RoomFor(indirectCommands, wantedTypes), RoomFor(allocationRecords, wantedTypes) });
        for (const auto& instance : activeInstancesView) {
            const void* typeSkeleton = instance.skeleton.get();
            if (const auto existing = firstVariantByBaseSkeleton.find(typeSkeleton);
                existing != firstVariantByBaseSkeleton.end()) {
                sourceSlotToBaseType[instance.instanceSlot] = existing->second;
                continue;
            }
            if (!liveSkeletons.contains(typeSkeleton)) continue;
            const auto& block = *typeBlocks->blocks.at(typeSkeleton).block;
            if (types.size() + block.types.size() > typeRoom || next.size() + block.bones.size() > boneRoom ||
                nextRemaps.size() + block.remaps.size() > remapRoom) {
                firstVariantByBaseSkeleton.emplace(typeSkeleton, 0xFFFFFFFFu);
                continue;
            }
            const std::uint32_t firstVariant = static_cast<std::uint32_t>(types.size());
            firstVariantByBaseSkeleton.emplace(typeSkeleton, firstVariant);
            sourceSlotToBaseType[instance.instanceSlot] = firstVariant;
            const std::uint32_t boneBase = static_cast<std::uint32_t>(next.size());
            const std::uint32_t remapBase = static_cast<std::uint32_t>(nextRemaps.size());
            layoutSummary += " slot=" + std::to_string(instance.instanceSlot) + block.layoutSummary;
            for (auto type : block.types) {
                type.firstBone += boneBase;
                type.remapOffset += remapBase;
                type.sourceSkinningSlot = instance.instanceSlot;
                types.push_back(type);
                ++registeredTypes;
            }
            const std::size_t boneStart = next.size();
            next.insert(next.end(), block.bones.begin(), block.bones.end());
            for (std::size_t index = boneStart; index < next.size(); ++index) {
                auto& entry = next[index];
                entry.skinningSlot = instance.instanceSlot;
                if (entry.parentEntry != kInvalidSimulationGroup) entry.parentEntry += boneBase;
            }
            nextRemaps.insert(nextRemaps.end(), block.remaps.begin(), block.remaps.end());
        }
        // Drop blocks for skeletons that are gone. Another graph's (the next one's) may still use one that left this one's scene.
        for (auto it = typeBlocks->blocks.begin(); it != typeBlocks->blocks.end();) {
            if (liveSkeletons.contains(it->first) || !it->second.skeleton.expired()) ++it;
            else it = typeBlocks->blocks.erase(it);
        }
        lookupCount = static_cast<std::uint32_t>((std::min)(std::size_t{ lookupCount }, RoomFor(baseTypeLookup, sourceSlotToBaseType.size())));
        sourceSlotToBaseType.resize((std::max)(1u, lookupCount));
        lastTypes = std::move(types);
        lastSourceSlotToBaseType = sourceSlotToBaseType;
        lastLookupCount = lookupCount;
        lastRegisteredTypes = registeredTypes;
        lastRequestedBoneCount = static_cast<std::uint32_t>(next.size());
        boneEntries->ReplaceData(std::move(next));
        boneRemaps->ReplaceData(std::move(nextRemaps));
        baseTypeLookup->ReplaceData(std::move(sourceSlotToBaseType));
        if (layoutSummary != typeBlocks->loggedLayoutSummary) {
            typeBlocks->loggedLayoutSummary = layoutSummary;
            EmitWindTelemetry(fmt::format("ProceduralWind skeleton LOD layouts:{}", layoutSummary));
        }
    }

    void UpdateTypes(const org::UpdateExecutionContext& context)
    {
        WindSceneFrame sceneFrame;
        if (!scene || !scene->ReadScene(context.hostData, sceneFrame)) {
            activeBoneCount = 0u;
            return;
        }
        WindHostFrame hostFrame;
        scene->ReadFrame(context.hostData, hostFrame);
        const WindFrameSettings& frameSettings = hostFrame.settings;
        const auto recordCount = sceneFrame.placementRecordCount;
        placementRecordCount = recordCount;
        skinnedPlacements = sceneFrame.skinnedPlacements;
        activeSkinnedPlacements = sceneFrame.activeSkinnedPlacements;
        activeSkinnedPlacementResidentSize = static_cast<std::uint32_t>(
            sceneFrame.activeSkinnedPlacementElementCount);
        const std::uint32_t placementCount = sceneFrame.activePlacementEntryCount;
        const std::uint32_t placementCapacity = (std::max)(
            1u, activeSkinnedPlacementResidentSize);
        const std::uint64_t instanceRevision = sceneFrame.activeInstanceRevision;
        const std::uint64_t profileRevision = runtime->ProfileRevision();
        // The bone layout depends on the set of wind skeletons and the profiles;
        // placement counts only move bucket capacities. The two are updated
        // independently so streaming placements never re-derive bones.
        const bool layoutChanged =
            instanceRevision != lastActiveInstanceRevision ||
            profileRevision != lastProfileRevision ||
            ShortTablesGrew();
        const bool bucketsChanged = layoutChanged ||
            recordCount != lastStructuralRecordCount ||
            placementCapacity != lastStructuralPlacementCapacity ||
            placementCount != lastStructuralPlacementCount ||
            activeSkinnedPlacements.get() != lastActivePlacementsBuffer ||
            sceneFrame.displacementBounds != lastDisplacementBounds;
        TracyPlot("ProceduralWind.StructuralRebuild", static_cast<std::int64_t>(layoutChanged ? 1 : 0));
        if (registeredTypeCount != 0u) {
            // The host flips the current/previous transient palette halves when
            // its frame begins. Keep this value copy current even when the expensive type
            // layout is unchanged, or compact LODs address the wrong half every other
            // frame and visibly alternate between current and stale animation poses.
            transientRegion = scene->ReserveTransientRegion(context.hostData, TransientBoneCapacity());
            scene->EnsureTransientInstanceSlots(context.hostData, recordCount);
        }
        if (!bucketsChanged) {
            AdvanceAndPublishFrame(context.deltaTime, frameSettings);
            UpdateReaches(context.hostData, false);
            RequestTelemetryReadback();
            TracyPlot("ProceduralWind.SimulatedBones", static_cast<std::int64_t>(activeBoneCount));
            return;
        }
        lastActiveInstanceRevision = instanceRevision;
        lastProfileRevision = profileRevision;
        lastStructuralRecordCount = recordCount;
        lastStructuralPlacementCapacity = placementCapacity;
        lastStructuralPlacementCount = placementCount;
        lastActivePlacementsBuffer = activeSkinnedPlacements.get();
        lastDisplacementBounds = sceneFrame.displacementBounds;
        if (layoutChanged) {
            tablesShort = false;
            RebuildLayout(context.hostData, profileRevision);
        }

        BT_ZONE_SCOPE("ProceduralWind::UpdateTypes::Buckets");
        std::vector<WindTypeGPU> types = lastTypes;
        const auto& sourceSlotToBaseType = lastSourceSlotToBaseType;
        std::vector<std::uint32_t> placementCountByFirstVariant(types.size(), 0u);
        std::vector<DirectX::XMFLOAT4> sphereByFirstVariant(types.size(), DirectX::XMFLOAT4{});
        std::vector<float> scaleByFirstVariant(types.size(), 0.0f);
        if (activeSkinnedPlacements) {
            scene->ForEachActivePlacement(context.hostData, [&](std::uint32_t skinningTypeSlot, const DirectX::XMFLOAT4& bindSphere, float scale) {
                if (skinningTypeSlot >= sourceSlotToBaseType.size()) {
                    return;
                }
                const auto firstVariant = sourceSlotToBaseType[skinningTypeSlot];
                if (firstVariant < placementCountByFirstVariant.size()) {
                    ++placementCountByFirstVariant[firstVariant];
                    scaleByFirstVariant[firstVariant] = (std::max)(scaleByFirstVariant[firstVariant], scale);
                    // A type's placements are of one asset, whose spheres hardly differ (its parts can be published apart).
                    auto& sphere = sphereByFirstVariant[firstVariant];
                    if (sphere.w <= 0.0f) sphere = bindSphere;
                    else sphere.w = (std::max)(sphere.w, bindSphere.w + std::hypot(sphere.x - bindSphere.x, sphere.y - bindSphere.y, sphere.z - bindSphere.z));
                }
            });
        }
        // The slots of one skeleton share its types.
        std::vector<float> displacementByFirstVariant(types.size(), 0.0f);
        if (lastDisplacementBounds) {
            const std::size_t slots = (std::min)(sourceSlotToBaseType.size(), lastDisplacementBounds->size());
            for (std::size_t slot = 0; slot < slots; ++slot) {
                const auto firstVariant = sourceSlotToBaseType[slot];
                if (firstVariant >= displacementByFirstVariant.size()) continue;
                float& bound = displacementByFirstVariant[firstVariant];
                bound = (std::max)(bound, (*lastDisplacementBounds)[slot]);
            }
        }
        const auto bucketSize = [&](std::uint32_t firstVariant) {
            return firstVariant < placementCountByFirstVariant.size() ? (std::max)(1u, placementCountByFirstVariant[firstVariant]) : 1u;
        };
        const auto firstVariantOf = [&](const WindTypeGPU& type) {
            return type.sourceSkinningSlot < sourceSlotToBaseType.size() ? sourceSlotToBaseType[type.sourceSkinningSlot] : 0xFFFFFFFFu;
        };
        std::size_t wantedBuckets = 0u;
        for (const auto& type : types) wantedBuckets += bucketSize(firstVariantOf(type));
        const std::uint64_t bucketRoom = RoomFor(activeInstances, wantedBuckets);
        std::uint64_t totalBucketCapacity = 0u;
        const std::uint32_t remapDescriptor = boneRemaps->GetSRVInfo(0).slot.index;
        const std::uint32_t baseTypeLookupDescriptor = baseTypeLookup->GetSRVInfo(0).slot.index;
        for (auto& type : types) {
            const auto firstVariant = firstVariantOf(type);
            const auto bucketCapacity = static_cast<std::uint32_t>(
                (std::min<std::uint64_t>)(bucketSize(firstVariant), bucketRoom - totalBucketCapacity));
            type.bucketBase = static_cast<std::uint32_t>(totalBucketCapacity);
            type.bucketCapacity = bucketCapacity;
            type.displacementBound = firstVariant < displacementByFirstVariant.size() ? displacementByFirstVariant[firstVariant] : 0.0f;
            totalBucketCapacity += bucketCapacity;
            type.diagnosticsDescriptor = diagnostics->GetUAVShaderVisibleInfo(0).slot.index;
            type.activeEntriesDescriptor = activeSkinnedPlacements ? activeSkinnedPlacements->GetSRVInfo(0).slot.index : 0u;
            type.recordCount = recordCount;
            type.deferredEntriesDescriptor = deferredEntries->GetUAVShaderVisibleInfo(0).slot.index;
            type.processedTypeCountsDescriptor = processedTypeCounts->GetUAVShaderVisibleInfo(0).slot.index;
            type.remapDescriptor = remapDescriptor;
            type.baseTypeLookupDescriptor = baseTypeLookupDescriptor;
            type.baseTypeLookupCount = lastLookupCount;
        }
        const auto boundedBucketCapacity = static_cast<std::uint32_t>((std::min<std::uint64_t>)(
            totalBucketCapacity,
            std::numeric_limits<std::uint32_t>::max()));
        const std::uint32_t registeredTypes = lastRegisteredTypes;
        windTypes->ReplaceData(std::move(types));
        lastSpheres = std::move(sphereByFirstVariant);
        lastScales = std::move(scaleByFirstVariant);
        if (layoutChanged) sentReaches.clear();
        typeCount = windTypes->Size();
        registeredTypeCount = registeredTypes;
        if (registeredTypes != 0u) {
            transientRegion = scene->ReserveTransientRegion(context.hostData, TransientBoneCapacity());
            scene->EnsureTransientInstanceSlots(context.hostData, recordCount);
            residentPlacementCount = static_cast<std::uint32_t>((std::min)({ std::size_t{ activeSkinnedPlacementResidentSize },
                RoomFor(deferredEntries, activeSkinnedPlacementResidentSize), RoomFor(visibleSkeletons, activeSkinnedPlacementResidentSize) }));
        }
        else {
            residentPlacementCount = 0u;
        }
        typeCounters->EnsureSize(std::max(1u, typeCount));
        processedTypeCounts->EnsureSize(std::max(1u, typeCount));
        deferredEntries->EnsureSize(std::max(1u, residentPlacementCount));
        indirectCommands->EnsureSize(std::max(1u, typeCount));
        allocationRecords->EnsureSize(std::max(1u, typeCount));
        activeInstances->EnsureSize((std::max)(1u, boundedBucketCapacity));
        visibleSkeletons->EnsureSize((std::max)(1u, residentPlacementCount));
        visibleSkeletonMembership->EnsureSize((std::max)(1u, placementRecordCount));
        activeBoneCount = std::min(lastRequestedBoneCount, boneEntries->ResidentCapacity());
        {
            std::vector<std::uint32_t> capacities;
            ForEachSizedBuffer([&](auto& buffer) { capacities.push_back(buffer->Capacity()); });
            std::scoped_lock lock(typeBlocks->mutex);
            typeBlocks->capacities = std::move(capacities);
        }
        TracyPlot("ProceduralWind.CandidatePlacements", static_cast<std::int64_t>(residentPlacementCount));
        TracyPlot("ProceduralWind.RegisteredTypes", static_cast<std::int64_t>(registeredTypes));
        bool logTransient = false;
        {
            std::scoped_lock logLock(typeBlocks->mutex);
            logTransient = registeredTypes != typeBlocks->loggedRegisteredTypes || residentPlacementCount != typeBlocks->loggedPlacementCount;
            typeBlocks->loggedRegisteredTypes = registeredTypes;
            typeBlocks->loggedPlacementCount = residentPlacementCount;
        }
        if (logTransient) {
            EmitWindTelemetry(fmt::format(
                "ProceduralWind transient: registeredVariants={} typeSlots={} typeBones={} activePlacementEntries={} matrixCapacity={} bucketEntries={} legacyBucketEntries={} distance=[{},{}]",
                registeredTypes, typeCount, activeBoneCount, residentPlacementCount,
                transientRegion.capacityMatrices, boundedBucketCapacity,
                static_cast<std::uint64_t>(typeCount) * placementCapacity,
                frameSettings.innerRadius,
                frameSettings.outerRadius));
        }
        AdvanceAndPublishFrame(context.deltaTime, frameSettings);
        UpdateReaches(context.hostData, true);
        RequestTelemetryReadback();
        TracyPlot("ProceduralWind.SimulatedBones", static_cast<std::int64_t>(activeBoneCount));
    }

    // Tells the host how far this wind can move each type's points. The wind is rounded up, so that one that swells and dies down costs
    // work a few times only; without a displacement scale there is none.
    void UpdateReaches(const org::IHostExecutionData* hostData, bool typesChanged)
    {
        // SimulateWindInstancesCS takes up to four times the prevailing wind from a world's wind field.
        const float forcing = state.strength * displacementScale * (fieldReady ? 4.0f : 1.0f);
        const float strength = forcing > 0.0f ? std::exp2(std::ceil(std::log2(forcing) * 2.0f) * 0.5f) : 0.0f;
        const float gust = std::ceil((std::max)(state.gustStrength, 0.0f) * 4.0f) * 0.25f;
        if (!typesChanged && strength == reachStrength && (strength == 0.0f || gust == reachGust)) return;
        reachStrength = strength;
        reachGust = gust;
        std::vector<float> reaches(lastTypes.size(), 0.0f);
        if (strength > 0.0f) {
            std::scoped_lock lock(typeBlocks->mutex);
            const auto bones = std::span<const WindBoneGPU>(boneEntries->Data());
            for (std::size_t first = 0; first < lastTypes.size(); first += (std::max)(1u, lastTypes[first].variantCount)) {
                if (lastSpheres[first].w <= 0.0f) continue; // no placement
                reaches[first] = WindPoseReach(std::span(lastTypes).subspan(first, lastTypes[first].variantCount), bones, lastSpheres[first],
                    strength, gust) * lastScales[first];
            }
        }
        sentReaches.resize((std::max)(sentReaches.size(), lastSourceSlotToBaseType.size()), 0.0f); // a new slot's is 0
        for (std::uint32_t slot = 0; slot < lastSourceSlotToBaseType.size(); ++slot) {
            const auto type = lastSourceSlotToBaseType[slot];
            if (type >= reaches.size() || reaches[type] == sentReaches[slot]) continue;
            sentReaches[slot] = reaches[type];
            scene->SetWindReach(hostData, slot, reaches[type]);
        }
    }

    std::shared_ptr<WindTypeBlockCache> typeBlocks;
    std::vector<WindTypeGPU> lastTypes;
    std::shared_ptr<const std::vector<float>> lastDisplacementBounds; // WindSceneFrame::displacementBounds
    std::vector<std::uint32_t> lastSourceSlotToBaseType;
    std::vector<DirectX::XMFLOAT4> lastSpheres;  // by type, of a skeleton's first variant: what holds its placements' bind pose
    std::vector<float> lastScales;               // by the same, the largest from the skeleton's space to an object's
    std::vector<float> sentReaches;              // by instance slot (IWindSceneSource::SetWindReach)
    float reachStrength = 0.0f, reachGust = 0.0f;
    std::uint32_t lastLookupCount = 0u;
    std::uint32_t lastRegisteredTypes = 0u;
    std::uint32_t lastRequestedBoneCount = 0u;
    bool tablesShort = false; // a table had no room for all the scene needs: what did not fit is at rest until it has grown
    std::shared_ptr<ProceduralWindRuntime> runtime;
    std::shared_ptr<const ProceduralWindExtension::PassHost> host;
    std::shared_ptr<const IWindSceneSource> scene;
	org::modules::ISettingsService* settingsService = nullptr;
	org::modules::IReadbackService* readbackService = nullptr;
    // The shader interfaces the passes include (both found when the passes are made), and whether the optional ordering
    // imports are bound in this graph.
    const org::modules::ShaderInterface* sceneInterface = nullptr;
    const org::modules::ShaderInterface* viewInterface = nullptr;
    bool instanceDrawRecordsBound = false;
    bool perMeshInstancesBound = false;
    bool frameBound = false;          // kWindInFrame is bound
    org::RenderGraph* graph = nullptr;
    std::array<std::shared_ptr<WindStructuredBuffer<std::uint32_t>>, 2> fieldSlices;
	std::shared_ptr<WindStructuredBuffer<DynamicWindFrameGPU>> frameState;
    std::shared_ptr<WindStructuredBuffer<WindBoneGPU>> boneEntries;
	std::shared_ptr<WindStructuredBuffer<std::uint32_t>> boneRemaps;
	std::shared_ptr<WindStructuredBuffer<std::uint32_t>> baseTypeLookup;
    std::vector<std::uint32_t> firstBoneByTypeSlot;
    std::uint64_t lastBoneLayoutRevision = 0u;
    std::shared_ptr<WindStructuredBuffer<WindTypeGPU>> windTypes;
    std::shared_ptr<WindStructuredBuffer<WindActiveInstanceGPU>> activeInstances;
    std::shared_ptr<WindStructuredBuffer<std::uint32_t>> typeCounters;
    std::shared_ptr<WindStructuredBuffer<std::uint32_t>> processedTypeCounts;
    std::shared_ptr<WindStructuredBuffer<std::uint32_t>> deferredEntries;
    std::shared_ptr<WindStructuredBuffer<std::uint32_t>> allocationCounters;
	std::shared_ptr<WindStructuredBuffer<std::uint32_t>> diagnostics;
    std::shared_ptr<org::GloballyIndexedResource> skinnedPlacements;
    std::shared_ptr<org::GloballyIndexedResource> activeSkinnedPlacements;
    std::shared_ptr<WindStructuredBuffer<WindIndirectCommand>> indirectCommands;
	std::shared_ptr<WindStructuredBuffer<WindAllocationRecordGPU>> allocationRecords;
	std::shared_ptr<WindStructuredBuffer<DynamicWindVisibleSkeletonGPU>> visibleSkeletons;
	std::shared_ptr<WindStructuredBuffer<std::uint32_t>> visibleSkeletonCounter;
	std::shared_ptr<WindStructuredBuffer<std::uint32_t>> visibleSkeletonMembership;
    std::uint64_t fieldRevision = 0u;
    bool fieldReady = false;
    std::uint32_t activeBoneCount = 0u;
    std::uint32_t typeCount = 0u;
    std::uint32_t residentPlacementCount = 0u;
    std::uint32_t activeSkinnedPlacementResidentSize = 0u;
    std::uint32_t placementRecordCount = 0u;
	std::uint32_t registeredTypeCount = 0u;
	std::uint64_t lastActiveInstanceRevision = ~0ull;
	std::uint64_t lastProfileRevision = ~0ull;
	std::uint32_t lastStructuralRecordCount = ~0u;
	std::uint32_t lastStructuralPlacementCapacity = ~0u;
	std::uint32_t lastStructuralPlacementCount = ~0u;
	const org::GloballyIndexedResource* lastActivePlacementsBuffer = nullptr;
    WindState state{};
    float displacementScale = 1.0f;
    ResidentWindPair residentPair{};
    WindTransientRegion transientRegion{};
};

// The interface defines every wind pipeline compiles with (ProceduralWind.hlsl includes both interfaces).
std::vector<org::modules::PipelineShaderDefine> WindInterfaceDefines(const WindSharedResources& resources)
{
    std::vector<org::modules::PipelineShaderDefine> defines;
    for (const org::modules::ShaderInterface* shaderInterface : { resources.sceneInterface, resources.viewInterface }) {
        if (!shaderInterface) continue;
        for (const auto& [name, value] : shaderInterface->defines) {
            const std::wstring wideName(name.begin(), name.end());
            const bool known = std::ranges::any_of(defines, [&](const auto& define) { return define.name == wideName; });
            if (!known) defines.push_back({ wideName, std::wstring(value.begin(), value.end()) });
        }
    }
    return defines;
}

org::modules::ModulePipeline DeclareWindCompute(const WindSharedResources& resources, const wchar_t* entry, const char* name)
{
    if (!resources.host || !resources.host->pipelines) return {};
    // ProceduralWind.hlsl writes transient skeletons at the host's transient skinning slot base plus the transform index.
    auto defines = WindInterfaceDefines(resources);
    const std::uint32_t transientSlotBase = resources.scene ? resources.scene->TransientSkinSlotBase() : 65536u;
    defines.push_back({ L"WIND_TRANSIENT_SKIN_SLOT_BASE", std::to_wstring(transientSlotBase) + L"u" });
    return resources.host->pipelines->DeclarePipeline(
        org::modules::ComputePipeline(kWindShaderPath, entry, name, std::move(defines)));
}

// Declares what the host's interface implementations read on a pass whose shaders include them (scene: wind.scene, view:
// wind.view): wind's imports, which the host binds to its own resources and its HLSL reads by either name.
void DeclareWindInterfaces(org::PassBuilder& builder, const WindSharedResources& resources, bool scene, bool view)
{
    if (scene) builder.ShaderResource(org::ResourceIdentifier{ kWindInInstanceTransforms });
    if (view) {
        builder.ShaderResource(org::ResourceIdentifier{ kWindInCameras });
        if (resources.frameBound) builder.ConstantBuffer(org::ResourceIdentifier{ kWindInFrame });
    }
}

class WindResidencyPass final : public org::TypedRenderGraphPass<WindResidencyPass> {
public:
    explicit WindResidencyPass(std::shared_ptr<WindSharedResources> resources) : m_resources(std::move(resources)) {}
    void Declare(org::PassBuilder& builder) {
        builder.ShaderResource(m_resources->fieldSlices[0], m_resources->fieldSlices[1]);
        builder.ShaderResource(org::ResourceIdentifier{ kWindInInverseBindMatrices });
        builder.PreferQueue(org::QueueKind::Compute);
    }
    void Initialize() {}
    void Update(const org::UpdateExecutionContext&) override {
        m_resources->UpdateFieldPair();
        m_resources->inverseBindResource = m_resourceRegistryView->RequestSharedAs<org::GloballyIndexedResource>(
            kWindInInverseBindMatrices);
    }
    // Records nothing; its Update uploads the field pair.
    void Revision(std::vector<uint64_t>&) const {}
    static void Record(org::PassRecordContext&) {}
private:
    std::shared_ptr<WindSharedResources> m_resources;
};

struct WindTransientViews {
    org::DeclaredViewToken types, bones, activeInstances, typeCounters, counters, placements;
    org::DeclaredViewToken indirectCommands, skinningInfo, forwardSkin, inverseSkin, inverseBind;
    org::DeclaredViewToken allocationRecords, fieldSlice0, fieldSlice1, frameState;
    bool hasPlacements = false;
};

org::DeclaredViewToken WindScalarView(org::DeclaredResourceUse use, const char* name) {
    if (use.views.size() != 1)
        throw std::invalid_argument(fmt::format("ProceduralWind '{}' resolves to {} views for {} resources",
            name, use.views.size(), use.resources.size()));
    return use.views.front();
}

// The view of a table the scene publishes, declared by name: every version is another buffer, which is a binding edit. Declared as
// the buffer itself, the pass would read that version until the graph is next built. Before the table's resolver has a buffer,
// there is no view; the passes redeclare once it has one.
org::DeclaredViewToken WindPublishedTableView(org::PassBuilder& builder, const char* name) {
    const auto use = builder.ShaderResource(org::ResourceIdentifier{ name });
    return use.views.size() == 1 ? use.views.front() : org::DeclaredViewToken{};
}

WindTransientViews DeclareWindTransientViews(org::PassBuilder& builder, const WindSharedResources& resources) {
    WindTransientViews views{};
    views.types = builder.ShaderResource(resources.windTypes).View();
    views.bones = builder.ShaderResource(resources.boneEntries).View();
    views.activeInstances = builder.UnorderedAccess(resources.activeInstances).View();
    views.typeCounters = builder.UnorderedAccess(resources.typeCounters).View();
    views.counters = builder.UnorderedAccess(resources.allocationCounters).View();
    views.placements = WindPublishedTableView(builder, kWindInSkinnedPlacements);
    views.hasPlacements = static_cast<bool>(views.placements.layout);
    views.indirectCommands = builder.UnorderedAccess(resources.indirectCommands).View();
    views.skinningInfo = WindScalarView(builder.UnorderedAccess(org::ResourceIdentifier{ kWindInSkinningInstances }), "SkinningInstanceInfo");
    views.forwardSkin = WindScalarView(builder.UnorderedAccess(org::ResourceIdentifier{ kWindInBonePalette }), "BoneTransforms");
    views.inverseSkin = WindScalarView(builder.UnorderedAccess(org::ResourceIdentifier{ kWindInInverseSkinPalette }), "InverseSkinMatrices");
    views.inverseBind = WindPublishedTableView(builder, kWindInInverseBindMatrices);
    views.allocationRecords = builder.UnorderedAccess(resources.allocationRecords).View();
    views.fieldSlice0 = builder.ShaderResource(resources.fieldSlices[0]).View();
    views.fieldSlice1 = builder.ShaderResource(resources.fieldSlices[1]).View();
    views.frameState = builder.ShaderResource(resources.frameState).View();
    return views;
}

// The frame values of the transient constant block; its descriptor fields are filled at record time by
// ResolveTransientViews.
WindTransientConstants MakeTransientConstants(const WindSharedResources& resources,
    const WindFrameSettings& settings)
{
    WindTransientConstants c{};
    c.placementCount = resources.residentPlacementCount;
    c.typeCount = resources.typeCount;
    c.inverseBase = resources.transientRegion.inverseSkinBaseMatrices;
    c.matrixCapacity = resources.transientRegion.capacityMatrices;
    c.phaseAndDepthDescriptor = 0u;
    const auto& resident = resources.residentPair;
    c.fieldDimensions = (resident.metadata.width & 0xffffu) | ((resident.metadata.height & 0xffffu) << 16u);
    c.fieldCellSize = resident.metadata.cellSize;
    c.fieldOriginX = resident.metadata.origin.x;
    c.fieldOriginY = resident.metadata.origin.y;
    c.fieldInterpolation = resident.bracket.interpolation;
    // The clock and the palette half change every frame: the shaders read them from the frame state (frameState).
    c.elapsedSeconds = 0.0f;
    c.windX = resources.state.directionToWS.x;
    c.windY = resources.state.directionToWS.y;
    c.strength = resources.state.strength * resources.displacementScale;
    c.gustStrength = resources.state.gustStrength;
	const auto& curve = settings.skeletonLodQualityCurve;
	const std::array<float, 12> defaults{ 0.50f, 1.00f, 0.25f, 0.70f, 0.10f, 0.48f, 0.04f, 0.28f, 0.015f, 0.10f, 0.005f, 0.00f };
	for (std::size_t i = 0; i < c.qualityCurveScreen.size(); ++i) {
		c.qualityCurveScreen[i] = (std::max)(0.0f, curve.size() > i * 2u ? curve[i * 2u] : defaults[i * 2u]);
		c.qualityCurveValue[i] = std::clamp(curve.size() > i * 2u + 1u ? curve[i * 2u + 1u] : defaults[i * 2u + 1u], 0.0f, 1.0f);
	}
	c.staticCutoff = (std::max)(0.0f,
		settings.skeletonLodStaticCutoff);
	c.lodHysteresis = std::clamp(
		settings.skeletonLodHysteresis, 0.0f, 0.49f);
	c.forcedLod = std::clamp(
		settings.forcedSkeletonLod, -1, 15);
	c.capacityTarget = std::clamp(
		settings.skeletonLodCapacityTarget, 0.1f, 1.0f);
	c.lateReserve = std::clamp(
		settings.skeletonLodLateReserve, 0.0f, 0.5f);
    return c;
}

// Fills the descriptor fields of the transient constant block from the pass's declared views.
void ResolveTransientViews(WindTransientConstants& c, const org::PassRecordContext& recording,
    const WindTransientViews& views)
{
    c.types = recording.Index(views.types);
    c.bones = recording.Index(views.bones);
    c.activeInstances = recording.Index(views.activeInstances);
    c.typeCounters = recording.Index(views.typeCounters);
    c.counters = recording.Index(views.counters);
    c.placements = views.hasPlacements ? recording.Index(views.placements) : 0u;
    c.indirectCommands = recording.Index(views.indirectCommands);
    c.skinningInfo = recording.Index(views.skinningInfo);
    c.forwardSkin = recording.Index(views.forwardSkin);
    c.inverseSkin = recording.Index(views.inverseSkin);
    c.inverseBind = recording.Index(views.inverseBind);
	c.allocationRecords = recording.Index(views.allocationRecords);
    c.fieldSlice0 = recording.Index(views.fieldSlice0);
    c.fieldSlice1 = recording.Index(views.fieldSlice1);
    c.frameState = recording.Index(views.frameState);
}

org::modules::record::MiscConstants PackTransientConstants(const WindTransientConstants& constants)
{
    static_assert(sizeof(constants) <= sizeof(org::modules::record::MiscConstants));
    org::modules::record::MiscConstants packed{};
    std::memcpy(packed.data(), &constants, sizeof(constants));
    return packed;
}

struct WindVisibleSkeletonViews {
    org::DeclaredViewToken skeletons, counter, membership;
};

WindVisibleSkeletonViews DeclareVisibleSkeletonViews(org::PassBuilder& builder, const WindSharedResources& resources) {
    return {builder.UnorderedAccess(resources.visibleSkeletons).View(),
        builder.UnorderedAccess(resources.visibleSkeletonCounter).View(),
        builder.UnorderedAccess(resources.visibleSkeletonMembership).View()};
}

// The visible-skeleton tables ride in the first quality-curve slots; the placement count is a frame value
// and the descriptors are resolved at record time.
void SetVisibleSkeletonCount(WindTransientConstants& constants, uint32_t residentPlacementCount)
{
	constants.qualityCurveScreen[3] = std::bit_cast<float>(residentPlacementCount);
}

void ResolveVisibleSkeletonViews(WindTransientConstants& constants, const org::PassRecordContext& recording,
    const WindVisibleSkeletonViews& views)
{
	constants.qualityCurveScreen[0] = std::bit_cast<float>(recording.Index(views.skeletons));
	constants.qualityCurveScreen[1] = std::bit_cast<float>(recording.Index(views.counter));
	constants.qualityCurveScreen[2] = std::bit_cast<float>(recording.Index(views.membership));
}

struct WindPassBindings {
    org::modules::ModulePipeline pipeline;
    org::modules::ModuleCommandSignature signature;
    WindTransientViews views;
    WindVisibleSkeletonViews visibleViews;
    org::DeclaredViewToken diagnostics, processedCounts, deferredEntries, baseTypeLookup;
    org::DeclaredViewToken activeSkinnedPlacements, depth, boneRemaps;
    org::ResourceBindingToken argumentsBinding{}, countBinding{};
    bool hasDepth = false, hasActiveSkinnedPlacements = false;
};

struct WindDispatchFrame {
    WindTransientConstants constants{};
    uint32_t groups = 0;
    bool useDepth = false;
    bool operator==(const WindDispatchFrame&) const = default;
};

struct WindIndirectFrame {
    WindTransientConstants constants{};
    uint32_t maximumCount = 0;
    bool enabled = false;
    bool operator==(const WindIndirectFrame&) const = default;
};

// Kept recordings (M6 step 9). What a wind pass's Prepare reads from the frame, taken before Update
// (RenderGraphPass::TakeFrameValues). The rest of its frame comes from the shared resources, which the reset pass's Update
// rewrites each run before any Revision is asked. Each pass's Revision names the frame its Prepare returns: the clock and the
// palette half are not in it (the shaders read them from the frame state), so it changes only with the wind's events,
// settings and residency.
struct WindPassInputs {
    WindFrameSettings settings{};
    std::uint32_t cameraIndex = 0u;
    bool depthHistory = false;
    bool hasContext = false;

    void Take(const org::UpdateExecutionContext& execution, const IWindSceneSource& scene) {
        WindHostFrame frame;
        hasContext = scene.ReadFrame(execution.hostData, frame);
        settings = hasContext ? std::move(frame.settings) : WindFrameSettings{};
        cameraIndex = hasContext ? frame.cameraIndex : 0u;
        depthHistory = hasContext && frame.depthHistory;
    }
};

void AppendWindRevision(std::vector<uint64_t>& out, const org::modules::ModulePipeline& pipeline, const WindDispatchFrame& frame) {
    org::modules::AppendPipelineRevision(out, pipeline);
    org::modules::AppendRevisionRows(out, &frame.constants, 1);
    out.push_back(frame.groups | (uint64_t{frame.useDepth} << 32));
}

void AppendWindRevision(std::vector<uint64_t>& out, const org::modules::ModulePipeline& pipeline, const WindIndirectFrame& frame) {
    org::modules::AppendPipelineRevision(out, pipeline);
    org::modules::AppendRevisionRows(out, &frame.constants, 1);
    out.push_back(frame.maximumCount | (uint64_t{frame.enabled} << 32));
}

class WindResetPass final : public org::TypedRenderGraphPass<WindResetPass, WindDispatchFrame, WindPassBindings>,
    public org::IDynamicDeclaredResources {
public:
    explicit WindResetPass(std::shared_ptr<WindSharedResources> resources) : m_resources(std::move(resources)) {}
    WindPassBindings Declare(org::PassBuilder& builder)
    {
        m_resources->SeedDeclarations(m_resourceRegistryView.get());
        WindPassBindings bindings{};
        bindings.pipeline = DeclareWindCompute(*m_resources, L"ResetWindTransientCS", "ProceduralWind.ResetTransient");
        bindings.views = DeclareWindTransientViews(builder, *m_resources);
        m_declared = m_resources->Declared(bindings.views.hasPlacements, true);
        bindings.visibleViews = DeclareVisibleSkeletonViews(builder, *m_resources);
        bindings.diagnostics = builder.UnorderedAccess(m_resources->diagnostics).View();
        bindings.processedCounts = builder.UnorderedAccess(m_resources->processedTypeCounts).View();
        builder.ShaderResource(m_resources->baseTypeLookup, org::ResourceIdentifier{ kWindInActiveSkinnedPlacements });
        builder.UnorderedAccess(m_resources->deferredEntries);
        m_pipeline = bindings.pipeline;
        m_inverseBind = static_cast<bool>(bindings.views.inverseBind.layout);
        return bindings;
    }
    void Initialize() {}
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override { m_inputs.Take(execution, *m_resources->scene); }
    void Update(const org::UpdateExecutionContext& context) override { m_resources->UpdateTypes(context); }
    bool DeclaredResourcesChanged() const override {
        return m_declared != m_resources->Declared();
    }
    void Revision(std::vector<uint64_t>& out) const { AppendWindRevision(out, m_pipeline, Make()); }
    WindDispatchFrame Prepare(const WindPassBindings&, const org::PassPrepareContext&) const { return Make(); }
    static void Record(const WindPassBindings& bindings, const WindDispatchFrame& frame, org::PassRecordContext& recording) {
        if (!frame.groups) return;
        auto constants = frame.constants;
        ResolveTransientViews(constants, recording, bindings.views);
        constants.bones = recording.Index(bindings.diagnostics);
        constants.allocationRecords = recording.Index(bindings.processedCounts);
        ResolveVisibleSkeletonViews(constants, recording, bindings.visibleViews);
        org::modules::record::DispatchCompute(recording, bindings.pipeline, PackTransientConstants(constants), frame.groups);
    }
private:
    WindDispatchFrame Make() const
    {
        WindDispatchFrame frame{};
        if (!m_resources->transientRegion.valid || !m_inverseBind || !m_pipeline) return frame;
        frame.constants = MakeTransientConstants(*m_resources, m_inputs.settings);
        frame.constants.placementCount = m_resources->placementRecordCount;
        SetVisibleSkeletonCount(frame.constants, m_resources->residentPlacementCount);
        frame.groups = ((std::max)({m_resources->placementRecordCount, frame.constants.typeCount, 64u}) + 63u) / 64u;
        return frame;
    }
    std::shared_ptr<WindSharedResources> m_resources;
    WindSharedResources::DeclaredState m_declared{};
    org::modules::ModulePipeline m_pipeline;
    WindPassInputs m_inputs;
    bool m_inverseBind = false;
};

class WindActivatePass final : public org::TypedRenderGraphPass<WindActivatePass, WindDispatchFrame, WindPassBindings>,
    public org::IDynamicDeclaredResources {
public:
    WindActivatePass(std::shared_ptr<WindSharedResources> resources, bool latePhase)
        : m_resources(std::move(resources)), m_latePhase(latePhase) {}
    WindPassBindings Declare(org::PassBuilder& builder)
    {
        m_resources->SeedDeclarations(m_resourceRegistryView.get());
        WindPassBindings bindings{};
        bindings.pipeline = DeclareWindCompute(*m_resources, L"ActivateWindInstancesCS", "ProceduralWind.ActivateInstances");
        bindings.views = DeclareWindTransientViews(builder, *m_resources);
        bindings.diagnostics = builder.UnorderedAccess(m_resources->diagnostics).View();
        bindings.deferredEntries = builder.UnorderedAccess(m_resources->deferredEntries).View();
        bindings.baseTypeLookup = builder.ShaderResource(m_resources->baseTypeLookup).View();
        bindings.activeSkinnedPlacements = WindPublishedTableView(builder, kWindInActiveSkinnedPlacements);
        bindings.hasActiveSkinnedPlacements = static_cast<bool>(bindings.activeSkinnedPlacements.layout);
        m_declared = m_resources->Declared(bindings.views.hasPlacements, bindings.hasActiveSkinnedPlacements);
        // Both phases declare the primary view's linear depth, so the declaration never changes. The early phase
        // reads it as last frame's depth (depth history is this same resource), and only once that history is
        // valid (Prepare).
        bindings.depth = builder.ShaderResource(org::ResourceIdentifier{ kWindInLinearDepth }, org::SrvView{UINT32_MAX, 0, 0}).View();
        bindings.hasDepth = true;
        // The transforms (wind.scene), the cameras and the frame constants (wind.view).
        DeclareWindInterfaces(builder, *m_resources, true, true);
        m_pipeline = bindings.pipeline;
        m_inverseBind = static_cast<bool>(bindings.views.inverseBind.layout);
        m_hasDepth = bindings.hasDepth;
        return bindings;
    }
    void Initialize() {}
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override { m_inputs.Take(execution, *m_resources->scene); }
    bool DeclaredResourcesChanged() const override {
        return m_declared != m_resources->Declared();
    }
    void Revision(std::vector<uint64_t>& out) const { AppendWindRevision(out, m_pipeline, Make()); }
    WindDispatchFrame Prepare(const WindPassBindings&, const org::PassPrepareContext&) const { return Make(); }
    static void Record(const WindPassBindings& bindings, const WindDispatchFrame& frame, org::PassRecordContext& recording) {
        if (!frame.groups) return;
        auto constants = frame.constants;
        ResolveTransientViews(constants, recording, bindings.views);
        if (frame.useDepth)
            constants.phaseAndDepthDescriptor |= recording.Index(bindings.depth) & kDepthDescriptorMask;
        constants.bones = recording.Index(bindings.diagnostics);
        constants.fieldSlice0 = bindings.hasActiveSkinnedPlacements
            ? recording.Index(bindings.activeSkinnedPlacements) : 0u;
        constants.fieldSlice1 = recording.Index(bindings.deferredEntries);
        constants.fieldDimensions = recording.Index(bindings.baseTypeLookup);
        // ResolveTransientViews put a descriptor index here; this pass's shader reads the number of skinning slots.
        constants.allocationRecords = frame.constants.allocationRecords;
        org::modules::record::DispatchCompute(recording, bindings.pipeline, PackTransientConstants(constants), frame.groups);
    }
private:
    WindDispatchFrame Make() const
    {
        WindDispatchFrame frame{};
        if (!m_resources->residentPlacementCount || !m_inverseBind || !m_pipeline) return frame;
        auto& constants = frame.constants;
        constants = MakeTransientConstants(*m_resources, m_inputs.settings);
        constants.cameraIndex = m_inputs.cameraIndex;
        const bool depthReady = m_latePhase || m_inputs.depthHistory;
        constants.capacityTarget = (std::max)(0.0f, m_inputs.settings.innerRadius);
        constants.lateReserve = (std::max)(constants.capacityTarget, m_inputs.settings.outerRadius);
        constants.phaseAndDepthDescriptor = m_latePhase ? kLatePhaseBit : 0u;
        frame.useDepth = m_hasDepth && depthReady && m_inputs.hasContext && m_inputs.settings.occlusionCullingEnabled;
        constants.allocationRecords = m_resources->baseTypeLookup->Size();
        frame.groups = (constants.placementCount + 63u) / 64u;
        return frame;
    }
    std::shared_ptr<WindSharedResources> m_resources;
    WindSharedResources::DeclaredState m_declared{};
    org::modules::ModulePipeline m_pipeline;
    WindPassInputs m_inputs;
    bool m_latePhase = false;
    bool m_inverseBind = false;
    bool m_hasDepth = false;
};

class WindBuildCommandsPass final : public org::TypedRenderGraphPass<WindBuildCommandsPass, WindDispatchFrame, WindPassBindings>,
    public org::IDynamicDeclaredResources {
public:
    WindBuildCommandsPass(std::shared_ptr<WindSharedResources> r, bool latePhase)
        : m_resources(std::move(r)), m_latePhase(latePhase) {}
    WindPassBindings Declare(org::PassBuilder& b) {
        m_resources->SeedDeclarations(m_resourceRegistryView.get());
        WindPassBindings bindings{};
        bindings.pipeline = DeclareWindCompute(*m_resources, L"BuildWindCommandsCS", "ProceduralWind.BuildCommands");
        bindings.views = DeclareWindTransientViews(b, *m_resources);
        m_declared = m_resources->Declared(bindings.views.hasPlacements, true);
        bindings.diagnostics = b.UnorderedAccess(m_resources->diagnostics).View();
        bindings.processedCounts = b.UnorderedAccess(m_resources->processedTypeCounts).View();
        b.PreferQueue(org::QueueKind::Compute);
        m_pipeline = bindings.pipeline;
        m_inverseBind = static_cast<bool>(bindings.views.inverseBind.layout);
        return bindings;
    }
    void Initialize() {}
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override { m_inputs.Take(execution, *m_resources->scene); }
    void Update(const org::UpdateExecutionContext&) override {}
    bool DeclaredResourcesChanged() const override {
        return m_declared != m_resources->Declared();
    }
    void Revision(std::vector<uint64_t>& out) const { AppendWindRevision(out, m_pipeline, Make()); }
    WindDispatchFrame Prepare(const WindPassBindings&, const org::PassPrepareContext&) const { return Make(); }
    static void Record(const WindPassBindings& bindings, const WindDispatchFrame& frame, org::PassRecordContext& recording) {
        if (!frame.groups) return;
        auto constants = frame.constants;
        ResolveTransientViews(constants, recording, bindings.views);
        constants.bones = recording.Index(bindings.diagnostics);
        constants.fieldSlice0 = recording.Index(bindings.processedCounts);
        org::modules::record::DispatchCompute(recording, bindings.pipeline, PackTransientConstants(constants), frame.groups);
    }
private:
    WindDispatchFrame Make() const {
        WindDispatchFrame frame{};
        if (!m_resources->typeCount || !m_inverseBind || !m_pipeline) return frame;
        frame.constants = MakeTransientConstants(*m_resources, m_inputs.settings);
        frame.constants.phaseAndDepthDescriptor = m_latePhase ? kLatePhaseBit : 0u;
        frame.groups = 1u;
        return frame;
    }
    std::shared_ptr<WindSharedResources> m_resources; WindSharedResources::DeclaredState m_declared{}; bool m_latePhase = false;
    org::modules::ModulePipeline m_pipeline;
    WindPassInputs m_inputs;
    bool m_inverseBind = false;
};

class WindFinalizeAllocationsPass final : public org::TypedRenderGraphPass<WindFinalizeAllocationsPass, WindDispatchFrame, WindPassBindings>,
    public org::IDynamicDeclaredResources {
public:
	explicit WindFinalizeAllocationsPass(std::shared_ptr<WindSharedResources> resources)
		: m_resources(std::move(resources)) {}
	WindPassBindings Declare(org::PassBuilder& builder) {
        m_resources->SeedDeclarations(m_resourceRegistryView.get());
        WindPassBindings bindings{};
        bindings.pipeline = DeclareWindCompute(*m_resources, L"FinalizeWindAllocationsCS", "ProceduralWind.FinalizeAllocations");
        bindings.views = DeclareWindTransientViews(builder, *m_resources);
        m_declared = m_resources->Declared(bindings.views.hasPlacements, true);
        bindings.visibleViews = DeclareVisibleSkeletonViews(builder, *m_resources);
        bindings.diagnostics = builder.UnorderedAccess(m_resources->diagnostics).View();
        bindings.boneRemaps = builder.ShaderResource(m_resources->boneRemaps).View();
        builder.PreferQueue(org::QueueKind::Compute);
        m_pipeline = bindings.pipeline;
        m_inverseBind = static_cast<bool>(bindings.views.inverseBind.layout);
		return bindings;
	}
	void Initialize() {}
	void TakeFrameValues(const org::UpdateExecutionContext& execution) override { m_inputs.Take(execution, *m_resources->scene); }
	void Update(const org::UpdateExecutionContext&) override {}
	bool DeclaredResourcesChanged() const override {
        return m_declared != m_resources->Declared();
    }
	void Revision(std::vector<uint64_t>& out) const { AppendWindRevision(out, m_pipeline, Make()); }
	WindDispatchFrame Prepare(const WindPassBindings&, const org::PassPrepareContext&) const { return Make(); }
	static void Record(const WindPassBindings& bindings, const WindDispatchFrame& frame, org::PassRecordContext& recording) {
		if (!frame.groups) return;
		auto constants = frame.constants;
		ResolveTransientViews(constants, recording, bindings.views);
		constants.bones = recording.Index(bindings.diagnostics);
		constants.fieldSlice0 = recording.Index(bindings.boneRemaps);
		ResolveVisibleSkeletonViews(constants, recording, bindings.visibleViews);
		org::modules::record::DispatchCompute(recording, bindings.pipeline, PackTransientConstants(constants), frame.groups);
	}
private:
	WindDispatchFrame Make() const {
		WindDispatchFrame frame{};
		if (!m_resources->typeCount || !m_resources->residentPlacementCount || !m_inverseBind || !m_pipeline) return frame;
		frame.constants = MakeTransientConstants(*m_resources, m_inputs.settings);
		SetVisibleSkeletonCount(frame.constants, m_resources->residentPlacementCount);
		frame.groups = (m_resources->residentPlacementCount + kThreadsPerGroup - 1u) / kThreadsPerGroup;
		return frame;
	}
	std::shared_ptr<WindSharedResources> m_resources;
    WindSharedResources::DeclaredState m_declared{};
    org::modules::ModulePipeline m_pipeline;
    WindPassInputs m_inputs;
    bool m_inverseBind = false;
};

class WindIndirectSimulatePass final : public org::TypedRenderGraphPass<WindIndirectSimulatePass, WindIndirectFrame, WindPassBindings>,
    public org::IDynamicDeclaredResources {
public:
    WindIndirectSimulatePass(std::shared_ptr<WindSharedResources> r, bool latePhase = false)
        : m_resources(std::move(r)), m_latePhase(latePhase) {}
    WindPassBindings Declare(org::PassBuilder& b) {
        m_resources->SeedDeclarations(m_resourceRegistryView.get());
        WindPassBindings bindings{};
        bindings.pipeline = DeclareWindCompute(*m_resources, L"SimulateWindInstancesCS", "ProceduralWind.SimulateIndirect");
        bindings.signature = m_resources->host->pipelines->DeclareCommandSignature(org::modules::ConstantsDispatchCommandSignature(
            3u, sizeof(WindIndirectCommand), "ProceduralWind.SimulateIndirect.Signature"));
        bindings.views = DeclareWindTransientViews(b, *m_resources);
        m_declared = m_resources->Declared(bindings.views.hasPlacements, true);
        bindings.diagnostics = b.UnorderedAccess(m_resources->diagnostics).View();
        if (m_resources->instanceDrawRecordsBound) b.ShaderResource(org::ResourceIdentifier{ kWindInInstanceDrawRecords });
        DeclareWindInterfaces(b, *m_resources, true, false); // the transforms (wind.scene)
        bindings.argumentsBinding = b.IndirectArguments(m_resources->indirectCommands);
        bindings.countBinding = b.IndirectArguments(m_resources->allocationCounters);
        b.PreferQueue(org::QueueKind::Compute);
        m_pipeline = bindings.pipeline;
        m_inverseBind = static_cast<bool>(bindings.views.inverseBind.layout);
        return bindings;
    }
    void Initialize() {}
    void TakeFrameValues(const org::UpdateExecutionContext& execution) override { m_inputs.Take(execution, *m_resources->scene); }
    void Update(const org::UpdateExecutionContext&) override {}
    bool DeclaredResourcesChanged() const override {
        return m_declared != m_resources->Declared();
    }
    void Revision(std::vector<uint64_t>& out) const { AppendWindRevision(out, m_pipeline, Make()); }
    WindIndirectFrame Prepare(const WindPassBindings&, const org::PassPrepareContext&) const { return Make(); }
    static void Record(const WindPassBindings& bindings, const WindIndirectFrame& frame, org::PassRecordContext& recording) {
        if (!frame.enabled || !bindings.signature) return;
        auto constants = frame.constants;
        ResolveTransientViews(constants, recording, bindings.views);
        constants.allocationRecords = recording.Index(bindings.diagnostics);
        org::modules::record::DispatchComputeIndirect(recording, bindings.pipeline, PackTransientConstants(constants),
            bindings.signature, bindings.argumentsBinding, 0, frame.maximumCount, bindings.countBinding, sizeof(uint32_t));
    }
private:
    WindIndirectFrame Make() const {
        WindIndirectFrame frame{};
        if (!m_resources->typeCount || !m_inverseBind || !m_pipeline) return frame;
        frame.constants = MakeTransientConstants(*m_resources, m_inputs.settings);
        frame.constants.phaseAndDepthDescriptor = m_latePhase ? kLatePhaseBit : 0u;
        frame.maximumCount = m_resources->typeCount;
        frame.enabled = true;
        return frame;
    }
    std::shared_ptr<WindSharedResources> m_resources; WindSharedResources::DeclaredState m_declared{}; bool m_latePhase = false;
    org::modules::ModulePipeline m_pipeline;
    WindPassInputs m_inputs;
    bool m_inverseBind = false;
};

struct WindSkeletonDebugFrameData {
    bool drawSkeletons = false;
    bool drawBoundingSpheres = false;
    DirectX::XMUINT2 outputResolution{};
    uint32_t typeCount = 0;
    uint32_t residentPlacementCount = 0;
};

struct WindSkeletonDebugBindings {
    org::modules::ModulePipeline skeletonPipeline, spherePipeline;
    org::modules::ModuleCommandSignature signature;
    org::ResourceBindingToken indirectCommands{}, allocationCounters{};
    org::DeclaredViewToken target{};
    org::DeclaredViewToken types, bones, activeInstances, forwardSkin, inverseBind, skinningInfo;
    org::DeclaredViewToken placements, activePlacements;
    bool hasPlacements = false, hasActivePlacements = false;
};

class WindSkeletonDebugPass final
    : public org::TypedRenderGraphPass<WindSkeletonDebugPass,
        WindSkeletonDebugFrameData, WindSkeletonDebugBindings>, public org::IDynamicDeclaredResources {
public:
    explicit WindSkeletonDebugPass(std::shared_ptr<WindSharedResources> resources) : m_resources(std::move(resources)) {}
    WindSkeletonDebugBindings Declare(org::PassBuilder& declaration)
    {
        m_resources->SeedDeclarations(m_resourceRegistryView.get());
        WindSkeletonDebugBindings bindings{};
        // Both overlays share every state but the shaders, the fill mode and the topology.
        org::modules::GraphicsPipelineDesc skeleton;
        skeleton.name = "ProceduralWind.SkeletonDebug.PSO";
        skeleton.mesh = org::modules::PipelineShaderSource{ kWindDebugShaderPath, L"MSWindMain", L"ms_6_6" };
        skeleton.pixel = org::modules::PipelineShaderSource{ kWindDebugShaderPath, L"PSWindMain", L"ps_6_6" };
        skeleton.defines = WindInterfaceDefines(*m_resources);
        rhi::RasterState raster{}; raster.fill = rhi::FillMode::Solid; raster.cull = rhi::CullMode::None;
        skeleton.raster = raster;
        rhi::BlendState blend{}; blend.numAttachments = 1; blend.attachments[0].writeMask = rhi::ColorWriteEnable::All;
        skeleton.blend = blend;
        rhi::DepthStencilState depth{}; depth.depthEnable = false; depth.depthWrite = false; depth.depthFunc = rhi::CompareOp::Always;
        skeleton.depth = depth;
        rhi::RenderTargets targets{}; targets.count = 1; targets.formats[0] = rhi::Format::R8G8B8A8_UNorm;
        skeleton.renderTargets = targets;
        skeleton.sample = rhi::SampleDesc{1, 0};
        skeleton.topology = rhi::PrimitiveTopology::LineList;

        auto sphere = skeleton;
        sphere.name = "ProceduralWind.AssemblySphereDebug.PSO";
        sphere.mesh = org::modules::PipelineShaderSource{ kWindDebugShaderPath, L"MSWindAssemblySphereMain", L"ms_6_6" };
        sphere.pixel = org::modules::PipelineShaderSource{ kWindDebugShaderPath, L"PSWindAssemblySphereMain", L"ps_6_6" };
        rhi::RasterState sphereRaster{}; sphereRaster.fill = rhi::FillMode::Wireframe; sphereRaster.cull = rhi::CullMode::None;
        sphere.raster = sphereRaster;
        sphere.topology = rhi::PrimitiveTopology::TriangleList;

        auto* pipelines = m_resources->host->pipelines;
        bindings.skeletonPipeline = pipelines->DeclarePipeline(skeleton);
        bindings.spherePipeline = pipelines->DeclarePipeline(sphere);

        org::modules::CommandSignatureDesc signature;
        rhi::IndirectArg typeConstants{};
        typeConstants.kind = rhi::IndirectArgKind::Constant;
        typeConstants.u.rootConstants = { org::modules::abi::IndirectCommandSignatureRootSignatureIndex, 0, 3 };
        rhi::IndirectArg dispatchMesh{};
        dispatchMesh.kind = rhi::IndirectArgKind::DispatchMesh;
        signature.args = { typeConstants, dispatchMesh };
        signature.byteStride = sizeof(WindIndirectCommand);
        signature.layout = org::modules::abi::ModuleLayoutKind::Graphics;
        signature.name = "ProceduralWind.SkeletonDebug.Signature";
        bindings.signature = pipelines->DeclareCommandSignature(signature);
        bindings.types = declaration.ShaderResource(m_resources->windTypes).View();
        bindings.bones = declaration.ShaderResource(m_resources->boneEntries).View();
        bindings.activeInstances = declaration.ShaderResource(m_resources->activeInstances).View();
        bindings.forwardSkin = WindScalarView(declaration.ShaderResource(org::ResourceIdentifier{ kWindInBonePalette }), "Debug.BoneTransforms");
        bindings.inverseBind = WindPublishedTableView(declaration, kWindInInverseBindMatrices);
        bindings.skinningInfo = WindScalarView(declaration.ShaderResource(org::ResourceIdentifier{ kWindInSkinningInstances }), "Debug.SkinningInstanceInfo");
        bindings.placements = WindPublishedTableView(declaration, kWindInSkinnedPlacements);
        bindings.hasPlacements = static_cast<bool>(bindings.placements.layout);
        bindings.activePlacements = WindPublishedTableView(declaration, kWindInActiveSkinnedPlacements);
        bindings.hasActivePlacements = static_cast<bool>(bindings.activePlacements.layout);
        m_declared = m_resources->Declared(bindings.hasPlacements, bindings.hasActivePlacements);
        if (m_resources->instanceDrawRecordsBound) declaration.ShaderResource(org::ResourceIdentifier{ kWindInInstanceDrawRecords });
        if (m_resources->perMeshInstancesBound) declaration.ShaderResource(org::ResourceIdentifier{ kWindInPerMeshInstances });
        // The transforms (wind.scene), the cameras and the frame constants (wind.view).
        DeclareWindInterfaces(declaration, *m_resources, true, true);
        bindings.indirectCommands = declaration.IndirectArguments(m_resources->indirectCommands);
        bindings.allocationCounters = declaration.IndirectArguments(m_resources->allocationCounters);
        bindings.target = declaration.RenderTarget(org::ResourceIdentifier{ kWindInPresentation }).View();
        return bindings;
    }
    bool DeclaredResourcesChanged() const override {
        return m_declared != m_resources->Declared();
    }
    WindSkeletonDebugFrameData Prepare(const WindSkeletonDebugBindings& bindings,
        const org::PassPrepareContext& preparation) const
    {
        WindHostFrame host;
        const bool hasFrame = m_resources->scene->ReadFrame(preparation.preparationData, host);
        const bool drawSkeletons = hasFrame && host.debugView == WindDebugView::Skeletons;
        const bool drawBoundingSpheres = hasFrame && host.debugView == WindDebugView::BoundingSpheres;
        WindSkeletonDebugFrameData data{};
        if ((!drawSkeletons && !drawBoundingSpheres) || !m_resources->typeCount || !bindings.inverseBind.layout) return data;
        if (!bindings.skeletonPipeline || !bindings.spherePipeline || !bindings.signature) return data;
        data.drawSkeletons = drawSkeletons;
        data.drawBoundingSpheres = drawBoundingSpheres;
        data.outputResolution = DirectX::XMUINT2{ host.outputWidth, host.outputHeight };
        data.typeCount = m_resources->typeCount;
        data.residentPlacementCount = m_resources->residentPlacementCount;
        preparation.Retain(m_resources);
        return data;
    }
    static void Record(const WindSkeletonDebugBindings& bindings, const WindSkeletonDebugFrameData& data,
        org::PassRecordContext& recording)
    {
        if (!data.drawSkeletons && !data.drawBoundingSpheres) return;
        const std::array<uint32_t, 12> constants = {
            recording.Index(bindings.types), recording.Index(bindings.bones),
            recording.Index(bindings.activeInstances),
            recording.Index(bindings.forwardSkin),
            recording.Index(bindings.inverseBind),
            recording.Index(bindings.skinningInfo),
            0u, // was the frame constants' descriptor; the debug shaders read the main camera through wind.view
            0u, // was the camera buffer's descriptor
            0u,
            bindings.hasPlacements ? recording.Index(bindings.placements) : 0u,
            bindings.hasActivePlacements ? recording.Index(bindings.activePlacements) : 0u,
            data.residentPlacementCount };
        auto& cmd = recording.Commands();
        const auto color = org::modules::record::ColorTarget(recording, bindings.target);
        rhi::PassBeginInfo pass{};
        pass.colors = { &color }; pass.width = data.outputResolution.x; pass.height = data.outputResolution.y; pass.debugName = "Wind Skeleton Debug Overlay";
        cmd.BeginPass(pass);
        if (data.drawSkeletons) {
            cmd.SetPrimitiveTopology(rhi::PrimitiveTopology::LineList);
            recording.BindGraphicsPipeline(bindings.skeletonPipeline.Bound());
            recording.PushConstants(org::modules::abi::MiscUintRootSignatureIndex, constants);
            recording.ExecuteIndirect(bindings.signature.Primary(), bindings.indirectCommands, 0, data.typeCount,
                bindings.allocationCounters, sizeof(uint32_t));
        }
        if (data.drawBoundingSpheres && data.residentPlacementCount != 0u) {
            cmd.SetPrimitiveTopology(rhi::PrimitiveTopology::TriangleList);
            recording.BindGraphicsPipeline(bindings.spherePipeline.Bound());
            recording.PushConstants(org::modules::abi::MiscUintRootSignatureIndex, constants);
            cmd.DispatchMesh(data.residentPlacementCount, 1u, 1u);
        }
        cmd.EndPass();
    }
private:
    std::shared_ptr<WindSharedResources> m_resources;
    WindSharedResources::DeclaredState m_declared{};
};


} // namespace

ProceduralWindExtension::ProceduralWindExtension(std::shared_ptr<ProceduralWindRuntime> runtime, org::modules::IModuleHost* host,
    ProceduralWindExtensionDesc desc)
    : m_runtime(std::move(runtime))
{
    auto passHost = std::make_shared<PassHost>();
    if (host) {
        passHost->pipelines = host->GetService<org::modules::IModulePipelineService>();
        passHost->interfaces = host->GetService<org::modules::IShaderInterfaceService>();
        passHost->settings = host->GetService<org::modules::ISettingsService>();
        passHost->readback = host->GetService<org::modules::IReadbackService>();
    }
    passHost->scene = std::move(desc.scene);
    if (!passHost->pipelines) WarnOnce("pipelines", "the host has no module pipeline service: wind adds no passes");
    if (!passHost->scene) WarnOnce("scene", "the host gave no scene source: wind adds no passes");
    if (!passHost->interfaces) WarnOnce("interfaces", "the host has no shader interface service: wind adds no passes");
    if (!passHost->settings) WarnOnce("settings", "the host has no settings service: the transient palette keeps its minimum capacity");
    if (!passHost->readback) WarnOnce("readback", "the host has no readback service: wind logs no GPU telemetry");
    // The staged shaders, under "WindShaders/". The named slots its shaders read are its own logical names.
    if (passHost->pipelines && !desc.shaderDirectory.empty()) {
        org::modules::ShaderRootDesc root;
        root.virtualPrefix = std::string(kWindShaderPrefix);
        root.directory = desc.shaderDirectory;
        root.slotPrefixes = { "WindIn::", "Wind::" };
        if (!passHost->pipelines->RegisterShaderRoot(root)) {
            WarnOnce("shader root", "the host refused the WindShaders/ shader root at '" + org::PathText(desc.shaderDirectory) + "'");
        }
    }
    m_host = std::move(passHost);

    m_manifest.module = "ProceduralWind";
    m_manifest.imports = {
        { kWindInSkinningInstances, true, std::nullopt, std::nullopt },
        { kWindInBonePalette, true, std::nullopt, std::nullopt },
        { kWindInInverseSkinPalette, true, std::nullopt, std::nullopt },
        { kWindInInverseBindMatrices, false, std::nullopt, std::nullopt },
        { kWindInSkinnedPlacements, true, std::nullopt, std::nullopt },
        { kWindInActiveSkinnedPlacements, true, std::nullopt, std::nullopt },
        { kWindInLinearDepth, true, std::nullopt, std::nullopt },
        { kWindInInstanceDrawRecords, false, std::nullopt, std::nullopt },
        { kWindInPerMeshInstances, false, std::nullopt, std::nullopt },
        { kWindInPresentation, true, std::nullopt, std::nullopt },
        { kWindInInstanceTransforms, true, std::nullopt, std::nullopt },
        { kWindInCameras, true, std::nullopt, std::nullopt },
        { kWindInFrame, false, std::nullopt, std::nullopt },
    };
    m_manifest.anchorsUsed = { kAnchorBeforeCulling, kAnchorAfterEarlyDepthDownsample, kAnchorBeforeLateCulling,
        kAnchorBeforeShadowCulling, kAnchorAfterTonemap };
    // The simulated palettes are complete after these: a consumer of the wind-skinned poses places itself after them.
    m_manifest.anchorsExported = { "ProceduralWind::SimulateInstancesPhase1", "ProceduralWind::SimulateInstancesPhase2" };
    m_manifest.epochsUsed = { kEpochOverlay };
}

void ProceduralWindExtension::GatherStructuralPasses(org::RenderGraph& rg, std::vector<org::ExternalPassDesc>& out)
{
    if (!m_host->pipelines || !m_host->scene || !m_host->interfaces) return;
    const org::modules::ShaderInterface* sceneInterface = m_host->interfaces->FindInterface(kWindSceneInterface);
    const org::modules::ShaderInterface* viewInterface = m_host->interfaces->FindInterface(kWindViewInterface);
    if (!sceneInterface) WarnOnce("interface scene", std::string("the host has no shader interface ") + std::string(kWindSceneInterface) + ": wind adds no passes");
    if (!viewInterface) WarnOnce("interface view", std::string("the host has no shader interface ") + std::string(kWindViewInterface) + ": wind adds no passes");
    if (!sceneInterface || !viewInterface) return;

    auto resources = std::make_shared<WindSharedResources>(m_runtime, m_host);
    resources->sceneInterface = sceneInterface;
    resources->viewInterface = viewInterface;
    resources->instanceDrawRecordsBound = rg.IsModuleImportBound(*this, kWindInInstanceDrawRecords);
    resources->perMeshInstancesBound = rg.IsModuleImportBound(*this, kWindInPerMeshInstances);
    resources->frameBound = rg.IsModuleImportBound(*this, kWindInFrame);
    resources->graph = &rg;
    // The exports (kWindExports). The host's bindings give them its own names.
	rg.RegisterResource(kWindVisibleSkeletons, resources->visibleSkeletons);
	rg.RegisterResource(kWindVisibleSkeletonCounter, resources->visibleSkeletonCounter);
	rg.RegisterResource(kWindVisibleSkeletonMembership, resources->visibleSkeletonMembership);
	rg.RegisterResource(kWindFieldSlice0, resources->fieldSlices[0]);
	rg.RegisterResource(kWindFieldSlice1, resources->fieldSlices[1]);
	rg.RegisterResource(kWindFrameState, resources->frameState);
    auto earlyInsertion = org::ExternalInsertPoint::Before(kAnchorBeforeCulling);
    out.push_back(org::ExternalPassDesc::Compute("ProceduralWind::UploadFieldPair", std::make_shared<WindResidencyPass>(resources)).At(earlyInsertion));
    out.push_back(org::ExternalPassDesc::Compute("ProceduralWind::ResetTransient", std::make_shared<WindResetPass>(resources)).At(earlyInsertion));
    out.push_back(org::ExternalPassDesc::Compute("ProceduralWind::ActivateInstancesPhase1", std::make_shared<WindActivatePass>(resources, false)).At(earlyInsertion));
    out.push_back(org::ExternalPassDesc::Compute("ProceduralWind::BuildSimulationCommandsPhase1", std::make_shared<WindBuildCommandsPass>(resources, false)).At(earlyInsertion));
	out.push_back(org::ExternalPassDesc::Compute("ProceduralWind::FinalizeSimulationAllocationsPhase1", std::make_shared<WindFinalizeAllocationsPass>(resources)).At(earlyInsertion));
    out.push_back(org::ExternalPassDesc::Compute("ProceduralWind::SimulateInstancesPhase1", std::make_shared<WindIndirectSimulatePass>(resources)).At(earlyInsertion));

    auto lateInsertion = org::ExternalInsertPoint::After(kAnchorAfterEarlyDepthDownsample);
    lateInsertion.AlsoBefore(kAnchorBeforeLateCulling);
    lateInsertion.AlsoBeforeIfPresent(kAnchorBeforeShadowCulling);  // a build without shadow views has no shadow culling
    out.push_back(org::ExternalPassDesc::Compute("ProceduralWind::ActivateInstancesPhase2", std::make_shared<WindActivatePass>(resources, true)).At(lateInsertion));
    out.push_back(org::ExternalPassDesc::Compute("ProceduralWind::BuildSimulationCommandsPhase2", std::make_shared<WindBuildCommandsPass>(resources, true)).At(lateInsertion));
	out.push_back(org::ExternalPassDesc::Compute("ProceduralWind::FinalizeSimulationAllocationsPhase2", std::make_shared<WindFinalizeAllocationsPass>(resources)).At(lateInsertion));
    out.push_back(org::ExternalPassDesc::Compute("ProceduralWind::SimulateInstancesPhase2", std::make_shared<WindIndirectSimulatePass>(resources, true)).At(lateInsertion));
    auto debugInsertion = org::ExternalInsertPoint::After(kAnchorAfterTonemap);
    // Draw the debug view before the present pass. That pass makes the last backbuffer access,
    // so its transition to PRESENT is not undone before IDXGISwapChain::Present.
    if (!rg.GetPresentPass().empty()) debugInsertion.AlsoBefore(rg.GetPresentPass());
    // A debug view: the overlay epoch's, not the extension's (visibility).
    out.push_back(org::ExternalPassDesc::Render(
        "ProceduralWind::DebugActiveSkeletons",
        std::make_shared<WindSkeletonDebugPass>(resources))
        .At(debugInsertion)
        .SymbolicEpoch(kEpochOverlay));
}

} // namespace br::wind
